#include "ui/smart_assistant_dialog.hpp"

#include "core/agent_cli.hpp"
#include "core/authors.hpp"
#include "core/catalog.hpp"
#include "core/diagnostics.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QMetaObject>
#include <QScrollArea>
#include <QSet>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>

namespace mma::ui {

namespace {

class SmartCascadeWorker final : public QThread {
public:
    explicit SmartCascadeWorker(std::function<void()> fn, QObject* parent = nullptr)
        : QThread(parent), fn_(std::move(fn)) {}

protected:
    void run() override {
        if (fn_) fn_();
    }

private:
    std::function<void()> fn_;
};

QString aiEndpointDisplayLabel(const core::AIEndpoint& ep) {
    if (ep.mode == QLatin1String("gguf")) {
        return QStringLiteral("Локальный Unsloth (.gguf)");
    }
    if (ep.mode == QLatin1String("unsloth_studio")) {
        return QStringLiteral("Локальный Unsloth Studio");
    }
    if (ep.mode == QLatin1String("server")) {
        return QStringLiteral("Локальный сервер ИИ");
    }
    if (ep.mode == QLatin1String("cloud_api")) {
        return QStringLiteral("Облачный API (%1)").arg(ep.modelName);
    }
    if (ep.mode == QLatin1String("cli_agent")) {
        return QStringLiteral("CLI-агент (%1)").arg(ep.target);
    }
    return ep.mode;
}

void addUniqueSource(QStringList& list, const QString& label) {
    const QString clean = label.trimmed();
    if (!clean.isEmpty() && !list.contains(clean)) {
        list.push_back(clean);
    }
}

}  // namespace

QString SmartAssistantDialog::contextTitle(SmartAssistantContext ctx) {
    switch (ctx) {
        case SmartAssistantContext::Library:
            return QStringLiteral("Умный помощник · Библиотека (авторы, теги и метаданные)");
        case SmartAssistantContext::Graph:
            return QStringLiteral("Умный помощник · Связи (граф продолжений и пропусков)");
        case SmartAssistantContext::Builder:
            return QStringLiteral("Умный помощник · Сборка (порядок глав и споры каталогов)");
        case SmartAssistantContext::Ready:
            return QStringLiteral("Умный помощник · Готовые (проверка порядка сборника)");
    }
    return QStringLiteral("Умный помощник");
}

QString SmartAssistantDialog::contextCode(SmartAssistantContext ctx) {
    switch (ctx) {
        case SmartAssistantContext::Library:
            return QStringLiteral("library");
        case SmartAssistantContext::Graph:
            return QStringLiteral("graph");
        case SmartAssistantContext::Builder:
            return QStringLiteral("builder");
        case SmartAssistantContext::Ready:
            return QStringLiteral("ready");
    }
    return QStringLiteral("library");
}

SmartAssistantDialog::SmartAssistantDialog(core::Store* store,
                                           const AppConfig& config,
                                           SmartAssistantContext context,
                                           const std::vector<core::Item>& allItems,
                                           const std::vector<core::Item>& focusItems,
                                           const std::vector<core::GraphEdge>& existingEdges,
                                           const QString& seriesTitle,
                                           const QString& author,
                                           QWidget* parent)
    : QDialog(parent),
      store_(store),
      dbPath_(store ? store->path() : QString()),
      config_(config),
      context_(context),
      allItems_(allItems),
      existingEdges_(existingEdges),
      initialTitle_(seriesTitle.trimmed()),
      initialAuthor_(author.trimmed()) {
    for (const core::Item& it : focusItems) {
        if (!it.offline) {
            focusItems_.push_back(it);
        }
    }
    if (focusItems_.empty() && context_ == SmartAssistantContext::Library) {
        for (const core::Item& it : allItems_) {
            if (!it.offline && it.author.isEmpty()) {
                focusItems_.push_back(it);
                if (focusItems_.size() >= 15) break;
            }
        }
        if (focusItems_.empty()) {
            for (const core::Item& it : allItems_) {
                if (!it.offline) {
                    focusItems_.push_back(it);
                    if (focusItems_.size() >= 10) break;
                }
            }
        }
    }
    if (initialTitle_.isEmpty() && !focusItems_.empty()) {
        initialTitle_ = focusItems_.front().title;
    }
    if (initialAuthor_.isEmpty()) {
        for (const core::Item& it : focusItems_) {
            if (!it.author.isEmpty()) {
                initialAuthor_ = it.author;
                break;
            }
        }
    }

    reloadSharedSettings();
    prepareManualPrompt();

    setWindowTitle(contextTitle(context_));
    resize(960, 700);
    setMinimumSize(760, 560);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 16, 20, 16);
    root->setSpacing(10);

    auto* headerRow = new QHBoxLayout();
    contextHeader_ = makeLabel(contextTitle(context_), QStringLiteral("headline"), true, this);
    headerRow->addWidget(contextHeader_, 1);
    headerRow->addWidget(makeButton(
        QStringLiteral("Настройки режима…"),
        [this]() {
            if (openSettingsHook_) {
                openSettingsHook_();
                reloadSharedSettings();
            }
        },
        QStringLiteral("settings"), QStringLiteral("flat"), {}, this));
    root->addLayout(headerRow);

    modeBadge_ = makeLabel({}, QStringLiteral("tiny"), true, this);
    root->addWidget(modeBadge_);
    reloadSharedSettings();

    errorBanner_ = makeLabel({}, QStringLiteral("warning"), true, this);
    errorBanner_->hide();
    root->addWidget(errorBanner_);

    tabs_ = new QTabWidget(this);
    root->addWidget(tabs_, 1);

    buildCascadeTab();
    buildManualTab();
    buildMcpAndClassicTab();

    auto* footer = new QHBoxLayout();
    footer->addStretch(1);
    cancelBtn_ = makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, {}, {}, this);
    applyBtn_ = makeButton(QStringLiteral("Применить выбранное"), [this]() { (void)applyPreview(); },
                           QStringLiteral("check"), QStringLiteral("primary"), {}, this);
    applyBtn_->setEnabled(false);
    footer->addWidget(cancelBtn_);
    footer->addWidget(applyBtn_);
    root->addLayout(footer);
}

SmartAssistantDialog::~SmartAssistantDialog() {
    cancelCascade();
    waitForCascade(2000);
}

