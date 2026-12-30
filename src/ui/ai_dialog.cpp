#include "ui/ai_dialog.hpp"

#include "core/authors.hpp"
#include "core/diagnostics.hpp"
#include "core/parser.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHash>
#include <QMetaObject>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace mma::ui {

namespace {

bool isCliProviderId(const QString& id) {
    return id == QStringLiteral("codex_cli") || id == QStringLiteral("agy_cli") ||
           id == QStringLiteral("claude_cli") || id == QStringLiteral("gemini_cli");
}

bool isProviderExternal(const QString& id) {
    return id == QStringLiteral("cloud_api") || isCliProviderId(id);
}

QString firstNonOfflineProvider(const core::UnslothLocalStatus& us) {
    if (us.preferredMode() == QStringLiteral("gguf") && us.ggufReady()) {
        return QStringLiteral("gguf");
    }
    return QStringLiteral("unsloth_studio");
}

}  // namespace

AiDialogWorker::AiDialogWorker(WorkFn fn, QObject* parent)
    : QThread(parent), fn_(std::move(fn)) {}

void AiDialogWorker::run() {
    if (!fn_) return;
    fn_(cancelled_, [this](int done, int total, const QString& text) {
        emit progressChanged(done, total, text);
    });
}

AIDialog::AIDialog(core::Store* store,
                   const std::vector<core::Item>& allItems,
                   const std::vector<core::Item>& queuedItems,
                   const QString& currentAuthor,
                   const std::optional<core::OrderReport>& siteReport,
                   const QString& autoProvider,
                   bool autoRun,
                   QWidget* parent)
    : QDialog(parent),
      store_(store),
      dbPath_(store ? store->path() : QString{}),
      currentAuthor_(currentAuthor),
      siteReport_(siteReport) {
    for (const auto& it : allItems) {
        if (!it.offline) allItems_.push_back(it);
    }
    for (const auto& it : queuedItems) {
        if (!it.offline) queuedItems_.push_back(it);
    }

    if (store_) {
        const auto savedVal = store_->get(QStringLiteral("ai_assistant"));
        if (savedVal.has_value() && savedVal->isObject()) {
            savedAi_ = savedVal->asObject();
        }
    }

    cliAgents_ = core::detectCliAgents();
    unslothInfo_ = core::detectUnslothLocal(savedAi_);
    offlineOnly_ = (core::readAiAccessMode(savedAi_) == core::AiAccessMode::OfflineOnly);

    const core::CloudConfigResolution cloudRes = core::resolveCloudApiSettings(savedAi_);
    legacyCloudNeedsMigration_ = cloudRes.requiresMigrationPrompt;
    legacyCloudUrl_ = cloudRes.legacyBaseUrl;

    setWindowTitle(QStringLiteral("Помощник ИИ (Antigravity, Codex, Unsloth, Облачные API и Локальные модели)"));
    resize(920, 750);
    setMinimumSize(740, 580);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 16, 20, 16);
    root->setSpacing(10);

    root->addWidget(makeLabel(QStringLiteral("Порядок и сверка с ИИ"), QStringLiteral("headline"), false, this));

    if (siteReport_.has_value()) {
        int nConf = 0;
        for (const auto& w : siteReport_->warnings) {
            if (w.severity == QStringLiteral("conflict")) ++nConf;
        }
        const QString hintTxt =
            QStringLiteral("Переданы результаты сверки сайтов по %1 главам%2"
                           "ИИ увидит даты со всех сайтов, разберёт споры и при необходимости разделит смешанные истории.")
                .arg(queuedItems_.size())
                .arg(nConf > 0 ? QStringLiteral(" (расхождений между сайтами: %1). ").arg(nConf)
                               : QStringLiteral(". "));
        root->addWidget(makeLabel(hintTxt, QStringLiteral("good"), true, this));
    } else {
        root->addWidget(makeLabel(
            QStringLiteral("Отправьте проверку в OpenAI Codex, Google Antigravity или Unsloth "
                           "(Unsloth Studio / локальный .gguf) в 1 клик, либо подключите облачный API "
                           "(Gemini / OpenAI / OpenRouter / DeepSeek) или LM Studio / Ollama."),
            QStringLiteral("muted"), true, this));
    }

    offlineBanner_ = makeLabel(
        QStringLiteral("Включён режим «Только офлайн на этом ПК» — облачные API и веб-поиск отключены. "
                       "Доступны только локальные модели Unsloth Studio / .gguf / LM Studio / Ollama."),
        QStringLiteral("warning"), true, this);
    offlineBanner_->setVisible(offlineOnly_);
    root->addWidget(offlineBanner_);

    errorBanner_ = makeLabel({}, QStringLiteral("warning"), true, this);
    errorBanner_->hide();
    root->addWidget(errorBanner_);

    // Migration banner when only old cloud_base_url exists (no silent server substitution!)
    migrationBanner_ = makeCard(this);
    auto* migL = new QHBoxLayout(migrationBanner_);
    migL->setContentsMargins(10, 8, 10, 8);
    migL->setSpacing(8);
    migrationLabel_ = makeLabel(cloudRes.migrationHint, QStringLiteral("warning"), true, migrationBanner_);
    migL->addWidget(migrationLabel_, 1);
    migL->addWidget(makeButton(
        QStringLiteral("Перенести в cloud_url"),
        [this]() { migrateLegacyCloudConfig(true); },
        QStringLiteral("check"), QStringLiteral("primary"), {}, migrationBanner_));
    migL->addWidget(makeButton(
        QStringLiteral("Очистить старый"),
        [this]() { migrateLegacyCloudConfig(false); },
        {}, QStringLiteral("flat"), {}, migrationBanner_));
    migrationBanner_->setVisible(legacyCloudNeedsMigration_);
    root->addWidget(migrationBanner_);

    // --- Card 1: Task + Provider ---
    QFrame* topCard = makeCard(this);
    auto* tl = new QVBoxLayout(topCard);
    tl->setContentsMargins(12, 10, 12, 10);
    tl->setSpacing(8);

    modeBox_ = new QComboBox(topCard);
    if (queuedItems_.size() >= 2) {
        const QString cap =
            siteReport_.has_value()
                ? QStringLiteral("Сверить споры сайтов и расставить главы Сборки (%1 шт.)").arg(queuedItems_.size())
                : QStringLiteral("Расставить по порядку главы из Сборки (%1 шт.)").arg(queuedItems_.size());
        modeBox_->addItem(cap, QStringLiteral("order"));
    }
    modeBox_->addItem(QStringLiteral("Найти и сгруппировать серии одного автора"), QStringLiteral("cluster"));

    providerBox_ = new QComboBox(topCard);
    const QString codexTag = cliAgents_.value(QStringLiteral("codex_cli")).available
                                 ? QStringLiteral("готов")
                                 : QStringLiteral("не найден");
    const QString agyTag = cliAgents_.value(QStringLiteral("agy_cli")).available
                               ? QStringLiteral("готов")
                               : QStringLiteral("приложение / установить CLI");
    const QString ggufTag = unslothInfo_.ggufReady()
                                ? QStringLiteral("готов · %1 мод.").arg(unslothInfo_.ggufModels.size())
                                : QStringLiteral("выбрать файл");

    providerBox_->addItem(QStringLiteral("OpenAI Codex — запуск в 1 клик (%1)").arg(codexTag),
                          QStringLiteral("codex_cli"));
    providerBox_->addItem(QStringLiteral("Google Antigravity — запуск в 1 клик (%1)").arg(agyTag),
                          QStringLiteral("agy_cli"));
    providerBox_->addItem(QStringLiteral("Unsloth Studio — запущенное приложение (127.0.0.1:8888)"),
                          QStringLiteral("unsloth_studio"));
    providerBox_->addItem(QStringLiteral("Unsloth — локальная модель на ПК (.gguf, %1)").arg(ggufTag),
                          QStringLiteral("gguf"));
    if (cliAgents_.value(QStringLiteral("claude_cli")).available) {
        providerBox_->addItem(QStringLiteral("Claude Code CLI — запуск в 1 клик (готов)"),
                              QStringLiteral("claude_cli"));
    }
    if (cliAgents_.value(QStringLiteral("gemini_cli")).available) {
        providerBox_->addItem(QStringLiteral("Gemini CLI — запуск в 1 клик (готов)"),
                              QStringLiteral("gemini_cli"));
    }
    providerBox_->addItem(QStringLiteral("Внешний агент через MCP / копирование в чат"),
                          QStringLiteral("agent"));
    providerBox_->addItem(QStringLiteral("Внешняя облачная модель по API (Gemini / OpenAI / OpenRouter / DeepSeek)"),
                          QStringLiteral("cloud_api"));
    providerBox_->addItem(QStringLiteral("Другой локальный сервер (LM Studio / Ollama)"),
                          QStringLiteral("server"));

    // Resolve initial provider (handling "unsloth" smart shortcut and offline-only preference)
    QString resolvedAuto = autoProvider;
    const QString savedMode = savedAi_.value(QStringLiteral("mode")).toString();
    if (resolvedAuto == QStringLiteral("unsloth")) {
        if (savedMode == QStringLiteral("unsloth_studio") || savedMode == QStringLiteral("gguf")) {
            resolvedAuto = savedMode;
        } else {
            resolvedAuto = unslothInfo_.preferredMode();
        }
    }
    QString initialProv;
    if (!resolvedAuto.isEmpty() && providerBox_->findData(resolvedAuto) >= 0) {
        initialProv = resolvedAuto;
    } else if (offlineOnly_) {
        initialProv = firstNonOfflineProvider(unslothInfo_);
    } else {
        const QString defaultProv =
            cliAgents_.value(QStringLiteral("codex_cli")).available
                ? QStringLiteral("codex_cli")
                : (unslothInfo_.ggufReady() ? unslothInfo_.preferredMode() : QStringLiteral("agent"));
        initialProv = savedMode.isEmpty() ? defaultProv : savedMode;
    }
    if (offlineOnly_ && isProviderExternal(initialProv)) {
        initialProv = firstNonOfflineProvider(unslothInfo_);
    }
    const int initIdx = providerBox_->findData(initialProv);
    providerBox_->setCurrentIndex(initIdx >= 0 ? initIdx : 0);

    auto* modeRow = new QHBoxLayout();
    modeRow->addWidget(makeLabel(QStringLiteral("Задача"), QStringLiteral("section"), false, topCard));
    modeRow->addWidget(modeBox_, 1);
    tl->addLayout(modeRow);

    auto* provRow = new QHBoxLayout();
    provRow->addWidget(makeLabel(QStringLiteral("Какой ИИ"), QStringLiteral("section"), false, topCard));
    provRow->addWidget(providerBox_, 1);
    tl->addLayout(provRow);

    authorRow_ = new QWidget(topCard);
    auto* al = new QHBoxLayout(authorRow_);
    al->setContentsMargins(0, 0, 0, 0);
    al->setSpacing(8);
    authorBox_ = new QComboBox(authorRow_);
    populateAuthors(currentAuthor_);
    includeAnonCheck_ = new QCheckBox(QStringLiteral("Также проверять папки «Без автора»"), authorRow_);
    includeAnonCheck_->setChecked(true);
    al->addWidget(makeLabel(QStringLiteral("Автор"), QStringLiteral("muted"), false, authorRow_));
    al->addWidget(authorBox_, 1);
    al->addWidget(includeAnonCheck_);
    tl->addWidget(authorRow_);

    connStack_ = new QStackedWidget(topCard);
    buildCliPage();
    buildUnslothStudioPage();
    buildAgentPage();
    buildCloudPage();
    buildLocalServerPage();
    buildGgufPage();
    tl->addWidget(connStack_);
    root->addWidget(topCard);

    // --- Results & Warnings ---
    auto* resHeader = new QHBoxLayout();
    resHeader->addWidget(makeLabel(QStringLiteral("Результат ИИ"), QStringLiteral("section"), false, this));
    resHeader->addStretch(1);
    startBtn_ = makeButton(QStringLiteral("Запустить анализ ИИ"), [this]() { runAi(); },
                           QStringLiteral("sparkle"), QStringLiteral("primary"), {}, this);
    resHeader->addWidget(startBtn_);
    root->addLayout(resHeader);

    aiWarnBanner_ = makeLabel({}, QStringLiteral("warning"), true, this);
    aiWarnBanner_->hide();
    root->addWidget(aiWarnBanner_);

    groupsList_ = new QListWidget(this);
    groupsList_->setSelectionMode(QAbstractItemView::SingleSelection);
    groupsList_->setMaximumHeight(110);
    groupsList_->hide();
    root->addWidget(groupsList_);

    chaptersPreview_ = new QListWidget(this);
    chaptersPreview_->setSelectionMode(QAbstractItemView::NoSelection);
    root->addWidget(chaptersPreview_, 1);

    noteLabel_ = makeLabel(QStringLiteral("Выберите ИИ выше и нажмите запуск — результат появится здесь."),
                           QStringLiteral("muted"), true, this);
    root->addWidget(noteLabel_);

    // Progress bar
    busyRow_ = makeCard(this);
    auto* bl = new QHBoxLayout(busyRow_);
    bl->setContentsMargins(10, 6, 10, 6);
    bl->setSpacing(10);
    busyLabel_ = makeLabel({}, QStringLiteral("tiny"), false, busyRow_);
    busyBar_ = new QProgressBar(busyRow_);
    busyBar_->setRange(0, 0);
    busyBar_->setFixedWidth(180);
    busyCancel_ = makeButton(QStringLiteral("Отменить"), [this]() { cancelWorker(); },
                             QStringLiteral("close"), QStringLiteral("mini"), {}, busyRow_);
    bl->addWidget(busyLabel_, 1);
    bl->addWidget(busyBar_);
    bl->addWidget(busyCancel_);
    busyRow_->hide();
    root->addWidget(busyRow_);

    // Footer
    auto* footer = new QHBoxLayout();
    footer->addStretch(1);
    closeBtn_ = makeButton(QStringLiteral("Закрыть"), [this]() { reject(); }, {}, QStringLiteral("flat"), {}, this);
    applyBtn_ = makeButton(QStringLiteral("Применить в Сборку"), [this]() { applySelectedGroup(); },
                           QStringLiteral("check"), QStringLiteral("primary"), {}, this);
    applyBtn_->setEnabled(false);
    footer->addWidget(closeBtn_);
    footer->addWidget(applyBtn_);
    root->addLayout(footer);

    connect(modeBox_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { updateModeUi(); });
    connect(providerBox_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { updateProviderUi(); });
    connect(groupsList_, &QListWidget::currentRowChanged, this, &AIDialog::showGroupChapters);

    updateModeUi();
    updateProviderUi();

    if (autoRun && queuedItems_.size() >= 2) {
        const QString prov = providerBox_->currentData().toString();
        if (!(offlineOnly_ && isProviderExternal(prov))) {
            const bool ready = (isCliProviderId(prov) && cliAgents_.value(prov).available) ||
                               (prov == QStringLiteral("gguf") && unslothInfo_.ggufReady()) ||
                               (prov == QStringLiteral("unsloth_studio"));
            if (ready) {
                QTimer::singleShot(40, this, [this]() { runAi(); });
            }
        }
    }
}

