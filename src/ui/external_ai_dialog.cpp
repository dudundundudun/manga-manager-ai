#include "ui/external_ai_dialog.hpp"

#include "core/diagnostics.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QMetaObject>
#include <QScrollArea>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>

namespace mma::ui {

namespace {

bool isCliId(const QString& id) {
    return id == QStringLiteral("codex_cli") || id == QStringLiteral("agy_cli") ||
           id == QStringLiteral("claude_cli") || id == QStringLiteral("gemini_cli");
}

class RelationsWorkerThread final : public QThread {
public:
    RelationsWorkerThread(QString dbPath,
                          std::vector<core::Item> items,
                          std::vector<core::GraphEdge> existingEdges,
                          core::AIEndpoint endpoint,
                          QString authorLabel,
                          std::atomic_bool* cancelFlag,
                          std::function<void(int, int, const QString&)> onProgress,
                          std::function<void(const std::optional<core::ExternalProposal>&, const QString&)> onDone,
                          QObject* parent = nullptr)
        : QThread(parent),
          dbPath_(std::move(dbPath)),
          items_(std::move(items)),
          existingEdges_(std::move(existingEdges)),
          endpoint_(std::move(endpoint)),
          authorLabel_(std::move(authorLabel)),
          cancelFlag_(cancelFlag),
          onProgress_(std::move(onProgress)),
          onDone_(std::move(onDone)) {}

protected:
    void run() override {
        auto check = [this]() {
            if (cancelFlag_ && cancelFlag_->load()) {
                throw mma::diag::CancelledError("Операция отменена.");
            }
        };
        std::unique_ptr<core::Store> threadStore;
        if (!dbPath_.isEmpty()) {
            threadStore = std::make_unique<core::Store>(dbPath_);
        }
        try {
            const core::ExternalProposal prop = core::proposeRelationsWithAi(
                items_, existingEdges_, endpoint_, authorLabel_, threadStore.get(), onProgress_, check);
            if (onDone_) onDone_(prop, {});
        } catch (const mma::diag::CancelledError&) {
            if (onDone_) onDone_(std::nullopt, QStringLiteral("Операция отменена."));
        } catch (const std::exception& exc) {
            if (onDone_) onDone_(std::nullopt, QString::fromUtf8(exc.what()));
        }
    }

private:
    QString dbPath_;
    std::vector<core::Item> items_;
    std::vector<core::GraphEdge> existingEdges_;
    core::AIEndpoint endpoint_;
    QString authorLabel_;
    std::atomic_bool* cancelFlag_ = nullptr;
    std::function<void(int, int, const QString&)> onProgress_;
    std::function<void(const std::optional<core::ExternalProposal>&, const QString&)> onDone_;
};

}  // namespace

ExternalAIDialog::ExternalAIDialog(core::Store* store,
                                   const std::vector<core::Item>& visibleItems,
                                   const std::vector<core::Item>& allItems,
                                   const std::vector<core::GraphEdge>& existingEdges,
                                   const QString& authorLabel,
                                   QWidget* parent)
    : QDialog(parent),
      store_(store),
      dbPath_(store ? store->path() : QString{}),
      visibleItems_(visibleItems),
      allItems_(allItems),
      existingEdges_(existingEdges),
      authorLabel_(authorLabel) {
    if (!visibleItems_.empty()) {
        scopeItems_ = visibleItems_;
    } else {
        const std::size_t n = std::min<std::size_t>(allItems_.size(), 60);
        scopeItems_.assign(allItems_.begin(), allItems_.begin() + static_cast<std::ptrdiff_t>(n));
    }

    const auto built = core::buildExternalAiPrompt(scopeItems_, existingEdges_, authorLabel_);
    promptText_ = built.prompt;
    shortMap_ = built.shortMap;

    if (store_) {
        if (const auto sv = store_->get(QStringLiteral("ai_assistant")); sv.has_value() && sv->isObject()) {
            savedAi_ = sv->asObject();
        }
    }
    cliAgents_ = core::detectCliAgents();
    unslothInfo_ = core::detectUnslothLocal(savedAi_);
    offlineOnly_ = (core::readAiAccessMode(savedAi_) == core::AiAccessMode::OfflineOnly);

    setWindowTitle(QStringLiteral("Помощь ИИ для графа связей (Unsloth / Antigravity / Codex / MCP)"));
    resize(880, 720);
    setMinimumSize(700, 560);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 16, 20, 16);
    root->setSpacing(10);

    root->addWidget(makeLabel(QStringLiteral("Помощь ИИ для графа «Связи»"),
                              QStringLiteral("headline"), false, this));
    root->addWidget(makeLabel(
        QStringLiteral("Отправляйте запрос напрямую в Unsloth (Unsloth Studio или локальный .gguf), "
                       "принимайте предложения через MCP или обменивайтесь JSON с любым чатом. "
                       "Вы всегда увидите предпросмотр связей на графе перед применением."),
        QStringLiteral("muted"), true, this));