void SmartAssistantDialog::reloadSharedSettings() {
    savedAi_.clear();
    if (store_ != nullptr) {
        const auto val = store_->get(QStringLiteral("ai_assistant"));
        if (val.has_value() && val->isObject()) {
            savedAi_ = val->asObject();
        }
    }
    offlineOnly_ = config_.offlineOnly || !core::isExternalNetworkAllowed(savedAi_);
    cloudAllowed_ = !offlineOnly_ && core::isCloudAiAllowed(savedAi_);
    allowCoverSha1_ = !offlineOnly_ && config_.allowCoverSha1 && core::isCoverSha1LookupAllowed(savedAi_);

    if (modeBadge_ != nullptr) {
        QString text;
        if (offlineOnly_) {
            text = QStringLiteral(
                "Режим: Только офлайн на этом ПК — внешние каталоги и облако отключены; "
                "используются локальные данные, локальные модели и ручной обмен.");
        } else if (cloudAllowed_) {
            text = QStringLiteral(
                "Режим: Облачный ИИ по ключу (согласие подтверждено) — сначала разрешённые каталоги, "
                "при пробеле или споре подключается разрешённый ИИ.");
        } else {
            text = QStringLiteral(
                "Режим: Авто — сначала разрешённые каталоги, при пробеле или споре подключается "
                "локальный ИИ (облако без согласия отключено).");
        }
        modeBadge_->setText(text);
    }
}

std::optional<core::AIEndpoint> SmartAssistantDialog::resolveAllowedAiEndpoint(QString* labelOut) const {
    const core::UnslothLocalStatus us = core::detectUnslothLocal(savedAi_);

    // 1. Prefer local Unsloth GGUF if ready on this PC (works in all modes including OfflineOnly!)
    if (us.ggufReady()) {
        core::AIEndpoint ep{QStringLiteral("gguf"), us.defaultGgufPath, {}, {}, false};
        if (labelOut) *labelOut = aiEndpointDisplayLabel(ep);
        return ep;
    }

    // 2. Configured local Unsloth Studio (explicit key or model or URL configured in savedAi_)
    const QString studioUrl = savedAi_.value(QStringLiteral("unsloth_url")).toString().trimmed();
    const QString studioKey = savedAi_.value(QStringLiteral("unsloth_api_key")).toString().trimmed();
    const QString studioModel = savedAi_.value(QStringLiteral("unsloth_model")).toString().trimmed();
    if (!studioKey.isEmpty() || !studioModel.isEmpty() ||
        (!studioUrl.isEmpty() && studioUrl != QString::fromLatin1(core::kUnslothDefaultUrl))) {
        core::AIEndpoint ep{
            QStringLiteral("unsloth_studio"),
            studioUrl.isEmpty() ? QString::fromLatin1(core::kUnslothDefaultUrl) : studioUrl,
            studioModel,
            studioKey,
            false,
        };
        if (labelOut) *labelOut = aiEndpointDisplayLabel(ep);
        return ep;
    }

    // 3. Explicit other local server URL
    const QString localSrv = savedAi_.value(QStringLiteral("server_url")).toString().trimmed();
    if (!localSrv.isEmpty()) {
        core::AIEndpoint ep{QStringLiteral("server"), localSrv, {}, {}, false};
        if (labelOut) *labelOut = aiEndpointDisplayLabel(ep);
        return ep;
    }

    // 4. Cloud API — strictly ONLY if NOT offlineOnly AND explicit cloud consent is granted!
    if (!offlineOnly_ && cloudAllowed_) {
        try {
            core::AIEndpoint ep = core::buildCloudEndpointFromSettings(savedAi_, /*enforceAccessPolicy=*/true);
            if (labelOut) *labelOut = aiEndpointDisplayLabel(ep);
            return ep;
        } catch (const core::ModelError&) {
            // Incomplete or unmigrated cloud config
        }
    }

    return std::nullopt;
}

void SmartAssistantDialog::buildCascadeTab() {
    auto* tab = new QWidget(tabs_);
    auto* tl = new QVBoxLayout(tab);
    tl->setContentsMargins(14, 12, 14, 12);
    tl->setSpacing(10);

    auto* topCard = makeCard(tab);
    auto* topL = new QHBoxLayout(topCard);
    topL->setContentsMargins(12, 10, 12, 10);
    topL->setSpacing(10);
    topL->addWidget(makeLabel(
        QStringLiteral("Объектов в контексте: %1. Сначала проверяются разрешённые каталоги; "
                       "разрешённый ИИ вызывается только при пробеле или споре между источниками.")
            .arg(focusItems_.size()),
        QStringLiteral("muted"), true, topCard), 1);
    runBtn_ = makeButton(QStringLiteral("Запустить умный поиск"), [this]() { runSmartCascade(); },
                         QStringLiteral("sparkle"), QStringLiteral("primary"), {}, topCard);
    runBtn_->setEnabled(!focusItems_.empty());
    topL->addWidget(runBtn_);
    tl->addWidget(topCard);

    busyRow_ = makeCard(tab);
    auto* bl = new QHBoxLayout(busyRow_);
    bl->setContentsMargins(10, 6, 10, 6);
    busyLabel_ = makeLabel(QStringLiteral("Выполняется проверка…"), QStringLiteral("tiny"), false, busyRow_);
    busyBar_ = new QProgressBar(busyRow_);
    busyBar_->setRange(0, 0);
    busyBar_->setFixedWidth(180);
    stopBtn_ = makeButton(QStringLiteral("Остановить"), [this]() { cancelCascade(); },
                          QStringLiteral("close"), QStringLiteral("mini"), {}, busyRow_);
    bl->addWidget(busyLabel_, 1);
    bl->addWidget(busyBar_);
    bl->addWidget(stopBtn_);
    busyRow_->hide();
    tl->addWidget(busyRow_);

    tl->addWidget(makeLabel(QStringLiteral("Источники и ход проверки (каскад)"),
                            QStringLiteral("section"), false, tab));
    sourcesList_ = new QListWidget(tab);
    sourcesList_->setMaximumHeight(130);
    tl->addWidget(sourcesList_);

    previewSummary_ = makeLabel(
        QStringLiteral("Предпросмотр появится после запуска или ручного ввода. "
                       "Изменения применяются только по кнопке «Применить выбранное»."),
        QStringLiteral("muted"), true, tab);
    tl->addWidget(previewSummary_);

    previewList_ = new QListWidget(tab);
    tl->addWidget(previewList_, 1);

    tabs_->addTab(tab, QStringLiteral("Автопомощник (каскад)"));
}