AIDialog::~AIDialog() {
    cancelWorker();
    waitForWorker(2000);
}

void AIDialog::populateAuthors(const QString& currentAuthor) {
    authorBox_->clear();
    const QMap<QString, QString> displayMap = core::buildAuthorDisplayMap(allItems_);
    QMap<QString, int> counts;
    for (const auto& it : allItems_) {
        if (!it.author.isEmpty()) {
            counts[core::canonicalAuthorKey(it.author)] += 1;
        }
    }
    int selectedIdx = 0;
    const QString targetKey =
        currentAuthor.isEmpty() ? QString{} : core::canonicalAuthorKey(currentAuthor);
    for (auto it = counts.constBegin(); it != counts.constEnd(); ++it) {
        const QString label = QStringLiteral("%1 (%2)").arg(displayMap.value(it.key())).arg(it.value());
        const int idx = authorBox_->count();
        authorBox_->addItem(label, it.key());
        if (!targetKey.isEmpty() && it.key() == targetKey) {
            selectedIdx = idx;
        }
    }
    if (authorBox_->count() == 0) {
        authorBox_->addItem(QStringLiteral("Все папки без автора"), QStringLiteral("__none__"));
    } else {
        authorBox_->setCurrentIndex(selectedIdx);
    }
}

void AIDialog::buildCliPage() {
    auto* page = new QWidget(connStack_);
    auto* pl = new QVBoxLayout(page);
    pl->setContentsMargins(0, 4, 0, 0);
    pl->setSpacing(6);
    cliStatusLbl_ = makeLabel({}, QStringLiteral("good"), true, page);
    cliWebCheck_ = new QCheckBox(
        QStringLiteral("Разрешить Codex искать уточнения на сайтах в интернете (--web-search live)"), page);
    cliWebCheck_->setChecked(!offlineOnly_ &&
                             savedAi_.value(QStringLiteral("cli_web_search")).toBool(true));
    cliWebCheck_->setEnabled(!offlineOnly_);
    pl->addWidget(cliStatusLbl_);
    pl->addWidget(cliWebCheck_);
    connStack_->addWidget(page);
}