    tabs_ = new QTabWidget(this);
    root->addWidget(tabs_, 1);

    buildDirectAiTab();
    buildMcpTab();
    buildCopyPasteTab();

    if (!storedProposals_.empty()) {
        tabs_->setCurrentIndex(1);
    }

    auto* footer = new QHBoxLayout();
    footer->addStretch(1);
    footer->addWidget(makeButton(QStringLiteral("Закрыть"), [this]() { reject(); }, {},
                                 QStringLiteral("flat"), {}, this));
    root->addLayout(footer);
}

ExternalAIDialog::~ExternalAIDialog() {
    cancelDirectAi();
    waitForWorker(2000);
}

void ExternalAIDialog::buildDirectAiTab() {
    auto* tab = new QWidget(tabs_);
    auto* tl = new QVBoxLayout(tab);
    tl->setContentsMargins(14, 14, 14, 12);
    tl->setSpacing(10);

    directError_ = makeLabel({}, QStringLiteral("warning"), true, tab);
    directError_->hide();
    tl->addWidget(directError_);

    QFrame* card = makeCard(tab);
    auto* cl = new QVBoxLayout(card);
    cl->setContentsMargins(12, 10, 12, 10);
    cl->setSpacing(8);

    const QString scopeSuffix =
        authorLabel_.isEmpty() ? QString{} : QStringLiteral(" (%1)").arg(authorLabel_);
    cl->addWidget(makeLabel(
        QStringLiteral("Будет проанализировано папок на графе: %1%2")
            .arg(scopeItems_.size())
            .arg(scopeSuffix),
        QStringLiteral("muted"), true, card));

    directProvider_ = new QComboBox(card);
    const QString ggufTag = unslothInfo_.ggufReady()
                                ? QStringLiteral("готов · %1 мод.").arg(unslothInfo_.ggufModels.size())
                                : QStringLiteral("выбрать файл");
    directProvider_->addItem(QStringLiteral("Unsloth Studio — запущенное приложение (127.0.0.1:8888)"),
                             QStringLiteral("unsloth_studio"));
    directProvider_->addItem(QStringLiteral("Unsloth — локальная модель на ПК (.gguf, %1)").arg(ggufTag),
                             QStringLiteral("gguf"));
    if (cliAgents_.value(QStringLiteral("codex_cli")).available) {
        directProvider_->addItem(QStringLiteral("OpenAI Codex — 1 клик (CLI)"), QStringLiteral("codex_cli"));
    }
    if (cliAgents_.value(QStringLiteral("agy_cli")).available) {
        directProvider_->addItem(QStringLiteral("Google Antigravity — 1 клик (agy CLI)"), QStringLiteral("agy_cli"));
    }
    directProvider_->addItem(QStringLiteral("Другой локальный сервер (LM Studio / Ollama)"),
                             QStringLiteral("server"));
    directProvider_->addItem(QStringLiteral("Облачный API (из Настроек → ИИ и агенты)"),
                             QStringLiteral("cloud_api"));

    const QString savedMode = savedAi_.value(QStringLiteral("mode")).toString();
    QString defaultDirect =
        (savedMode == QStringLiteral("unsloth_studio") || savedMode == QStringLiteral("gguf"))
            ? savedMode
            : unslothInfo_.preferredMode();
    const int dIdx = directProvider_->findData(defaultDirect);
    directProvider_->setCurrentIndex(dIdx >= 0 ? dIdx : 0);

    auto* pRow = new QHBoxLayout();
    pRow->addWidget(makeLabel(QStringLiteral("Куда отправить"), QStringLiteral("section"), false, card));
    pRow->addWidget(directProvider_, 1);
    cl->addLayout(pRow);

    directStack_ = new QStackedWidget(card);

    // Page 0: Unsloth Studio
    {
        auto* p = new QWidget(directStack_);
        auto* sl = new QVBoxLayout(p);
        sl->setContentsMargins(0, 4, 0, 0);
        sl->setSpacing(6);
        auto* r1 = new QHBoxLayout();
        unslothUrl_ = new QLineEdit(unslothInfo_.studioUrl, p);
        unslothUrl_->setPlaceholderText(QStringLiteral("http://127.0.0.1:8888"));
        unslothModel_ = new QComboBox(p);
        unslothModel_->setEditable(true);
        if (!unslothInfo_.studioModel.isEmpty()) {
            unslothModel_->addItem(unslothInfo_.studioModel);
            unslothModel_->setCurrentText(unslothInfo_.studioModel);
        }
        r1->addWidget(unslothUrl_, 1);
        r1->addWidget(unslothModel_, 1);
        sl->addLayout(r1);

        auto* r2 = new QHBoxLayout();
        unslothKey_ = new QLineEdit(unslothInfo_.studioApiKey, p);
        unslothKey_->setEchoMode(QLineEdit::Password);
        unslothKey_->setPlaceholderText(QStringLiteral("API-ключ Unsloth (sk-unsloth-…, если включён)"));
        r2->addWidget(unslothKey_, 1);
        r2->addWidget(makeButton(QStringLiteral("Проверить связь"), [this]() { (void)probeUnsloth(); },
                                 QStringLiteral("scan"), QStringLiteral("flat"), {}, p));
        sl->addLayout(r2);

        unslothStatus_ = makeLabel(
            QStringLiteral("Отправляет запрос в открытое приложение Unsloth Studio (127.0.0.1:8888)."),
            QStringLiteral("tiny"), true, p);
        sl->addWidget(unslothStatus_);
        directStack_->addWidget(p);
    }

    // Page 1: Unsloth GGUF
    {
        auto* p = new QWidget(directStack_);
        auto* gl = new QVBoxLayout(p);
        gl->setContentsMargins(0, 4, 0, 0);
        gl->setSpacing(6);
        auto* r = new QHBoxLayout();
        ggufCombo_ = new QComboBox(p);
        ggufCombo_->setEditable(true);
        for (const auto& g : unslothInfo_.ggufModels) {
            ggufCombo_->addItem(QStringLiteral("%1   —   %2").arg(g.label, core::winFileName(g.path)), g.path);
        }
        const QString savedGguf = savedAi_.value(QStringLiteral("gguf_path")).toString().trimmed();
        if (!savedGguf.isEmpty()) {
            const int gi = ggufCombo_->findData(savedGguf);
            if (gi >= 0) ggufCombo_->setCurrentIndex(gi);
            else ggufCombo_->setCurrentText(savedGguf);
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
                    ggufCombo_->setCurrentText(core::weightFiles(picked).front());
                } catch (const core::ModelError& exc) {
                    directError_->setText(QString::fromUtf8(exc.what()));
                    directError_->show();
                }
            },
            QStringLiteral("folder"), QStringLiteral("flat"), {}, p));
        gl->addLayout(r);
        directStack_->addWidget(p);
    }

    // Page 2: CLI Agent
    {
        auto* p = new QWidget(directStack_);
        auto* cil = new QVBoxLayout(p);
        cil->setContentsMargins(0, 4, 0, 0);
        cliNote_ = makeLabel(QStringLiteral("Запуск в 1 клик без отдельного API-ключа."),
                             QStringLiteral("good"), true, p);
        cliWebCheck_ = new QCheckBox(
            QStringLiteral("Разрешить Codex проверять порядок на сайтах (--web-search live)"), p);
        cliWebCheck_->setChecked(!offlineOnly_ &&
                                 savedAi_.value(QStringLiteral("cli_web_search")).toBool(true));
        cil->addWidget(cliNote_);
        cil->addWidget(cliWebCheck_);
        directStack_->addWidget(p);
    }

    // Page 3: Other Local Server
    {
        auto* p = new QWidget(directStack_);
        auto* svl = new QVBoxLayout(p);
        svl->setContentsMargins(0, 4, 0, 0);
        auto* r = new QHBoxLayout();
        serverUrl_ = new QComboBox(p);
        serverUrl_->setEditable(true);
        for (const auto& ep : core::defaultLocalEndpoints()) {
            serverUrl_->addItem(ep.url);
        }
        const QString savedSrv = savedAi_.value(QStringLiteral("server_url")).toString().trimmed();
        if (!savedSrv.isEmpty()) serverUrl_->setCurrentText(savedSrv);
        srvStatus_ = makeLabel(QStringLiteral("Только локально (127.0.0.1)"), QStringLiteral("tiny"), false, p);
        r->addWidget(serverUrl_, 1);
        r->addWidget(makeButton(QStringLiteral("Проверить связь"), [this]() { (void)probeOtherServer(); },
                                QStringLiteral("scan"), QStringLiteral("flat"), {}, p));
        r->addWidget(srvStatus_);
        svl->addLayout(r);
        directStack_->addWidget(p);
    }

    // Page 4: Cloud API from Settings (unified cloud_url!)
    {
        auto* p = new QWidget(directStack_);
        auto* cdl = new QVBoxLayout(p);
        cdl->setContentsMargins(0, 4, 0, 0);
        const core::CloudConfigResolution cfg = core::resolveCloudApiSettings(savedAi_);
        const QString msg =
            offlineOnly_
                ? QStringLiteral("Включён режим «Только офлайн на этом ПК» — облачный API отключён.")
                : (cfg.requiresMigrationPrompt
                       ? cfg.migrationHint
                       : (!cfg.apiKey.isEmpty()
                              ? QStringLiteral("Используется облачный API из Настроек: модель %1 (%2).")
                                    .arg(cfg.modelName, cfg.effectiveUrl)
                              : QStringLiteral("API-ключ для облачной модели ещё не задан в Настройках.")));
        cdl->addWidget(makeLabel(msg, (!offlineOnly_ && !cfg.apiKey.isEmpty() && !cfg.requiresMigrationPrompt)
                                          ? QStringLiteral("good")
                                          : QStringLiteral("warning"),
                                 true, p));
        directStack_->addWidget(p);
    }

    cl->addWidget(directStack_);
    tl->addWidget(card);

    busyRow_ = makeCard(tab);
    auto* bl = new QHBoxLayout(busyRow_);
    bl->setContentsMargins(10, 6, 10, 6);
    busyLabel_ = makeLabel(QStringLiteral("Отправка запроса…"), QStringLiteral("tiny"), false, busyRow_);
    busyBar_ = new QProgressBar(busyRow_);
    busyBar_->setRange(0, 0);
    busyBar_->setFixedWidth(180);
    bl->addWidget(busyLabel_, 1);
    bl->addWidget(busyBar_);
    bl->addWidget(makeButton(QStringLiteral("Отменить"), [this]() { cancelDirectAi(); },
                             QStringLiteral("close"), QStringLiteral("mini"), {}, busyRow_));
    busyRow_->hide();
    tl->addWidget(busyRow_);

    directRunBtn_ = makeButton(QStringLiteral("Построить связи через Unsloth"), [this]() { runDirectAi(); },
                               QStringLiteral("sparkle"), QStringLiteral("primary"), {}, tab);
    directRunBtn_->setEnabled(scopeItems_.size() >= 2);

    auto* runRow = new QHBoxLayout();
    runRow->addWidget(makeLabel(
        QStringLiteral("Модель получит только названия папок и число страниц (без путей диска) "
                       "и вернёт черновик связей для предпросмотра на графе."),
        QStringLiteral("tiny"), true, tab), 1);
    runRow->addWidget(directRunBtn_);
    tl->addLayout(runRow);
    tl->addStretch(1);

    connect(directProvider_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { updateDirectUi(); });
    updateDirectUi();

    tabs_->addTab(tab, QStringLiteral("Unsloth / Прямой ИИ"));
}