void SmartAssistantDialog::buildManualTab() {
    auto* tab = new QWidget(tabs_);
    auto* tl = new QVBoxLayout(tab);
    tl->setContentsMargins(14, 12, 14, 12);
    tl->setSpacing(10);

    tl->addWidget(makeLabel(
        QStringLiteral("Ручной обмен: скопируйте задачу для любого чата с ИИ или вставьте список оглавления / JSON-ответ."),
        QStringLiteral("muted"), true, tab));

    auto* copyRow = new QHBoxLayout();
    copyRow->addWidget(makeButton(
        QStringLiteral("Скопировать задачу для ИИ"),
        [this]() {
            if (QApplication::clipboard()) {
                QApplication::clipboard()->setText(manualPromptText_);
            }
            if (manualCopyStatus_) {
                manualCopyStatus_->setText(QStringLiteral("Задача скопирована в буфер обмена (без личных путей диска)."));
            }
        },
        QStringLiteral("open"), QStringLiteral("flat"), {}, tab));
    manualCopyStatus_ = makeLabel({}, QStringLiteral("good"), false, tab);
    copyRow->addWidget(manualCopyStatus_, 1);
    tl->addLayout(copyRow);

    manualInputEdit_ = new QPlainTextEdit(tab);
    manualInputEdit_->setPlaceholderText(
        context_ == SmartAssistantContext::Graph
            ? QStringLiteral("Вставьте JSON со связями от ИИ (edges / missing / author_updates)…")
            : QStringLiteral("Вставьте JSON-ответ ИИ или пронумерованный список глав (оглавление)…"));
    tl->addWidget(manualInputEdit_, 1);

    manualStatus_ = makeLabel({}, QStringLiteral("tiny"), true, tab);
    tl->addWidget(manualStatus_);

    auto* actRow = new QHBoxLayout();
    actRow->addStretch(1);
    actRow->addWidget(makeButton(QStringLiteral("Разобрать в предпросмотр"),
                                 [this]() { (void)parseManualInput(); },
                                 QStringLiteral("eye"), QStringLiteral("primary"), {}, tab));
    tl->addLayout(actRow);

    tabs_->addTab(tab, QStringLiteral("Ручной обмен (JSON / список)"));
}

void SmartAssistantDialog::buildMcpAndClassicTab() {
    auto* tab = new QWidget(tabs_);
    auto* tl = new QVBoxLayout(tab);
    tl->setContentsMargins(14, 12, 14, 12);
    tl->setSpacing(10);

    tl->addWidget(makeLabel(QStringLiteral("Входящие предложения от MCP (Antigravity / Codex / Unsloth)"),
                            QStringLiteral("section"), false, tab));
    mcpInboxList_ = new QListWidget(tab);
    mcpInboxList_->setMaximumHeight(160);
    tl->addWidget(mcpInboxList_);

    auto* mcpBtns = new QHBoxLayout();
    mcpBtns->addWidget(makeButton(
        QStringLiteral("Показать в предпросмотре"),
        [this]() { (void)previewMcpProposal(mcpInboxList_->currentRow()); },
        QStringLiteral("eye"), QStringLiteral("primary"), {}, tab));
    mcpBtns->addWidget(makeButton(
        QStringLiteral("Обновить список"), [this]() { refreshMcpInbox(); },
        QStringLiteral("scan"), QStringLiteral("flat"), {}, tab));
    mcpBtns->addStretch(1);
    tl->addLayout(mcpBtns);

    // Quick access to the 6 classic specialized windows
    QFrame* classicCard = makeCard(tab);
    auto* cl = new QVBoxLayout(classicCard);
    cl->setContentsMargins(12, 10, 12, 10);
    cl->setSpacing(8);
    cl->addWidget(makeLabel(QStringLiteral("Специализированные окна (если нужен отдельный инструмент)"),
                            QStringLiteral("section"), false, classicCard));

    const QList<QPair<QString, QString>> classicSpecs = {
        {QStringLiteral("online"), QStringLiteral("Поиск в каталогах (OnlineDialog)")},
        {QStringLiteral("order_verify"), QStringLiteral("Сверка порядка на сайтах (OrderVerifyDialog)")},
        {QStringLiteral("ai_builder"), QStringLiteral("ИИ-помощник сборки (AIDialog)")},
        {QStringLiteral("external_graph"), QStringLiteral("Связи через ИИ / MCP (ExternalAIDialog)")},
        {QStringLiteral("ai_identify"), QStringLiteral("Определить автора (AIIdentifyDialog)")},
        {QStringLiteral("manual_toc"), QStringLiteral("Сверка оглавления (ManualTocDialog)")},
    };
    for (const auto& pair : classicSpecs) {
        const QString dlgId = pair.first;
        cl->addWidget(makeButton(
            pair.second,
            [this, dlgId]() {
                if (openClassicDialogHook_) {
                    openClassicDialogHook_(dlgId);
                }
            },
            QStringLiteral("open"), QStringLiteral("flat"), {}, classicCard));
    }
    tl->addWidget(classicCard);
    tl->addStretch(1);

    tabs_->addTab(tab, QStringLiteral("MCP и инструменты"));
    refreshMcpInbox();
}

void SmartAssistantDialog::prepareManualPrompt() {
    manualPromptText_.clear();
    manualShortMap_.clear();
    if (focusItems_.empty()) return;

    if (context_ == SmartAssistantContext::Graph) {
        const auto res = core::buildExternalAiPrompt(focusItems_, existingEdges_, initialAuthor_);
        manualPromptText_ = res.prompt;
        manualShortMap_ = res.shortMap;
    } else {
        const auto res = core::buildOrderAuditExternalPrompt(focusItems_, nullptr, initialAuthor_);
        manualPromptText_ = res.prompt;
        manualShortMap_ = res.shortMap;
    }
}

void SmartAssistantDialog::refreshMcpInbox() {
    if (!mcpInboxList_) return;
    mcpInboxList_->clear();
    mcpGraphProposals_.clear();
    mcpBuilderProposals_.clear();
    if (!store_) return;

    if (context_ == SmartAssistantContext::Graph) {
        mcpGraphProposals_ = store_->listProposals();
        for (const auto& p : mcpGraphProposals_) {
            mcpInboxList_->addItem(QStringLiteral("[%1] %2  (%3)")
                                       .arg(p.source, p.summary.isEmpty() ? QStringLiteral("Граф связей") : p.summary, p.created));
        }
    } else {
        const auto val = store_->get(QStringLiteral("builder_proposals"));
        if (val.has_value() && val->isArray()) {
            mcpBuilderProposals_ = val->asArray();
            for (const auto& entryVal : mcpBuilderProposals_) {
                if (!entryVal.isObject()) continue;
                const auto& o = entryVal.asObject();
                mcpInboxList_->addItem(
                    QStringLiteral("[%1] %2")
                        .arg(o.value(QStringLiteral("source")).toString(),
                             o.value(QStringLiteral("summary")).toString()));
            }
        }
    }
}