void AIDialog::buildUnslothStudioPage() {
    auto* page = new QWidget(connStack_);
    auto* pl = new QVBoxLayout(page);
    pl->setContentsMargins(0, 4, 0, 0);
    pl->setSpacing(6);

    auto* r1 = new QHBoxLayout();
    unslothUrl_ = new QLineEdit(unslothInfo_.studioUrl, page);
    unslothUrl_->setPlaceholderText(QStringLiteral("http://127.0.0.1:8888"));
    unslothModel_ = new QComboBox(page);
    unslothModel_->setEditable(true);
    if (unslothModel_->lineEdit()) {
        unslothModel_->lineEdit()->setPlaceholderText(
            QStringLiteral("Модель (пусто = загруженная в Unsloth Studio)"));
    }
    if (!unslothInfo_.studioModel.isEmpty()) {
        unslothModel_->addItem(unslothInfo_.studioModel);
        unslothModel_->setCurrentText(unslothInfo_.studioModel);
    }
    r1->addWidget(unslothUrl_, 1);
    r1->addWidget(unslothModel_, 1);
    pl->addLayout(r1);

    auto* r2 = new QHBoxLayout();
    unslothKey_ = new QLineEdit(unslothInfo_.studioApiKey, page);
    unslothKey_->setEchoMode(QLineEdit::Password);
    unslothKey_->setPlaceholderText(QStringLiteral("API-ключ Unsloth (sk-unsloth-…, если включён)"));
    r2->addWidget(unslothKey_, 1);
    r2->addWidget(makeButton(QStringLiteral("Проверить связь"), [this]() { (void)probeUnsloth(); },
                             QStringLiteral("scan"), QStringLiteral("flat"), {}, page));
    if (unslothInfo_.studioInstalled()) {
        r2->addWidget(makeButton(
            QStringLiteral("Открыть Unsloth Studio"),
            [this]() { core::launchDesktopApp(unslothInfo_.studioAppPath); },
            QStringLiteral("open"), QStringLiteral("flat"), {}, page));
    }
    pl->addLayout(r2);

    unslothStatus_ = makeLabel(
        QStringLiteral("Подключается к открытому приложению Unsloth Studio (127.0.0.1:8888) и его загруженной модели."),
        QStringLiteral("tiny"), true, page);
    pl->addWidget(unslothStatus_);
    connStack_->addWidget(page);
}