void ExternalAIDialog::buildMcpTab() {
    auto* scroll = new QScrollArea(tabs_);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* tab = new QWidget(scroll);
    auto* tl = new QVBoxLayout(tab);
    tl->setContentsMargins(14, 14, 14, 12);
    tl->setSpacing(10);
    scroll->setWidget(tab);

    tl->addWidget(makeLabel(
        QStringLiteral("Входящие предложения от Antigravity / Codex / Unsloth Studio (через MCP)"),
        QStringLiteral("section"), false, tab));

    propList_ = new QListWidget(tab);
    propList_->setSelectionMode(QAbstractItemView::SingleSelection);
    propList_->setMinimumHeight(90);
    tl->addWidget(propList_);

    auto* btnRow = new QHBoxLayout();
    btnPreviewMcp_ = makeButton(QStringLiteral("Показать на графе"), [this]() { previewSelectedProposal(); },
                                QStringLiteral("eye"), QStringLiteral("primary"), {}, tab);
    btnDelMcp_ = makeButton(QStringLiteral("Удалить"), [this]() { deleteSelectedProposal(); },
                            QStringLiteral("trash"), QStringLiteral("flat"), {}, tab);
    btnRow->addWidget(btnPreviewMcp_);
    btnRow->addWidget(btnDelMcp_);
    btnRow->addWidget(makeButton(QStringLiteral("Проверить новые"), [this]() { refreshProposals(); },
                                 QStringLiteral("scan"), QStringLiteral("flat"), {}, tab));
    btnRow->addStretch(1);
    tl->addLayout(btnRow);

    // 1-click MCP client registration & Unsloth JSON export (G11)
    QFrame* setupCard = makeCard(tab);
    auto* scl = new QVBoxLayout(setupCard);
    scl->setContentsMargins(12, 10, 12, 10);
    scl->setSpacing(6);
    scl->addWidget(makeLabel(QStringLiteral("Подключить ИИ-клиент в 1 клик (нативный manga-manager-mcp.exe)"),
                             QStringLiteral("section"), false, setupCard));
    for (const core::MCPClientStatus& st : core::detectMcpClients()) {
        auto* r = new QHBoxLayout();
        r->setSpacing(8);
        r->addWidget(makeLabel(st.name, QStringLiteral("section"), false, setupCard));
        auto* badge = makeLabel(
            st.connected ? QStringLiteral("Подключён")
                         : (st.installed ? QStringLiteral("Найден") : QStringLiteral("Не найден")),
            st.connected ? QStringLiteral("good") : QStringLiteral("tiny"), false, setupCard);
        const QString cid = st.id;
        auto* btn = makeButton(
            st.connected ? QStringLiteral("Обновить") : QStringLiteral("Подключить"),
            [this, cid]() { (void)connectMcpClientById(cid); },
            QStringLiteral("check"), st.connected ? QStringLiteral("flat") : QStringLiteral("primary"),
            st.configPath, setupCard);
        r->addWidget(badge, 1);
        r->addWidget(btn);
        scl->addLayout(r);
        mcpClientBadges_.insert(cid, badge);
        mcpClientBtns_.insert(cid, btn);
    }
    auto* snipRow = new QHBoxLayout();
    snipRow->addWidget(makeButton(
        QStringLiteral("Копировать JSON"),
        [this]() {
            if (QApplication::clipboard()) {
                QApplication::clipboard()->setText(core::buildJsonMcpSnippet());
            }
            if (mcpSetupStatus_) {
                mcpSetupStatus_->setText(QStringLiteral("JSON-конфиг MCP скопирован."));
                mcpSetupStatus_->show();
            }
        },
        QStringLiteral("open"), QStringLiteral("flat"), {}, setupCard));
    snipRow->addWidget(makeButton(
        QStringLiteral("Копировать TOML (Codex)"),
        [this]() {
            if (QApplication::clipboard()) {
                QApplication::clipboard()->setText(core::buildCodexTomlSnippet());
            }
            if (mcpSetupStatus_) {
                mcpSetupStatus_->setText(QStringLiteral("TOML для Codex скопирован."));
                mcpSetupStatus_->show();
            }
        },
        QStringLiteral("open"), QStringLiteral("flat"), {}, setupCard));
    snipRow->addWidget(makeButton(
        QStringLiteral("Экспорт JSON для Unsloth…"),
        [this]() {
            const QString dest = QFileDialog::getSaveFileName(
                this, QStringLiteral("Сохранить MCP JSON для Unsloth Studio"),
                QStringLiteral("manga-manager-ai-mcp.json"),
                QStringLiteral("JSON (*.json)"));
            if (!dest.isEmpty()) {
                (void)exportUnslothMcpJsonTo(dest);
            }
        },
        QStringLiteral("folder"), QStringLiteral("flat"), {}, setupCard));
    snipRow->addStretch(1);
    scl->addLayout(snipRow);

    mcpSetupStatus_ = makeLabel({}, QStringLiteral("tiny"), true, setupCard);
    mcpSetupStatus_->hide();
    scl->addWidget(mcpSetupStatus_);
    tl->addWidget(setupCard);
    tl->addStretch(1);

    tabs_->addTab(scroll, QStringLiteral("Прямое подключение (MCP)"));
    refreshProposals();
}