bool SmartAssistantDialog::previewMcpProposal(int index) {
    if (index < 0) return false;
    trace_.clear();
    previewMeta_.clear();
    previewOrder_.clear();
    previewGraph_.reset();
    previewProposalId_.clear();
    sourcesUsed_.clear();
    aiEscalated_ = false;
    escalationReason_.clear();

    if (context_ == SmartAssistantContext::Graph) {
        if (static_cast<std::size_t>(index) >= mcpGraphProposals_.size()) return false;
        const auto& rec = mcpGraphProposals_[static_cast<std::size_t>(index)];
        const core::JsonObject payload = rec.payload.isObject() ? rec.payload.asObject() : core::JsonObject{};
        previewGraph_ = core::ExternalProposal::fromPayload(rec.source, payload);
        previewProposalId_ = rec.id;
        addUniqueSource(sourcesUsed_, QStringLiteral("MCP: %1").arg(rec.source));
        trace_.push_back(CascadeTraceEntry{
            QStringLiteral("mcp"), rec.source, QStringLiteral("ok"),
            QStringLiteral("Загружено предложение графа (%1 связей)").arg(previewGraph_->edges.size())});
        previewSummaryText_ = QStringLiteral("Предпросмотр MCP-предложения от %1 (%2 связей).")
                                  .arg(rec.source)
                                  .arg(previewGraph_->edges.size());
    } else {
        if (static_cast<std::size_t>(index) >= mcpBuilderProposals_.size()) return false;
        const auto& o = mcpBuilderProposals_[static_cast<std::size_t>(index)].asObject();
        QHash<QString, core::Item> byUid;
        for (const auto& it : allItems_) byUid.insert(it.uid, it);
        for (const auto& it : focusItems_) byUid.insert(it.uid, it);

        if (const auto* gv = o.find(QStringLiteral("groups")); gv && gv->isArray() && !gv->asArray().empty()) {
            const auto& firstGrp = gv->asArray().front().asObject();
            previewTitle_ = firstGrp.value(QStringLiteral("title")).toString().trimmed();
            previewAuthor_ = firstGrp.value(QStringLiteral("author")).toString().trimmed();
            for (const QString& uid : core::toStringList(firstGrp.value(QStringLiteral("uids")))) {
                const auto found = byUid.constFind(uid);
                if (found != byUid.constEnd()) {
                    previewOrder_.push_back(found.value());
                }
            }
        }
        if (previewOrder_.empty()) return false;
        previewProposalId_ = o.value(QStringLiteral("id")).toString();
        const QString src = o.value(QStringLiteral("source")).toString();
        addUniqueSource(sourcesUsed_, QStringLiteral("MCP: %1").arg(src));
        trace_.push_back(CascadeTraceEntry{
            QStringLiteral("mcp"), src, QStringLiteral("ok"),
            QStringLiteral("Загружен порядок (%1 гл.)").arg(previewOrder_.size())});
        previewSummaryText_ = QStringLiteral("Предпросмотр порядка от MCP (%1): %2 гл.")
                                  .arg(src)
                                  .arg(previewOrder_.size());
    }

    renderPreview();
    tabs_->setCurrentIndex(0);
    return true;
}

bool SmartAssistantDialog::parseManualInput() {
    const QString raw = manualInputEdit_ ? manualInputEdit_->toPlainText().trimmed() : QString();
    if (raw.isEmpty()) {
        if (manualStatus_) manualStatus_->setText(QStringLiteral("Поле пустое — вставьте JSON или список глав."));
        return false;
    }

    errorBanner_->hide();
    lastError_.clear();
    trace_.clear();
    previewMeta_.clear();
    previewOrder_.clear();
    previewGraph_.reset();
    previewProposalId_.clear();
    sourcesUsed_.clear();
    aiEscalated_ = false;
    escalationReason_.clear();

    if (context_ == SmartAssistantContext::Graph) {
        try {
            previewGraph_ = core::parseExternalAiReply(
                raw, focusItems_.empty() ? allItems_ : focusItems_, manualShortMap_,
                QStringLiteral("Ручной обмен"));
            addUniqueSource(sourcesUsed_, QStringLiteral("Ручной обмен (JSON)"));
            trace_.push_back(CascadeTraceEntry{
                QStringLiteral("manual"), QStringLiteral("Ручной обмен (JSON)"), QStringLiteral("ok"),
                QStringLiteral("Разобрано связей: %1, пропусков: %2")
                    .arg(previewGraph_->edges.size())
                    .arg(previewGraph_->missing.size())});
            previewSummaryText_ = QStringLiteral("Ручной обмен: %1 связей, %2 пропусков.")
                                      .arg(previewGraph_->edges.size())
                                      .arg(previewGraph_->missing.size());
            if (manualStatus_) manualStatus_->setText(previewSummaryText_);
            renderPreview();
            tabs_->setCurrentIndex(0);
            return true;
        } catch (const std::exception& exc) {
            lastError_ = QString::fromUtf8(exc.what());
            if (manualStatus_) manualStatus_->setText(lastError_);
            return false;
        }
    }

    // Builder / Ready / Library: try JSON first if it contains '{', otherwise parse flexible TOC list
    if (raw.contains(QLatin1Char('{'))) {
        try {
            const auto res = core::parseOrderAuditReply(
                raw, focusItems_.empty() ? allItems_ : focusItems_, manualShortMap_);
            if (!res.groups.empty() && !res.groups.front().items.empty()) {
                previewOrder_ = res.groups.front().items;
                previewTitle_ = res.groups.front().title;
                previewAuthor_ = initialAuthor_;
                addUniqueSource(sourcesUsed_, QStringLiteral("Ручной обмен (JSON)"));
                trace_.push_back(CascadeTraceEntry{
                    QStringLiteral("manual"), QStringLiteral("Ручной обмен (JSON)"), QStringLiteral("ok"),
                    QStringLiteral("Разобран порядок: %1 гл.").arg(previewOrder_.size())});
                previewSummaryText_ = !res.summary.isEmpty()
                                          ? res.summary
                                          : QStringLiteral("Ручной обмен JSON: %1 гл.").arg(previewOrder_.size());
                if (manualStatus_) manualStatus_->setText(previewSummaryText_);
                renderPreview();
                tabs_->setCurrentIndex(0);
                return true;
            }
        } catch (const std::exception&) {
            // Fall through to flexible TOC parser
        }
    }

    const QStringList titles = core::parseFlexibleToc(raw);
    if (titles.isEmpty()) {
        lastError_ = QStringLiteral("Не удалось распознать ни JSON, ни список глав.");
        if (manualStatus_) manualStatus_->setText(lastError_);
        return false;
    }

    const auto& pool = !focusItems_.empty() ? focusItems_ : allItems_;
    const auto matchedRows = core::matchTocToItems(titles, pool, initialAuthor_);
    QSet<QString> seen;
    for (const auto& cands : matchedRows) {
        for (const auto& it : cands) {
            if (!seen.contains(it.uid)) {
                seen.insert(it.uid);
                previewOrder_.push_back(it);
                break;
            }
        }
    }
    if (previewOrder_.empty()) {
        lastError_ = QStringLiteral("По вставленному оглавлению не найдено совпадений среди папок.");
        if (manualStatus_) manualStatus_->setText(lastError_);
        return false;
    }

    previewTitle_ = !initialTitle_.isEmpty() ? initialTitle_ : titles.first();
    previewAuthor_ = initialAuthor_;
    addUniqueSource(sourcesUsed_, QStringLiteral("Ручной обмен (оглавление)"));
    trace_.push_back(CascadeTraceEntry{
        QStringLiteral("manual"), QStringLiteral("Ручной обмен (оглавление)"), QStringLiteral("ok"),
        QStringLiteral("Сопоставлено глав: %1 из %2").arg(previewOrder_.size()).arg(titles.size())});
    previewSummaryText_ = QStringLiteral("Ручное оглавление: найдено %1 из %2 глав.")
                              .arg(previewOrder_.size())
                              .arg(titles.size());
    if (manualStatus_) manualStatus_->setText(previewSummaryText_);
    renderPreview();
    tabs_->setCurrentIndex(0);
    return true;
}