void AIDialog::buildAgentPage() {
    auto* page = new QWidget(connStack_);
    auto* pl = new QVBoxLayout(page);
    pl->setContentsMargins(0, 4, 0, 0);
    pl->setSpacing(6);

    auto* top = new QHBoxLayout();
    top->addWidget(makeButton(
        QStringLiteral("Скопировать задачу для чата"),
        [this]() {
            const auto res = core::buildOrderAuditExternalPrompt(
                targetItemsForMode(), siteReport_.has_value() ? &*siteReport_ : nullptr, currentAuthor_);
            agentShortMap_ = res.shortMap;
            if (QApplication::clipboard()) {
                QApplication::clipboard()->setText(res.prompt);
            }
            agentCopyStatus_->setText(QStringLiteral("Задача скопирована в буфер обмена."));
        },
        QStringLiteral("check"), {}, {}, page));
    top->addWidget(makeButton(
        QStringLiteral("Проверить ответ MCP"),
        [this]() { (void)loadMcpBuilderProposals(false); },
        QStringLiteral("scan"), QStringLiteral("flat"), {}, page));
    agentCopyStatus_ = makeLabel({}, QStringLiteral("good"), false, page);
    top->addWidget(agentCopyStatus_, 1);
    pl->addLayout(top);

    agentReplyEdit_ = new QPlainTextEdit(page);
    agentReplyEdit_->setPlaceholderText(QStringLiteral(
        "Вставьте JSON-ответ внешнего ИИ сюда или нажмите «Проверить ответ MCP» выше."));
    agentReplyEdit_->setMaximumHeight(82);
    pl->addWidget(agentReplyEdit_);
    connStack_->addWidget(page);
}

void AIDialog::buildCloudPage() {
    auto* page = new QWidget(connStack_);
    auto* pl = new QVBoxLayout(page);
    pl->setContentsMargins(0, 4, 0, 0);
    pl->setSpacing(6);

    const core::CloudConfigResolution cfg = core::resolveCloudApiSettings(savedAi_);

    auto* r1 = new QHBoxLayout();
    cloudPreset_ = new QComboBox(page);
    for (const auto& p : core::cloudApiPresets()) {
        cloudPreset_->addItem(p.name, p.id);
    }
    const int pIdx = cloudPreset_->findData(cfg.presetId);
    cloudPreset_->setCurrentIndex(pIdx >= 0 ? pIdx : 0);

    cloudModel_ = new QLineEdit(cfg.modelName, page);
    cloudModel_->setPlaceholderText(QStringLiteral("Модель (напр. gemini-2.5-flash, gpt-4.1-mini)"));
    r1->addWidget(cloudPreset_, 1);
    r1->addWidget(cloudModel_, 1);
    pl->addLayout(r1);

    auto* r2 = new QHBoxLayout();
    cloudUrl_ = new QLineEdit(cfg.effectiveUrl, page);
    cloudUrl_->setPlaceholderText(QStringLiteral("HTTPS-адрес OpenAI-совместимого API (cloud_url)"));
    cloudKey_ = new QLineEdit(cfg.apiKey, page);
    cloudKey_->setEchoMode(QLineEdit::Password);
    cloudKey_->setPlaceholderText(QStringLiteral("API-ключ (хранится только локально)"));
    r2->addWidget(cloudUrl_, 2);
    r2->addWidget(cloudKey_, 1);
    r2->addWidget(makeButton(QStringLiteral("Проверить связь"), [this]() { (void)probeCloud(); },
                             QStringLiteral("globe"), QStringLiteral("flat"), {}, page));
    pl->addLayout(r2);

    cloudStatus_ = makeLabel(
        QStringLiteral("Поддерживаются Google Gemini API, OpenAI, OpenRouter, DeepSeek и любой HTTPS API."),
        QStringLiteral("tiny"), true, page);
    pl->addWidget(cloudStatus_);

    connect(cloudPreset_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { onCloudPresetChanged(); });
    connStack_->addWidget(page);
}