void ExternalAIDialog::buildCopyPasteTab() {
    auto* tab = new QWidget(tabs_);
    auto* tl = new QVBoxLayout(tab);
    tl->setContentsMargins(14, 14, 14, 12);
    tl->setSpacing(10);

    QFrame* step1 = makeCard(tab);
    auto* s1 = new QVBoxLayout(step1);
    s1->setContentsMargins(12, 10, 12, 10);
    s1->setSpacing(6);
    s1->addWidget(makeLabel(
        QStringLiteral("Шаг 1. Скопируйте список папок (%1 шт.) и отправьте в любой ИИ").arg(scopeItems_.size()),
        QStringLiteral("section"), false, step1));
    s1->addWidget(makeLabel(
        QStringLiteral("В буфер скопируется готовая инструкция и список названий без личных путей диска."),
        QStringLiteral("tiny"), true, step1));
    copyStatus_ = makeLabel({}, QStringLiteral("good"), false, step1);
    auto* s1Btns = new QHBoxLayout();
    s1Btns->addWidget(makeButton(
        QStringLiteral("Скопировать задачу для ИИ"),
        [this]() {
            if (QApplication::clipboard()) {
                QApplication::clipboard()->setText(promptText_);
            }
            copyStatus_->setText(QStringLiteral("Скопировано! Вставьте в чат с ИИ."));
        },
        QStringLiteral("check"), QStringLiteral("primary"), {}, step1));
    s1Btns->addWidget(makeButton(
        QStringLiteral("Сохранить в файл .txt"),
        [this]() {
            const QString dest = QFileDialog::getSaveFileName(
                this, QStringLiteral("Сохранить задачу для ИИ"),
                QStringLiteral("manga_relations_prompt.txt"), QStringLiteral("Text (*.txt)"));
            if (dest.isEmpty()) return;
            QFile f(dest);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(promptText_.toUtf8());
                copyStatus_->setText(QStringLiteral("Сохранено в файл."));
            }
        },
        QStringLiteral("folder"), QStringLiteral("flat"), {}, step1));
    s1Btns->addWidget(copyStatus_);
    s1Btns->addStretch(1);
    s1->addLayout(s1Btns);
    tl->addWidget(step1);

    tl->addWidget(makeLabel(QStringLiteral("Шаг 2. Вставьте JSON-ответ от ИИ сюда"),
                            QStringLiteral("section"), false, tab));
    replyEdit_ = new QPlainTextEdit(tab);
    replyEdit_->setPlaceholderText(QStringLiteral(
        "Вставьте ответ ИИ целиком (программа сама найдёт JSON внутри), например:\n"
        "{\"series_title\": \"...\", \"edges\": [{\"from\": \"W1\", \"to\": \"W2\", \"kind\": \"sequel\"}]}"));
    tl->addWidget(replyEdit_, 1);

    auto* bottom = new QHBoxLayout();
    bottom->addWidget(makeButton(
        QStringLiteral("Загрузить из файла .json"),
        [this]() {
            const QString src = QFileDialog::getOpenFileName(
                this, QStringLiteral("Открыть JSON со связями"), {},
                QStringLiteral("JSON (*.json *.txt)"));
            if (src.isEmpty()) return;
            QFile f(src);
            if (f.open(QIODevice::ReadOnly)) {
                replyEdit_->setPlainText(QString::fromUtf8(f.readAll()));
            }
        },
        QStringLiteral("folder"), QStringLiteral("flat"), {}, tab));
    bottom->addStretch(1);
    bottom->addWidget(makeButton(QStringLiteral("Показать связи на графе"),
                                 [this]() { parsePastedReply(); },
                                 QStringLiteral("sparkle"), QStringLiteral("primary"), {}, tab));
    tl->addLayout(bottom);

    tabs_->addTab(tab, QStringLiteral("Скопировать / Вставить"));
}