void SmartAssistantDialog::runSmartCascade() {
    if (worker_ != nullptr || focusItems_.empty()) return;
    reloadSharedSettings();
    errorBanner_->hide();
    lastError_.clear();
    cancelFlag_.store(false);

    busyLabel_->setText(QStringLiteral("Запуск умного каскада…"));
    busyRow_->show();
    runBtn_->setEnabled(false);
    applyBtn_->setEnabled(false);

    worker_ = new SmartCascadeWorker(
        [this]() {
            auto onProg = [this](const QString& msg) {
                QMetaObject::invokeMethod(
                    this, [this, msg]() { busyLabel_->setText(msg); }, Qt::QueuedConnection);
            };
            CascadeWorkerOutput out = executeCascadeInWorker(cancelFlag_, onProg);
            QMetaObject::invokeMethod(
                this, [this, out = std::move(out)]() mutable { finishCascade(std::move(out)); },
                Qt::QueuedConnection);
        },
        this);
    worker_->start();
}

void SmartAssistantDialog::cancelCascade() {
    cancelFlag_.store(true);
    if (worker_ != nullptr && busyLabel_ != nullptr) {
        busyLabel_->setText(QStringLiteral("Отмена…"));
    }
}

void SmartAssistantDialog::waitForCascade(int timeoutMs) {
    if (worker_ != nullptr) {
        worker_->wait(timeoutMs);
        QApplication::processEvents();
    }
}