void AIDialog::buildLocalServerPage() {
    auto* page = new QWidget(connStack_);
    auto* pl = new QVBoxLayout(page);
    pl->setContentsMargins(0, 4, 0, 0);
    pl->setSpacing(6);

    auto* r = new QHBoxLayout();
    serverUrl_ = new QComboBox(page);
    serverUrl_->setEditable(true);
    for (const auto& preset : core::defaultLocalEndpoints()) {
        serverUrl_->addItem(preset.url);
    }
    const QString savedSrv = savedAi_.value(QStringLiteral("server_url")).toString().trimmed();
    if (!savedSrv.isEmpty()) {
        serverUrl_->setCurrentText(savedSrv);
    }
    serverStatus_ = makeLabel(QStringLiteral("Только локально (127.0.0.1)"), QStringLiteral("tiny"), false, page);
    r->addWidget(serverUrl_, 1);
    r->addWidget(makeButton(QStringLiteral("Проверить связь"), [this]() { (void)probeOtherServer(); },
                            QStringLiteral("scan"), QStringLiteral("flat"), {}, page));
    r->addWidget(serverStatus_);
    pl->addLayout(r);
    connStack_->addWidget(page);
}

void AIDialog::buildGgufPage() {
    auto* page = new QWidget(connStack_);
    auto* pl = new QVBoxLayout(page);
    pl->setContentsMargins(0, 4, 0, 0);
    pl->setSpacing(6);

    auto* r = new QHBoxLayout();
    ggufCombo_ = new QComboBox(page);
    ggufCombo_->setEditable(true);
    for (const auto& g : unslothInfo_.ggufModels) {
        ggufCombo_->addItem(QStringLiteral("%1   —   %2").arg(g.label, core::winFileName(g.path)), g.path);
    }
    const QString savedGguf = savedAi_.value(QStringLiteral("gguf_path")).toString().trimmed();
    if (!savedGguf.isEmpty()) {
        const int gIdx = ggufCombo_->findData(savedGguf);
        if (gIdx >= 0) {
            ggufCombo_->setCurrentIndex(gIdx);
        } else {
            ggufCombo_->setCurrentText(savedGguf);
        }
    }
    r->addWidget(ggufCombo_, 1);
    r->addWidget(makeButton(
        QStringLiteral("Выбрать .gguf…"),
        [this]() {
            const QString picked = QFileDialog::getOpenFileName(
                this, QStringLiteral("Выберите файл модели GGUF"), selectedGgufPath(),
                QStringLiteral("GGUF (*.gguf)"));
            if (picked.isEmpty()) return;
            try {
                const QStringList parts = core::weightFiles(picked);
                ggufCombo_->setCurrentText(parts.front());
            } catch (const core::ModelError& exc) {
                errorBanner_->setText(QString::fromUtf8(exc.what()));
                errorBanner_->show();
            }
        },
        QStringLiteral("folder"), {}, {}, page));
    pl->addLayout(r);

    ggufStatus_ = makeLabel(
        !unslothInfo_.llamaServerPath.isEmpty()
            ? QStringLiteral("Движок Unsloth (llama-server.exe) найден — запуск полностью офлайн на этом ПК.")
            : QStringLiteral("Движок llama-server.exe не найден. Выберите Unsloth Studio или другой сервер."),
        !unslothInfo_.llamaServerPath.isEmpty() ? QStringLiteral("good") : QStringLiteral("warning"),
        true, page);
    pl->addWidget(ggufStatus_);
    connStack_->addWidget(page);
}

void AIDialog::onCloudPresetChanged() {
    const QString pid = cloudPreset_->currentData().toString();
    if (const auto* preset = core::findCloudApiPreset(pid)) {
        if (!preset->baseUrl.isEmpty()) {
            cloudUrl_->setText(preset->baseUrl);
        }
        if (!preset->defaultModel.isEmpty()) {
            cloudModel_->setText(preset->defaultModel);
        }
    }
}

void AIDialog::updateModeUi() {
    const bool isCluster = (modeBox_->currentData().toString() == QStringLiteral("cluster"));
    authorRow_->setVisible(isCluster);
}

void AIDialog::updateProviderUi() {
    const QString prov = providerBox_->currentData().toString();
    errorBanner_->hide();

    if (isCliProviderId(prov)) {
        connStack_->setCurrentIndex(0);
        const auto info = cliAgents_.value(prov);
        cliStatusLbl_->setText(info.note.isEmpty() ? info.name : info.note);
        cliWebCheck_->setVisible(prov == QStringLiteral("codex_cli"));
    } else if (prov == QStringLiteral("unsloth_studio")) {
        connStack_->setCurrentIndex(1);
    } else if (prov == QStringLiteral("agent")) {
        connStack_->setCurrentIndex(2);
    } else if (prov == QStringLiteral("cloud_api")) {
        connStack_->setCurrentIndex(3);
    } else if (prov == QStringLiteral("server")) {
        connStack_->setCurrentIndex(4);
    } else if (prov == QStringLiteral("gguf")) {
        connStack_->setCurrentIndex(5);
    }

    if (offlineOnly_ && isProviderExternal(prov)) {
        startBtn_->setEnabled(false);
        startBtn_->setText(QStringLiteral("Отключено («Только офлайн»)"));
    } else if (prov == QStringLiteral("agent")) {
        startBtn_->setEnabled(true);
        startBtn_->setText(QStringLiteral("Разобрать вставленный JSON"));
    } else {
        startBtn_->setEnabled(true);
        startBtn_->setText(QStringLiteral("Запустить анализ ИИ"));
    }
}

QString AIDialog::selectedGgufPath() const {
    const int idx = ggufCombo_->currentIndex();
    const QString dataPath = (idx >= 0) ? ggufCombo_->itemData(idx).toString() : QString{};
    const QString txt = ggufCombo_->currentText().trimmed();
    if (!dataPath.isEmpty() && idx >= 0 && txt == ggufCombo_->itemText(idx)) {
        return dataPath;
    }
    return txt;
}