void ExternalAIDialog::updateDirectUi() {
    const QString prov = directProvider_->currentData().toString();
    const bool blockedOffline = offlineOnly_ && (prov == QStringLiteral("cloud_api") || isCliId(prov));
    if (prov == QStringLiteral("unsloth_studio")) {
        directStack_->setCurrentIndex(0);
        directRunBtn_->setText(QStringLiteral("Построить связи через Unsloth Studio"));
    } else if (prov == QStringLiteral("gguf")) {
        directStack_->setCurrentIndex(1);
        directRunBtn_->setText(QStringLiteral("Построить связи через Unsloth (.gguf)"));
    } else if (isCliId(prov)) {
        directStack_->setCurrentIndex(2);
        const auto info = cliAgents_.value(prov);
        cliWebCheck_->setVisible(prov == QStringLiteral("codex_cli"));
        cliNote_->setText(QStringLiteral("%1: %2").arg(info.name, info.note));
        directRunBtn_->setText(QStringLiteral("Отправить в %1").arg(info.name));
    } else if (prov == QStringLiteral("server")) {
        directStack_->setCurrentIndex(3);
        directRunBtn_->setText(QStringLiteral("Построить связи через локальный сервер"));
    } else {
        directStack_->setCurrentIndex(4);
        directRunBtn_->setText(QStringLiteral("Построить связи через облачный API"));
    }
    directRunBtn_->setEnabled(!blockedOffline && scopeItems_.size() >= 2);
}