SmartAssistantDialog::CascadeWorkerOutput SmartAssistantDialog::executeCascadeInWorker(
    const std::atomic_bool& cancelled,
    const std::function<void(const QString&)>& onProgress) const {
    CascadeWorkerOutput out;
    out.seriesTitle = initialTitle_;
    out.seriesAuthor = initialAuthor_;

    auto checkCancel = [&cancelled]() {
        if (cancelled.load()) {
            throw mma::diag::CancelledError("Операция отменена пользователем.");
        }
    };

    std::unique_ptr<core::Store> threadStore;
    if (!dbPath_.isEmpty()) {
        threadStore = std::make_unique<core::Store>(dbPath_);
    }

    // Install optional per-dialog HTTP transport override on this worker thread if provided
    std::unique_ptr<core::ScopedHttpTransport> transportScope;
    if (transport_) {
        transportScope = std::make_unique<core::ScopedHttpTransport>(transport_);
    }

    try {
        checkCancel();
        QString aiLabel;
        const auto allowedAi = resolveAllowedAiEndpoint(&aiLabel);
        const QMap<QString, QString> displayMap = core::buildAuthorDisplayMap(allItems_);

        // --------------------------------------------------------------------
        // Context 1: LIBRARY (authors, tags, metadata)
        // --------------------------------------------------------------------
        if (context_ == SmartAssistantContext::Library) {
            std::vector<core::Item> unresolved;
            QStringList escalationReasons;

            if (offlineOnly_) {
                out.trace.push_back(CascadeTraceEntry{
                    QStringLiteral("catalog"), QStringLiteral("Онлайн-каталоги"), QStringLiteral("skipped"),
                    QStringLiteral("Пропущено: активен режим «Только офлайн на этом ПК».")});
                unresolved = focusItems_;
                escalationReasons.push_back(QStringLiteral("Офлайн-режим (каталоги отключены)"));
            } else {
                if (onProgress) onProgress(QStringLiteral("Шаг 1: поиск в разрешённых каталогах…"));
                for (const core::Item& it : focusItems_) {
                    checkCancel();
                    core::IdentifiedCandidate hitRes;
                    QString catalogErr;
                    try {
                        hitRes = core::autoIdentifyItemDetailed(
                            it, config_.exhentaiCookies, /*preferTags=*/false, checkCancel, transport_, verifier_);
                    } catch (const mma::diag::CancelledError&) {
                        throw;
                    } catch (const core::OnlineError& exc) {
                        catalogErr = QString::fromUtf8(exc.what());
                    }
                    if (hitRes.hit.has_value() && hitRes.verification.accepted &&
                        !hitRes.verification.uncertain && !hitRes.hit->author.trimmed().isEmpty()) {
                        const core::OnlineHit& h = *hitRes.hit;
                        const QString srcName = QStringLiteral("Каталог: %1").arg(h.source);
                        addUniqueSource(out.sourcesUsed, srcName);
                        out.trace.push_back(CascadeTraceEntry{
                            QStringLiteral("catalog"), srcName, QStringLiteral("ok"),
                            QStringLiteral("%1 → %2").arg(core::winFileName(it.path), h.author)});

                        SmartMetaSuggestion s;
                        s.update.item = it;
                        s.update.author = core::matchExistingAuthor(h.author, displayMap);
                        s.update.title = h.title;
                        s.update.titleJp = h.titleJp;
                        s.update.releaseDate = h.date;
                        s.update.sourceUrl = h.url;
                        s.tags = h.tags;
                        s.series = h.series;
                        s.rjCode = h.rjCode;
                        s.sourceLabel = srcName;
                        s.fromAi = false;
                        s.uncertain = false;
                        out.metaSuggestions.push_back(std::move(s));
                    } else if (hitRes.hit.has_value() && hitRes.verification.uncertain) {
                        out.trace.push_back(CascadeTraceEntry{
                            QStringLiteral("catalog"), hitRes.hit->source, QStringLiteral("conflict"),
                            QStringLiteral("Спорное совпадение для %1: %2")
                                .arg(core::winFileName(it.path), hitRes.verification.reason)});
                        unresolved.push_back(it);
                        addUniqueSource(escalationReasons, QStringLiteral("Спорное совпадение каталога"));
                    } else {
                        out.trace.push_back(CascadeTraceEntry{
                            QStringLiteral("catalog"), QStringLiteral("Каталоги"), QStringLiteral("gap"),
                            catalogErr.isEmpty()
                                ? QStringLiteral("Нет точного совпадения для %1").arg(core::winFileName(it.path))
                                : QStringLiteral("Пробел/сбой каталога для %1: %2")
                                      .arg(core::winFileName(it.path), catalogErr)});
                        unresolved.push_back(it);
                        addUniqueSource(escalationReasons, QStringLiteral("Пробел в каталогах"));
                    }
                }
            }

            if (!unresolved.empty()) {
                out.escalationReason = escalationReasons.join(QStringLiteral("; "));
                if (allowedAi.has_value()) {
                    if (onProgress) onProgress(QStringLiteral("Шаг 2: подключаем %1…").arg(aiLabel));
                    checkCancel();
                    const auto aiRes = core::identifyAuthorsWithAi(
                        unresolved, displayMap, *allowedAi, threadStore.get(),
                        [&onProgress](int, int, const QString& m) {
                            if (onProgress) onProgress(m);
                        },
                        checkCancel);
                    out.aiEscalated = true;
                    const QString srcName = QStringLiteral("ИИ: %1").arg(aiLabel);
                    addUniqueSource(out.sourcesUsed, srcName);
                    out.trace.push_back(CascadeTraceEntry{
                        QStringLiteral("ai"), srcName, QStringLiteral("ok"),
                        QStringLiteral("Обработано спорных/недостающих работ: %1 (%2)")
                            .arg(aiRes.size())
                            .arg(out.escalationReason)});

                    for (const core::AIIdentifiedWork& w : aiRes) {
                        if (w.author.trimmed().isEmpty() && w.titleJp.trimmed().isEmpty()) continue;
                        SmartMetaSuggestion s;
                        s.update.item = w.item;
                        s.update.author = w.author;
                        s.update.title = w.title;
                        s.update.titleJp = w.titleJp;
                        s.update.releaseDate = w.releaseDate;
                        s.update.sourceUrl = w.sourceUrl;
                        s.sourceLabel = srcName;
                        s.fromAi = true;
                        s.uncertain = (w.confidence == QLatin1String("low"));
                        out.metaSuggestions.push_back(std::move(s));
                    }
                } else {
                    out.trace.push_back(CascadeTraceEntry{
                        QStringLiteral("ai"), QStringLiteral("ИИ"), QStringLiteral("skipped"),
                        QStringLiteral("Пробел/спор, но разрешённый ИИ не настроен — используйте ручной обмен.")});
                }
            }

            out.summary = out.metaSuggestions.empty()
                              ? QStringLiteral("Совпадений не найдено. Воспользуйтесь вкладкой «Ручной обмен».")
                              : QStringLiteral("Найдено предложений: %1 (источники: %2)%3")
                                    .arg(out.metaSuggestions.size())
                                    .arg(out.sourcesUsed.join(QStringLiteral(", ")),
                                         out.aiEscalated ? QStringLiteral(" · ИИ привлечён при пробеле/споре")
                                                         : QStringLiteral(" · ИИ не потребовался"));
            return out;
        }

        // --------------------------------------------------------------------
        // Context 2: BUILDER / READY (order verification & conflict resolution)
        // --------------------------------------------------------------------
        if (context_ == SmartAssistantContext::Builder || context_ == SmartAssistantContext::Ready) {
            core::OrderReport report;
            bool needAi = false;

            if (offlineOnly_) {
                out.trace.push_back(CascadeTraceEntry{
                    QStringLiteral("catalog"), QStringLiteral("Онлайн-каталоги"), QStringLiteral("skipped"),
                    QStringLiteral("Пропущено: активен режим «Только офлайн на этом ПК».")});
                report = core::analyzeOrderEvidence(focusItems_, {});
                addUniqueSource(out.sourcesUsed, QStringLiteral("Локальные данные и даты событий"));
                out.trace.push_back(CascadeTraceEntry{
                    QStringLiteral("local_evidence"), QStringLiteral("Локальный анализ"), QStringLiteral("ok"),
                    QStringLiteral("Упорядочено по датам/названиям: %1 гл.").arg(focusItems_.size())});
                needAi = allowedAi.has_value();
                out.escalationReason = QStringLiteral("Офлайн-проверка локальной моделью");
            } else {
                if (onProgress) onProgress(QStringLiteral("Шаг 1: сверка порядка по разрешённым каталогам…"));
                core::OrderVerifyOptions opts;
                opts.exhentaiCookies = config_.exhentaiCookies;
                opts.delayMs = orderDelayMs_;
                opts.transport = transport_;
                opts.verifier = verifier_;
                opts.check = checkCancel;
                opts.progress = [&onProgress](int, int, const QString& m) {
                    if (onProgress) onProgress(m);
                };
                try {
                    report = core::verifyQueueOrder(focusItems_, threadStore.get(), opts);
                } catch (const mma::diag::CancelledError&) {
                    throw;
                } catch (const core::OnlineError& exc) {
                    report = core::analyzeOrderEvidence(focusItems_, {});
                    out.trace.push_back(CascadeTraceEntry{
                        QStringLiteral("catalog"), QStringLiteral("Многосайтовая сверка"), QStringLiteral("gap"),
                        QStringLiteral("Каталоги недоступны: %1").arg(QString::fromUtf8(exc.what()))});
                }

                // Inspect catalog coverage & conflicts (excluding purely local event-date fallback)
                QSet<QString> catalogCoveredUids;
                int externalSourceCount = 0;
                for (const core::SourceOrder& src : report.sourceOrders) {
                    addUniqueSource(out.sourcesUsed, QStringLiteral("Каталог: %1").arg(src.label));
                    if (src.sourceId != QLatin1String("event_date")) {
                        ++externalSourceCount;
                        for (const QString& uid : src.orderedUids) {
                            catalogCoveredUids.insert(uid);
                        }
                    }
                }
                const bool hasConflict = !report.conflictUids().isEmpty();
                const bool hasGap = (externalSourceCount == 0) ||
                                    (catalogCoveredUids.size() < static_cast<qsizetype>(focusItems_.size()));

                if (hasConflict) {
                    needAi = true;
                    out.escalationReason = QStringLiteral("Расхождение порядка между каталогами");
                    out.trace.push_back(CascadeTraceEntry{
                        QStringLiteral("catalog"), QStringLiteral("Многосайтовая сверка"), QStringLiteral("conflict"),
                        QStringLiteral("Найдены расхождения между сайтами (%1 предупреждений)")
                            .arg(report.warnings.size())});
                } else if (hasGap) {
                    needAi = true;
                    out.escalationReason = QStringLiteral("Неполное покрытие глав в каталогах");
                    out.trace.push_back(CascadeTraceEntry{
                        QStringLiteral("catalog"), QStringLiteral("Многосайтовая сверка"), QStringLiteral("gap"),
                        QStringLiteral("В каталогах найдено %1 из %2 глав")
                            .arg(catalogCoveredUids.size())
                            .arg(focusItems_.size())});
                } else {
                    out.trace.push_back(CascadeTraceEntry{
                        QStringLiteral("catalog"), QStringLiteral("Многосайтовая сверка"), QStringLiteral("ok"),
                        QStringLiteral("Все %1 глав подтверждены каталогами без расхождений — ИИ не требуется.")
                            .arg(focusItems_.size())});
                }
            }

            out.orderedItems = report.orderedItems();

            if (needAi && allowedAi.has_value()) {
                if (onProgress) onProgress(QStringLiteral("Шаг 2: эскалация к %1…").arg(aiLabel));
                checkCancel();
                const core::AIOrderResolution aiRes = core::resolveOrderWithAi(
                    focusItems_, &report, *allowedAi, threadStore.get(),
                    [&onProgress](int, int, const QString& m) {
                        if (onProgress) onProgress(m);
                    },
                    checkCancel);
                out.aiEscalated = true;
                const QString srcName = QStringLiteral("ИИ: %1").arg(aiLabel);
                addUniqueSource(out.sourcesUsed, srcName);
                if (!aiRes.groups.empty() && !aiRes.groups.front().items.empty()) {
                    out.orderedItems = aiRes.groups.front().items;
                    if (!aiRes.groups.front().title.isEmpty()) {
                        out.seriesTitle = aiRes.groups.front().title;
                    }
                }
                out.trace.push_back(CascadeTraceEntry{
                    QStringLiteral("ai"), srcName, QStringLiteral("ok"),
                    !aiRes.summary.isEmpty() ? aiRes.summary : out.escalationReason});
            } else if (needAi) {
                out.trace.push_back(CascadeTraceEntry{
                    QStringLiteral("ai"), QStringLiteral("ИИ"), QStringLiteral("skipped"),
                    QStringLiteral("Причина: %1. Разрешённый ИИ не настроен — показан порядок из доступных источников.")
                        .arg(out.escalationReason)});
            }

            out.summary = QStringLiteral("Порядок готов (%1 гл. · источники: %2)%3")
                              .arg(out.orderedItems.size())
                              .arg(out.sourcesUsed.join(QStringLiteral(", ")),
                                   out.aiEscalated ? QStringLiteral(" · уточнено через ИИ")
                                                   : QStringLiteral(" · ИИ не потребовался"));
            return out;
        }

        // --------------------------------------------------------------------
        // Context 3: GRAPH (relation building & missing chapter proposals)
        // --------------------------------------------------------------------
        {
            if (offlineOnly_) {
                out.trace.push_back(CascadeTraceEntry{
                    QStringLiteral("catalog"), QStringLiteral("Онлайн-каталоги"), QStringLiteral("skipped"),
                    QStringLiteral("Пропущено: активен режим «Только офлайн на этом ПК».")});
            } else {
                if (onProgress) onProgress(QStringLiteral("Шаг 1: проверка порядка в разрешённых каталогах…"));
                core::OrderVerifyOptions opts;
                opts.exhentaiCookies = config_.exhentaiCookies;
                opts.delayMs = orderDelayMs_;
                opts.transport = transport_;
                opts.verifier = verifier_;
                opts.check = checkCancel;
                core::OrderReport rep;
                try {
                    rep = core::verifyQueueOrder(focusItems_, threadStore.get(), opts);
                } catch (const mma::diag::CancelledError&) {
                    throw;
                } catch (const core::OnlineError&) {
                    rep = core::analyzeOrderEvidence(focusItems_, {});
                }

                int extSources = 0;
                QSet<QString> covered;
                for (const auto& s : rep.sourceOrders) {
                    addUniqueSource(out.sourcesUsed, QStringLiteral("Каталог: %1").arg(s.label));
                    if (s.sourceId != QLatin1String("event_date")) {
                        ++extSources;
                        for (const QString& uid : s.orderedUids) covered.insert(uid);
                    }
                }
                const bool repHasConflict = !rep.conflictUids().isEmpty();
                if (extSources > 0 && !repHasConflict &&
                    covered.size() >= static_cast<qsizetype>(focusItems_.size())) {
                    // Build clean sequel chain proposal directly from verified catalog order (0 AI calls!)
                    const auto ordered = rep.orderedItems();
                    core::ExternalProposal prop;
                    prop.source = out.sourcesUsed.join(QStringLiteral(" + "));
                    prop.seriesTitle = initialTitle_;
                    prop.summary = QStringLiteral("Цепочка связей построена по данным каталогов без расхождений.");
                    for (std::size_t i = 0; i + 1 < ordered.size(); ++i) {
                        prop.edges.push_back(core::GraphEdge{
                            ordered[i].uid, ordered[i + 1].uid, QStringLiteral("sequel"),
                            prop.source, QStringLiteral("proposal")});
                    }
                    out.graphProposal = std::move(prop);
                    out.trace.push_back(CascadeTraceEntry{
                        QStringLiteral("catalog"), QStringLiteral("Каталоги"), QStringLiteral("ok"),
                        QStringLiteral("Все %1 глав связаны по каталогам — ИИ не потребовался.")
                            .arg(ordered.size())});
                    out.summary = QStringLiteral("Построено %1 связей из каталогов (ИИ не потребовался).")
                                      .arg(out.graphProposal->edges.size());
                    return out;
                }
                out.escalationReason = repHasConflict
                                           ? QStringLiteral("Расхождение между каталогами")
                                           : QStringLiteral("Недостаточно данных о связях в каталогах");
                out.trace.push_back(CascadeTraceEntry{
                    QStringLiteral("catalog"), QStringLiteral("Каталоги"),
                    repHasConflict ? QStringLiteral("conflict") : QStringLiteral("gap"),
                    out.escalationReason});
            }

            if (allowedAi.has_value()) {
                if (onProgress) onProgress(QStringLiteral("Шаг 2: построение связей через %1…").arg(aiLabel));
                checkCancel();
                core::ExternalProposal prop = core::proposeRelationsWithAi(
                    focusItems_, existingEdges_, *allowedAi, initialAuthor_, threadStore.get(),
                    [&onProgress](int, int, const QString& m) {
                        if (onProgress) onProgress(m);
                    },
                    checkCancel, aiLabel);
                out.aiEscalated = true;
                const QString srcName = QStringLiteral("ИИ: %1").arg(aiLabel);
                addUniqueSource(out.sourcesUsed, srcName);
                out.graphProposal = std::move(prop);
                out.trace.push_back(CascadeTraceEntry{
                    QStringLiteral("ai"), srcName, QStringLiteral("ok"),
                    QStringLiteral("Предложено связей: %1, пропусков: %2")
                        .arg(out.graphProposal->edges.size())
                        .arg(out.graphProposal->missing.size())});
                out.summary = QStringLiteral("Предпросмотр связей от %1: %2 связей, %3 пропусков.")
                                  .arg(srcName)
                                  .arg(out.graphProposal->edges.size())
                                  .arg(out.graphProposal->missing.size());
            } else {
                out.trace.push_back(CascadeTraceEntry{
                    QStringLiteral("ai"), QStringLiteral("ИИ"), QStringLiteral("skipped"),
                    QStringLiteral("Разрешённый ИИ не настроен — используйте «Ручной обмен» или «MCP».")});
                out.summary = QStringLiteral("Недостаточно данных каталогов; воспользуйтесь вкладкой «Ручной обмен».");
            }
            return out;
        }
    } catch (const mma::diag::CancelledError&) {
        out.error = QStringLiteral("Операция отменена пользователем.");
    } catch (const std::exception& exc) {
        out.error = QString::fromUtf8(exc.what());
    }
    return out;
}