core::AIEndpoint AIDialog::buildEndpoint() const {
    const QString prov = providerBox_->currentData().toString();
    if (offlineOnly_ && isProviderExternal(prov)) {
        throw core::ModelError(QStringLiteral(
            "Включён режим «Только офлайн на этом ПК» — внешние облачные API и веб-агенты отключены."));
    }

    if (isCliProviderId(prov)) {
        return core::AIEndpoint{
            QStringLiteral("cli_agent"),
            prov,
            {},
            {},
            !offlineOnly_ && cliWebCheck_->isChecked(),
        };
    }
    if (prov == QStringLiteral("unsloth_studio")) {
        const QString u = unslothUrl_->text().trimmed().isEmpty()
                              ? QString::fromLatin1(core::kUnslothDefaultUrl)
                              : unslothUrl_->text().trimmed();
        return core::AIEndpoint{
            QStringLiteral("unsloth_studio"),
            u,
            unslothModel_->currentText().trimmed(),
            unslothKey_->text().trimmed(),
            false,
        };
    }
    if (prov == QStringLiteral("gguf")) {
        return core::AIEndpoint{
            QStringLiteral("gguf"),
            selectedGgufPath(),
            {},
            {},
            false,
        };
    }
    if (prov == QStringLiteral("cloud_api")) {
        if (legacyCloudNeedsMigration_ && cloudUrl_->text().trimmed().isEmpty()) {
            throw core::ModelError(migrationLabel_->text());
        }
        const QString cleanUrl = core::normalizeCloudBaseUrl(cloudUrl_->text().trimmed());
        const QString key = cloudKey_->text().trimmed();
        const QString model = cloudModel_->text().trimmed();
        if (key.isEmpty()) {
            throw core::ModelError(QStringLiteral("Введите API-ключ для облачной модели."));
        }
        if (model.isEmpty()) {
            throw core::ModelError(QStringLiteral("Укажите название облачной модели."));
        }
        return core::AIEndpoint{QStringLiteral("cloud_api"), cleanUrl, model, key, true};
    }
    if (prov == QStringLiteral("server")) {
        return core::AIEndpoint{
            QStringLiteral("server"),
            serverUrl_->currentText().trimmed(),
            {},
            {},
            false,
        };
    }
    throw core::ModelError(QStringLiteral("Для ручного обмена вставьте JSON-ответ агента или загрузите ответ MCP."));
}

void AIDialog::savePrefs() {
    if (!store_) return;
    core::JsonObject prefs = savedAi_;
    prefs.insert(QStringLiteral("mode"), providerBox_->currentData().toString());
    prefs.insert(QStringLiteral("cli_web_search"), cliWebCheck_->isChecked());
    prefs.insert(QStringLiteral("unsloth_url"), unslothUrl_->text().trimmed());
    prefs.insert(QStringLiteral("unsloth_api_key"), unslothKey_->text().trimmed());
    prefs.insert(QStringLiteral("unsloth_model"), unslothModel_->currentText().trimmed());
    prefs.insert(QStringLiteral("gguf_path"), selectedGgufPath());
    prefs.insert(QStringLiteral("server_url"), serverUrl_->currentText().trimmed());
    prefs.insert(QStringLiteral("cloud_preset"), cloudPreset_->currentData().toString());
    prefs.insert(QStringLiteral("cloud_model"), cloudModel_->text().trimmed());
    prefs.insert(QStringLiteral("cloud_api_key"), cloudKey_->text().trimmed());
    if (!cloudUrl_->text().trimmed().isEmpty()) {
        prefs.insert(QStringLiteral("cloud_url"), cloudUrl_->text().trimmed());
        prefs.remove(QStringLiteral("cloud_base_url"));
    }
    savedAi_ = prefs;
    store_->set(QStringLiteral("ai_assistant"), core::JsonValue(std::move(prefs)));
}

bool AIDialog::migrateLegacyCloudConfig(bool adoptLegacyUrl) {
    if (!core::migrateLegacyCloudUrl(savedAi_, adoptLegacyUrl)) {
        return false;
    }
    if (store_) {
        store_->set(QStringLiteral("ai_assistant"), core::JsonValue(savedAi_));
    }
    legacyCloudNeedsMigration_ = false;
    migrationBanner_->hide();
    const core::CloudConfigResolution resolved = core::resolveCloudApiSettings(savedAi_);
    cloudUrl_->setText(resolved.effectiveUrl);
    return true;
}

std::vector<core::Item> AIDialog::targetItemsForMode() const {
    if (modeBox_->currentData().toString() == QStringLiteral("order") && queuedItems_.size() >= 2) {
        return queuedItems_;
    }
    const QString authorKey = authorBox_->currentData().toString();
    const bool incAnon = includeAnonCheck_->isChecked();
    std::vector<core::Item> out;
    for (const auto& it : allItems_) {
        if (authorKey == QStringLiteral("__none__")) {
            if (it.author.isEmpty()) out.push_back(it);
        } else if (!it.author.isEmpty() && core::canonicalAuthorKey(it.author) == authorKey) {
            out.push_back(it);
        } else if (incAnon && it.author.isEmpty()) {
            out.push_back(it);
        }
    }
    return out;
}

core::LocalServerProbeResult AIDialog::probeUnsloth() {
    const QString u = unslothUrl_->text().trimmed().isEmpty()
                          ? QString::fromLatin1(core::kUnslothDefaultUrl)
                          : unslothUrl_->text().trimmed();
    const auto res = core::probeLocalServerDetailed(u, unslothKey_->text().trimmed());
    unslothStatus_->setText(res.message);
    if (res.ok && !res.models.isEmpty()) {
        const QString cur = unslothModel_->currentText().trimmed();
        unslothModel_->clear();
        for (const QString& m : res.models) {
            unslothModel_->addItem(m);
        }
        if (!cur.isEmpty()) {
            unslothModel_->setCurrentText(cur);
        } else {
            unslothModel_->setCurrentIndex(0);
        }
    }
    return res;
}