QString ExternalAIDialog::selectedGgufPath() const {
    const int idx = ggufCombo_->currentIndex();
    const QString dataPath = idx >= 0 ? ggufCombo_->itemData(idx).toString() : QString{};
    const QString txt = ggufCombo_->currentText().trimmed();
    if (!dataPath.isEmpty() && idx >= 0 && txt == ggufCombo_->itemText(idx)) {
        return dataPath;
    }
    return txt;
}

void ExternalAIDialog::saveDirectPrefs() {
    if (!store_) return;
    core::JsonObject merged = savedAi_;
    merged.insert(QStringLiteral("unsloth_url"),
                  unslothUrl_->text().trimmed().isEmpty()
                      ? QString::fromLatin1(core::kUnslothDefaultUrl)
                      : unslothUrl_->text().trimmed());
    merged.insert(QStringLiteral("unsloth_api_key"), unslothKey_->text().trimmed());
    merged.insert(QStringLiteral("unsloth_model"), unslothModel_->currentText().trimmed());
    merged.insert(QStringLiteral("gguf_path"), selectedGgufPath());
    merged.insert(QStringLiteral("server_url"), serverUrl_->currentText().trimmed());
    merged.insert(QStringLiteral("cli_web_search"), cliWebCheck_->isChecked());
    savedAi_ = merged;
    store_->set(QStringLiteral("ai_assistant"), core::JsonValue(std::move(merged)));
}