void SmartAssistantDialog::finishCascade(CascadeWorkerOutput out) {
    if (worker_ != nullptr) {
        worker_->wait(1500);
        worker_->deleteLater();
        worker_ = nullptr;
    }
    busyRow_->hide();
    runBtn_->setEnabled(!focusItems_.empty());

    trace_ = std::move(out.trace);
    sourcesUsed_ = std::move(out.sourcesUsed);
    aiEscalated_ = out.aiEscalated;
    escalationReason_ = out.escalationReason;

    if (!out.error.isEmpty()) {
        lastError_ = out.error;
        errorBanner_->setText(lastError_);
        errorBanner_->show();
        renderPreview();
        return;
    }

    previewMeta_ = std::move(out.metaSuggestions);
    previewOrder_ = std::move(out.orderedItems);
    previewTitle_ = out.seriesTitle;
    previewAuthor_ = out.seriesAuthor;
    previewGraph_ = std::move(out.graphProposal);
    previewProposalId_.clear();
    previewSummaryText_ = out.summary;
    renderPreview();
}

void SmartAssistantDialog::renderPreview() {
    sourcesList_->clear();
    for (const auto& t : trace_) {
        QString badge = QStringLiteral("•");
        if (t.status == QLatin1String("ok")) badge = QStringLiteral("[OK]");
        else if (t.status == QLatin1String("conflict")) badge = QStringLiteral("[СПОР]");
        else if (t.status == QLatin1String("gap")) badge = QStringLiteral("[ПРОБЕЛ]");
        else if (t.status == QLatin1String("skipped")) badge = QStringLiteral("[ПРОПУСК]");
        sourcesList_->addItem(QStringLiteral("%1 %2 — %3").arg(badge, t.source, t.detail));
    }

    previewList_->clear();
    bool hasApplicable = false;

    if (!previewMeta_.empty()) {
        hasApplicable = true;
        for (const auto& m : previewMeta_) {
            const QString tagPart = m.tags.isEmpty()
                                        ? QString()
                                        : QStringLiteral(" · теги: %1").arg(m.tags.mid(0, 4).join(QStringLiteral(", ")));
            previewList_->addItem(QStringLiteral("%1 → %2%3  [%4]")
                                      .arg(core::winFileName(m.update.item.path),
                                           m.update.author.isEmpty() ? QStringLiteral("(метаданные)") : m.update.author,
                                           tagPart, m.sourceLabel));
        }
    } else if (!previewOrder_.empty()) {
        hasApplicable = true;
        const QString srcTag = sourcesUsed_.join(QStringLiteral(", "));
        for (std::size_t i = 0; i < previewOrder_.size(); ++i) {
            previewList_->addItem(QStringLiteral("%1. %2  [%3]")
                                      .arg(i + 1)
                                      .arg(core::winFileName(previewOrder_[i].path), srcTag));
        }
    } else if (previewGraph_.has_value()) {
        hasApplicable = !previewGraph_->edges.empty() || !previewGraph_->missing.empty() ||
                        !previewGraph_->authorUpdates.isEmpty() || !previewGraph_->titleUpdates.isEmpty();
        for (const auto& e : previewGraph_->edges) {
            previewList_->addItem(QStringLiteral("Связь (%1): %2 → %3  [%4]")
                                      .arg(core::edgeKindLabel(e.kind), e.src, e.dst, previewGraph_->source));
        }
        for (const auto& m : previewGraph_->missing) {
            previewList_->addItem(QStringLiteral("Недостающая глава: %1").arg(m.title));
        }
        for (auto it = previewGraph_->authorUpdates.constBegin(); it != previewGraph_->authorUpdates.constEnd(); ++it) {
            previewList_->addItem(QStringLiteral("Автор: %1 → %2").arg(it.key(), it.value()));
        }
    }

    if (!previewSummaryText_.isEmpty()) {
        previewSummary_->setText(previewSummaryText_);
    }
    applyBtn_->setEnabled(hasApplicable);
}