core::CloudProbeResult AIDialog::probeCloud() {
    if (offlineOnly_) {
        const core::CloudProbeResult blocked{
            false,
            QStringLiteral("Включён режим «Только офлайн на этом ПК» — проверка облачного API запрещена."),
            {},
        };
        cloudStatus_->setText(blocked.message);
        return blocked;
    }
    if (!core::isCloudAiAllowed(savedAi_)) {
        const core::CloudProbeResult blocked{
            false,
            QStringLiteral("Облачный ИИ требует явного согласия в Настройках («Облачный ИИ по ключу»)."),
            {},
        };
        cloudStatus_->setText(blocked.message);
        return blocked;
    }
    const auto res = core::probeCloudApi(cloudUrl_->text().trimmed(), cloudKey_->text().trimmed());
    cloudStatus_->setText(res.message);
    return res;
}

core::LocalServerProbeResult AIDialog::probeOtherServer() {
    const auto res = core::probeLocalServerDetailed(serverUrl_->currentText().trimmed());
    serverStatus_->setText(res.message);
    return res;
}

bool AIDialog::loadMcpBuilderProposals(bool silent) {
    if (!store_) return false;
    const auto val = store_->get(QStringLiteral("builder_proposals"));
    if (!val.has_value() || !val->isArray() || val->asArray().empty()) {
        if (!silent) {
            errorBanner_->setText(QStringLiteral("Входящих предложений порядка от MCP пока нет."));
            errorBanner_->show();
        }
        return false;
    }

    QHash<QString, core::Item> byUid;
    for (const auto& it : allItems_) byUid.insert(it.uid, it);
    for (const auto& it : queuedItems_) byUid.insert(it.uid, it);

    const core::JsonObject& newest = val->asArray().front().asObject();
    const QString pid = newest.value(QStringLiteral("id")).toString();
    const QString summary = newest.value(QStringLiteral("summary")).toString();
    const QStringList warnings = core::toStringList(newest.value(QStringLiteral("warnings")));

    std::vector<core::ProposedGroup> groups;
    if (const auto* gv = newest.find(QStringLiteral("groups")); gv && gv->isArray()) {
        for (const auto& entryVal : gv->asArray()) {
            if (!entryVal.isObject()) continue;
            const auto& entry = entryVal.asObject();
            std::vector<core::Item> members;
            for (const QString& uid : core::toStringList(entry.value(QStringLiteral("uids")))) {
                const auto it = byUid.constFind(uid);
                if (it != byUid.constEnd()) {
                    members.push_back(it.value());
                }
            }
            if (!members.empty()) {
                groups.push_back(core::ProposedGroup{
                    entry.value(QStringLiteral("title")).toString().trimmed(),
                    std::move(members),
                    entry.value(QStringLiteral("note")).toString().trimmed(),
                });
            }
        }
    }

    if (groups.empty()) {
        if (!silent) {
            errorBanner_->setText(QStringLiteral("В предложении MCP не найдено актуальных глав из библиотеки."));
            errorBanner_->show();
        }
        return false;
    }

    errorBanner_->hide();
    presentProposals(groups, summary, warnings, pid);
    return true;
}

bool AIDialog::parsePastedAgentReply() {
    errorBanner_->hide();
    lastError_.clear();
    const QString raw = agentReplyEdit_->toPlainText().trimmed();
    if (raw.isEmpty()) {
        lastError_ = QStringLiteral("Вставьте JSON-ответ внешнего ИИ в поле выше.");
        errorBanner_->setText(lastError_);
        errorBanner_->show();
        return false;
    }
    try {
        const auto res = core::parseOrderAuditReply(raw, targetItemsForMode(), agentShortMap_);
        presentProposals(res.groups, res.summary, res.warnings);
        return true;
    } catch (const std::exception& exc) {
        lastError_ = QString::fromUtf8(exc.what());
        errorBanner_->setText(lastError_);
        errorBanner_->show();
        return false;
    }
}

void AIDialog::runAi() {
    if (worker_ != nullptr) return;
    errorBanner_->hide();
    lastError_.clear();

    const QString prov = providerBox_->currentData().toString();
    if (prov == QStringLiteral("agent")) {
        (void)parsePastedAgentReply();
        return;
    }

    core::AIEndpoint ep;
    try {
        ep = buildEndpoint();
        if (ep.mode == QStringLiteral("cloud_api") && !core::isCloudAiAllowed(savedAi_)) {
            throw core::ModelError(QStringLiteral(
                "Облачный ИИ требует явного согласия в Настройках («Облачный ИИ по ключу»)."));
        }
    } catch (const std::exception& exc) {
        lastError_ = QString::fromUtf8(exc.what());
        errorBanner_->setText(lastError_);
        errorBanner_->show();
        return;
    }

    savePrefs();
    const std::vector<core::Item> targets = targetItemsForMode();
    if (targets.empty()) {
        lastError_ = QStringLiteral("Нет папок для анализа.");
        errorBanner_->setText(lastError_);
        errorBanner_->show();
        return;
    }

    const QString mode = modeBox_->currentData().toString();
    const bool hasSiteReport = siteReport_.has_value();
    const std::optional<core::OrderReport> reportCopy = siteReport_;
    const QString dbPath = dbPath_;

    busyLabel_->setText(QStringLiteral("Подключение к ИИ…"));
    busyRow_->show();
    startBtn_->setEnabled(false);
    applyBtn_->setEnabled(false);

    worker_ = new AiDialogWorker(
        [this, mode, hasSiteReport, reportCopy, targets, ep, dbPath](
            const std::atomic_bool& cancelled,
            const std::function<void(int, int, const QString&)>& prog) {
            auto check = [&cancelled]() {
                if (cancelled.load()) {
                    throw mma::diag::CancelledError("Операция отменена.");
                }
            };
            std::unique_ptr<core::Store> threadStore;
            if (!dbPath.isEmpty()) {
                threadStore = std::make_unique<core::Store>(dbPath);
            }
            try {
                if (mode == QStringLiteral("order") && hasSiteReport) {
                    const auto res = core::resolveOrderWithAi(
                        targets, &*reportCopy, ep, threadStore.get(), prog, check);
                    QMetaObject::invokeMethod(
                        this,
                        [this, res]() { finishWorker(res, res.groups, {}); },
                        Qt::QueuedConnection);
                } else if (mode == QStringLiteral("order")) {
                    const auto grp = core::orderChaptersWithAi(
                        targets, ep, threadStore.get(), prog, check);
                    std::vector<core::ProposedGroup> list{grp};
                    QMetaObject::invokeMethod(
                        this,
                        [this, list]() { finishWorker(std::nullopt, list, {}); },
                        Qt::QueuedConnection);
                } else {
                    const auto groups = core::clusterAuthorWorksWithAi(
                        targets, ep, threadStore.get(), prog, check);
                    QMetaObject::invokeMethod(
                        this,
                        [this, groups]() { finishWorker(std::nullopt, groups, {}); },
                        Qt::QueuedConnection);
                }
            } catch (const mma::diag::CancelledError&) {
                QMetaObject::invokeMethod(
                    this,
                    [this]() { finishWorker(std::nullopt, {}, QStringLiteral("Операция отменена.")); },
                    Qt::QueuedConnection);
            } catch (const std::exception& exc) {
                const QString msg = QString::fromUtf8(exc.what());
                QMetaObject::invokeMethod(
                    this,
                    [this, msg]() { finishWorker(std::nullopt, {}, msg); },
                    Qt::QueuedConnection);
            }
        },
        this);

    connect(worker_, &AiDialogWorker::progressChanged, this,
            [this](int, int, const QString& text) { busyLabel_->setText(text); });
    worker_->start();
}