core::AIEndpoint ExternalAIDialog::buildDirectEndpoint() const {
    const QString prov = directProvider_->currentData().toString();
    if (offlineOnly_ && (prov == QStringLiteral("cloud_api") || isCliId(prov))) {
        throw core::ModelError(QStringLiteral(
            "Включён режим «Только офлайн на этом ПК» — внешние запросы отключены."));
    }
    if (prov == QStringLiteral("cloud_api") && !core::isCloudAiAllowed(savedAi_)) {
        throw core::ModelError(QStringLiteral(
            "Облачный ИИ требует явного согласия в Настройках («Облачный ИИ по ключу»)."));
    }
    if (prov == QStringLiteral("unsloth_studio")) {
        return core::AIEndpoint{
            QStringLiteral("unsloth_studio"),
            unslothUrl_->text().trimmed().isEmpty() ? QString::fromLatin1(core::kUnslothDefaultUrl)
                                                    : unslothUrl_->text().trimmed(),
            unslothModel_->currentText().trimmed(),
            unslothKey_->text().trimmed(),
            false,
        };
    }
    if (prov == QStringLiteral("gguf")) {
        return core::AIEndpoint{QStringLiteral("gguf"), selectedGgufPath(), {}, {}, false};
    }
    if (isCliId(prov)) {
        return core::AIEndpoint{QStringLiteral("cli_agent"), prov, {}, {}, cliWebCheck_->isChecked()};
    }
    if (prov == QStringLiteral("server")) {
        return core::AIEndpoint{QStringLiteral("server"), serverUrl_->currentText().trimmed(), {}, {}, false};
    }
    return core::buildCloudEndpointFromSettings(savedAi_, false);
}

core::LocalServerProbeResult ExternalAIDialog::probeUnsloth() {
    const QString url = unslothUrl_->text().trimmed().isEmpty()
                            ? QString::fromLatin1(core::kUnslothDefaultUrl)
                            : unslothUrl_->text().trimmed();
    const auto res = core::probeLocalServerDetailed(url, unslothKey_->text().trimmed());
    unslothStatus_->setText(res.message);
    if (res.ok && !res.models.isEmpty()) {
        unslothModel_->clear();
        for (const QString& m : res.models) unslothModel_->addItem(m);
        unslothModel_->setCurrentIndex(0);
    }
    return res;
}

core::LocalServerProbeResult ExternalAIDialog::probeOtherServer() {
    const auto res = core::probeLocalServerDetailed(serverUrl_->currentText().trimmed());
    srvStatus_->setText(res.message);
    return res;
}

void ExternalAIDialog::runDirectAi() {
    if (worker_ != nullptr) return;
    directError_->hide();
    lastError_.clear();

    core::AIEndpoint ep;
    try {
        ep = buildDirectEndpoint();
    } catch (const std::exception& exc) {
        lastError_ = QString::fromUtf8(exc.what());
        directError_->setText(lastError_);
        directError_->show();
        return;
    }

    saveDirectPrefs();
    cancelFlag_.store(false);
    busyLabel_->setText(QStringLiteral("Отправка запроса в ИИ…"));
    busyRow_->show();
    directRunBtn_->setEnabled(false);

    worker_ = new RelationsWorkerThread(
        dbPath_,
        scopeItems_,
        existingEdges_,
        ep,
        authorLabel_,
        &cancelFlag_,
        [this](int, int, const QString& msg) {
            QMetaObject::invokeMethod(
                this, [this, msg]() { busyLabel_->setText(msg); }, Qt::QueuedConnection);
        },
        [this](const std::optional<core::ExternalProposal>& prop, const QString& err) {
            QMetaObject::invokeMethod(
                this, [this, prop, err]() { onDirectAiDone(prop, err); }, Qt::QueuedConnection);
        },
        this);
    worker_->start();
}

void ExternalAIDialog::cancelDirectAi() {
    cancelFlag_.store(true);
}

void ExternalAIDialog::waitForWorker(int timeoutMs) {
    if (worker_ != nullptr) {
        worker_->wait(timeoutMs);
        QApplication::processEvents();
    }
}

void ExternalAIDialog::onDirectAiDone(const std::optional<core::ExternalProposal>& proposal,
                                      const QString& error) {
    if (worker_ != nullptr) {
        worker_->wait(1500);
        worker_->deleteLater();
        worker_ = nullptr;
    }
    busyRow_->hide();
    updateDirectUi();

    if (!error.isEmpty()) {
        lastError_ = error;
        directError_->setText(error);
        directError_->show();
        return;
    }
    if (!proposal.has_value()) {
        return;
    }
    outcome_.accepted = true;
    outcome_.proposal = *proposal;
    outcome_.proposalId.clear();
    accept();
}

bool ExternalAIDialog::parsePastedReply() {
    lastError_.clear();
    const QString raw = replyEdit_->toPlainText().trimmed();
    if (raw.isEmpty()) {
        lastError_ = QStringLiteral("Вставьте JSON-ответ от внешнего ИИ.");
        directError_->setText(lastError_);
        directError_->show();
        return false;
    }
    try {
        const auto& targets = !visibleItems_.empty() ? visibleItems_ : allItems_;
        const core::ExternalProposal prop =
            core::parseExternalAiReply(raw, targets, shortMap_, QStringLiteral("Внешний ИИ"));
        outcome_.accepted = true;
        outcome_.proposal = prop;
        outcome_.proposalId.clear();
        accept();
        return true;
    } catch (const std::exception& exc) {
        lastError_ = QString::fromUtf8(exc.what());
        directError_->setText(lastError_);
        directError_->show();
        return false;
    }
}