bool SmartAssistantDialog::applyPreview() {
    outcome_ = SmartAssistantOutcome{};
    outcome_.context = context_;
    outcome_.sourcesUsed = sourcesUsed_;
    outcome_.aiEscalated = aiEscalated_;
    outcome_.escalationReason = escalationReason_;

    if (!previewMeta_.empty()) {
        outcome_.applied = true;
        outcome_.kind = SmartAssistantOutcome::Kind::ApplyMeta;
        outcome_.metaSuggestions = previewMeta_;
        accept();
        return true;
    }
    if (!previewOrder_.empty()) {
        outcome_.applied = true;
        outcome_.kind = SmartAssistantOutcome::Kind::ApplyOrder;
        outcome_.orderedItems = previewOrder_;
        outcome_.seriesTitle = previewTitle_;
        outcome_.seriesAuthor = previewAuthor_;
        outcome_.proposalId = previewProposalId_;
        accept();
        return true;
    }
    if (previewGraph_.has_value()) {
        outcome_.applied = true;
        outcome_.kind = SmartAssistantOutcome::Kind::PreviewGraphProposal;
        outcome_.graphProposal = previewGraph_;
        outcome_.proposalId = previewProposalId_;
        accept();
        return true;
    }
    return false;
}

void SmartAssistantDialog::closeEvent(QCloseEvent* event) {
    cancelCascade();
    waitForCascade(1500);
    QDialog::closeEvent(event);
}

}  // namespace mma::ui