void AIDialog::cancelWorker() {
    if (worker_ != nullptr) {
        worker_->cancel();
        busyLabel_->setText(QStringLiteral("Отмена…"));
    }
}

void AIDialog::waitForWorker(int timeoutMs) {
    if (worker_ != nullptr) {
        worker_->wait(timeoutMs);
        QApplication::processEvents();
    }
}

void AIDialog::finishWorker(const std::optional<core::AIOrderResolution>& resolution,
                            const std::vector<core::ProposedGroup>& groups,
                            const QString& error) {
    if (worker_ != nullptr) {
        worker_->wait(1500);
        worker_->deleteLater();
        worker_ = nullptr;
    }
    busyRow_->hide();
    updateProviderUi();

    if (!error.isEmpty()) {
        lastError_ = error;
        errorBanner_->setText(error);
        errorBanner_->show();
        return;
    }
    if (resolution.has_value()) {
        presentProposals(resolution->groups, resolution->summary, resolution->warnings);
    } else {
        presentProposals(groups);
    }
}

void AIDialog::presentProposals(const std::vector<core::ProposedGroup>& groups,
                                const QString& summary,
                                const QStringList& warnings,
                                const QString& mcpProposalId) {
    proposals_ = groups;
    aiSummary_ = summary;
    aiWarnings_ = warnings;
    appliedMcpId_ = mcpProposalId;

    if (!warnings.isEmpty()) {
        aiWarnBanner_->setText(QStringLiteral("⚠ ") + warnings.join(QStringLiteral("\n⚠ ")));
        aiWarnBanner_->show();
    } else {
        aiWarnBanner_->hide();
    }

    groupsList_->clear();
    chaptersPreview_->clear();

    if (proposals_.empty()) {
        groupsList_->hide();
        applyBtn_->setEnabled(false);
        noteLabel_->setText(QStringLiteral("ИИ не вернул ни одной группы."));
        return;
    }

    for (const auto& g : proposals_) {
        groupsList_->addItem(QStringLiteral("%1  (%2 глав)").arg(g.title).arg(g.items.size()));
    }
    groupsList_->setVisible(proposals_.size() > 1);
    groupsList_->setCurrentRow(0);
    showGroupChapters(0);
    applyBtn_->setEnabled(true);
}

void AIDialog::showGroupChapters(int row) {
    chaptersPreview_->clear();
    if (row < 0 || static_cast<std::size_t>(row) >= proposals_.size()) {
        return;
    }
    const core::ProposedGroup& g = proposals_[static_cast<std::size_t>(row)];
    for (std::size_t i = 0; i < g.items.size(); ++i) {
        const auto& it = g.items[i];
        chaptersPreview_->addItem(QStringLiteral("%1.  %2   ·   %3 стр.")
                                      .arg(i + 1)
                                      .arg(core::winFileName(it.path))
                                      .arg(it.pages.size()));
    }
    QString note = g.note;
    if (!aiSummary_.isEmpty() && !note.contains(aiSummary_)) {
        note = note.isEmpty() ? aiSummary_ : (aiSummary_ + QStringLiteral(" · ") + note);
    }
    noteLabel_->setText(note.isEmpty() ? QStringLiteral("Проверьте порядок перед применением.") : note);
}

bool AIDialog::applySelectedGroup() {
    int row = groupsList_->currentRow();
    if (row < 0 && !proposals_.empty()) row = 0;
    if (row < 0 || static_cast<std::size_t>(row) >= proposals_.size()) {
        return false;
    }
    const core::ProposedGroup& g = proposals_[static_cast<std::size_t>(row)];
    if (g.items.empty()) {
        return false;
    }
    outcome_.applied = true;
    outcome_.title = g.title;
    outcome_.author = !g.items.front().author.isEmpty() ? g.items.front().author : currentAuthor_;
    outcome_.items = g.items;
    outcome_.mcpProposalId = appliedMcpId_;
    accept();
    return true;
}

void AIDialog::closeEvent(QCloseEvent* event) {
    cancelWorker();
    waitForWorker(1500);
    QDialog::closeEvent(event);
}

}  // namespace mma::ui