void ExternalAIDialog::refreshProposals() {
    storedProposals_.clear();
    propList_->clear();
    if (store_) {
        storedProposals_ = store_->listProposals();
    }
    if (storedProposals_.empty()) {
        auto* item = new QListWidgetItem(
            QStringLiteral("Пока нет входящих предложений от MCP-ассистентов."));
        item->setFlags(Qt::NoItemFlags);
        propList_->addItem(item);
        btnPreviewMcp_->setEnabled(false);
        btnDelMcp_->setEnabled(false);
        return;
    }
    for (const auto& p : storedProposals_) {
        const core::JsonObject payload =
            p.payload.isObject() ? p.payload.asObject() : core::JsonObject{};
        const auto* ev = payload.find(QStringLiteral("edges"));
        const auto* av = payload.find(QStringLiteral("author_updates"));
        const int nEdges = (ev && ev->isArray()) ? static_cast<int>(ev->asArray().size()) : 0;
        const int nAuth = (av && av->isObject()) ? static_cast<int>(av->asObject().size()) : 0;
        QString label = p.summary;
        if (label.isEmpty()) label = payload.value(QStringLiteral("series_title")).toString();
        if (label.isEmpty()) label = QStringLiteral("Граф связей");
        const QString caption = QStringLiteral("%1  ·  %2  ·  %3 (связей: %4, авторов: %5)")
                                    .arg(p.created.left(16), p.source, label)
                                    .arg(nEdges)
                                    .arg(nAuth);
        propList_->addItem(caption);
    }
    propList_->setCurrentRow(0);
    btnPreviewMcp_->setEnabled(true);
    btnDelMcp_->setEnabled(true);
}

bool ExternalAIDialog::previewSelectedProposal() {
    const int idx = propList_->currentRow();
    if (idx < 0 || static_cast<std::size_t>(idx) >= storedProposals_.size()) {
        return false;
    }
    const core::AiProposal& rec = storedProposals_[static_cast<std::size_t>(idx)];
    const core::JsonObject payload =
        rec.payload.isObject() ? rec.payload.asObject() : core::JsonObject{};
    outcome_.accepted = true;
    outcome_.proposal = core::ExternalProposal::fromPayload(rec.source, payload);
    outcome_.proposalId = rec.id;
    accept();
    return true;
}

bool ExternalAIDialog::deleteSelectedProposal() {
    const int idx = propList_->currentRow();
    if (!store_ || idx < 0 || static_cast<std::size_t>(idx) >= storedProposals_.size()) {
        return false;
    }
    store_->deleteProposal(storedProposals_[static_cast<std::size_t>(idx)].id);
    refreshProposals();
    return true;
}

void ExternalAIDialog::refreshMcpClients() {
    for (const core::MCPClientStatus& st : core::detectMcpClients()) {
        if (QLabel* badge = mcpClientBadges_.value(st.id, nullptr)) {
            badge->setText(st.connected ? QStringLiteral("Подключён")
                                        : (st.installed ? QStringLiteral("Найден") : QStringLiteral("Не найден")));
        }
        if (QPushButton* btn = mcpClientBtns_.value(st.id, nullptr)) {
            btn->setText(st.connected ? QStringLiteral("Обновить") : QStringLiteral("Подключить"));
            btn->setToolTip(st.configPath);
        }
    }
}

bool ExternalAIDialog::connectMcpClientById(const QString& clientId, QString* errorOut) {
    try {
        const core::MCPClientStatus st = core::connectMcpClient(clientId);
        refreshMcpClients();
        if (mcpSetupStatus_) {
            mcpSetupStatus_->setText(QStringLiteral("%1 подключён (%2).").arg(st.name, st.configPath));
            mcpSetupStatus_->show();
        }
        return true;
    } catch (const std::exception& exc) {
        const QString err = QString::fromUtf8(exc.what());
        if (errorOut) *errorOut = err;
        if (mcpSetupStatus_) {
            mcpSetupStatus_->setText(err);
            mcpSetupStatus_->show();
        }
        return false;
    }
}

bool ExternalAIDialog::exportUnslothMcpJsonTo(const QString& filePath, QString* errorOut) {
    QString err;
    const bool ok = core::exportUnslothMcpJson(filePath, {}, &err);
    if (!ok) {
        if (errorOut) *errorOut = err;
        if (mcpSetupStatus_) {
            mcpSetupStatus_->setText(err);
            mcpSetupStatus_->show();
        }
        return false;
    }
    if (mcpSetupStatus_) {
        mcpSetupStatus_->setText(QStringLiteral("JSON для Unsloth сохранён: %1").arg(core::normalizeWinPath(filePath)));
        mcpSetupStatus_->show();
    }
    return true;
}

void ExternalAIDialog::closeEvent(QCloseEvent* event) {
    cancelDirectAi();
    waitForWorker(1500);
    QDialog::closeEvent(event);
}

}  // namespace mma::ui
