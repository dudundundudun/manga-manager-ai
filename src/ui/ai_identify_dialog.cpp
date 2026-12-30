#include "ui/ai_identify_dialog.hpp"

#include "core/diagnostics.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QApplication>
#include <QDesktopServices>
#include <QHBoxLayout>
#include <QMetaObject>
#include <QUrl>

#include <algorithm>

namespace mma::ui {

namespace {

class IdentifyWorkerThread final : public QThread {
public:
    IdentifyWorkerThread(std::vector<core::Item> items,
                         QMap<QString, QString> authorMap,
                         core::AIEndpoint endpoint,
                         std::atomic_bool* cancelFlag,
                         std::function<void(int, int, const QString&)> onProgress,
                         std::function<void(const std::vector<core::AIIdentifiedWork>&, const QString&)> onDone,
                         QObject* parent = nullptr)
        : QThread(parent),
          items_(std::move(items)),
          authorMap_(std::move(authorMap)),
          endpoint_(std::move(endpoint)),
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
        try {
            const auto res = core::identifyAuthorsWithAi(
                items_, authorMap_, endpoint_, nullptr, onProgress_, check);
            if (onDone_) onDone_(res, {});
        } catch (const mma::diag::CancelledError&) {
            if (onDone_) onDone_({}, QStringLiteral("Операция отменена."));
        } catch (const std::exception& exc) {
            if (onDone_) onDone_({}, QString::fromUtf8(exc.what()));
        }
    }

private:
    std::vector<core::Item> items_;
    QMap<QString, QString> authorMap_;
    core::AIEndpoint endpoint_;
    std::atomic_bool* cancelFlag_ = nullptr;
    std::function<void(int, int, const QString&)> onProgress_;
    std::function<void(const std::vector<core::AIIdentifiedWork>&, const QString&)> onDone_;
};

}  // namespace

AIIdentifyDialog::AIIdentifyDialog(core::Store* store,
                                   const std::vector<core::Item>& items,
                                   const QMap<QString, QString>& existingAuthorMap,
                                   QWidget* parent)
    : QDialog(parent), store_(store), existingAuthorMap_(existingAuthorMap) {
    const std::size_t n = std::min<std::size_t>(items.size(), 20);
    items_.assign(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(n));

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

    setWindowTitle(QStringLiteral("Определить автора через ИИ"));
    resize(780, 620);
    setMinimumSize(620, 480);

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(20, 16, 20, 16);
    lay->setSpacing(10);

    const QString heading =
        items_.size() > 1
            ? QStringLiteral("Определить автора через ИИ (%1 папок)").arg(items_.size())
            : QStringLiteral("Определить автора через ИИ");
    lay->addWidget(makeLabel(heading, QStringLiteral("headline"), false, this));
    lay->addWidget(makeLabel(
        QStringLiteral("ИИ-агент проверит название манги, сверит со списком ваших существующих авторов "
                       "и покажет найденный источник перед применением."),
        QStringLiteral("muted"), true, this));

    offlineBanner_ = makeLabel(
        QStringLiteral("Режим «Только офлайн на этом ПК»: внешняя сеть, облачные API и веб-поиск CLI отключены. "
                       "Доступны только локальные офлайн-модели."),
        QStringLiteral("warning"), true, this);
    offlineBanner_->setVisible(offlineOnly_);
    lay->addWidget(offlineBanner_);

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
    lay->addWidget(migrationBanner_);

    auto* provRow = new QHBoxLayout();
    provRow->addWidget(makeLabel(QStringLiteral("ИИ-агент:"), QStringLiteral("tiny"), false, this));
    providerBox_ = new QComboBox(this);
    runBtn_ = makeButton(QStringLiteral("Искать через ИИ"), [this]() { startSearch(); },
                         QStringLiteral("sparkle"), QStringLiteral("primary"), {}, this);
    provRow->addWidget(providerBox_, 1);
    provRow->addWidget(runBtn_);
    lay->addLayout(provRow);

    providerNote_ = makeLabel({}, QStringLiteral("tiny"), true, this);
    lay->addWidget(providerNote_);

    autoApplyChk_ = new QCheckBox(
        QStringLiteral("Сразу вписать автора, если ИИ уверен (высокая точность)"), this);
    autoApplyChk_->setChecked(savedAi_.value(QStringLiteral("identify_auto_apply")).toBool(false));
    lay->addWidget(autoApplyChk_);

    errorBanner_ = makeLabel({}, QStringLiteral("warning"), true, this);
    errorBanner_->hide();
    lay->addWidget(errorBanner_);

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
    lay->addWidget(busyRow_);

    scroll_ = new QScrollArea(this);
    scroll_->setWidgetResizable(true);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    content_ = new QWidget(scroll_);
    contentLayout_ = new QVBoxLayout(content_);
    contentLayout_->setContentsMargins(6, 6, 6, 6);
    contentLayout_->setSpacing(8);
    scroll_->setWidget(content_);
    lay->addWidget(scroll_, 1);

    auto* footer = new QHBoxLayout();
    footer->addStretch(1);
    closeBtn_ = makeButton(QStringLiteral("Закрыть"), [this]() { reject(); }, {}, QStringLiteral("flat"), {}, this);
    applyBtn_ = makeButton(QStringLiteral("Применить выбранные"), [this]() { acceptResults(); },
                           QStringLiteral("check"), QStringLiteral("primary"), {}, this);
    applyBtn_->setEnabled(false);
    footer->addWidget(closeBtn_);
    footer->addWidget(applyBtn_);
    lay->addLayout(footer);

    populateProviders();
    renderInitialItems();
    connect(providerBox_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { updateProviderNote(); });
    updateProviderNote();
}

AIIdentifyDialog::~AIIdentifyDialog() {
    cancelWorker();
    waitForWorker(2000);
}

void AIIdentifyDialog::populateProviders() {
    providerBox_->clear();
    int defaultIdx = -1;

    // External web-capable CLI agents and Cloud API are ONLY offered when NOT in OfflineOnly mode!
    if (!offlineOnly_) {
        for (const QString& cid : {QStringLiteral("codex_cli"), QStringLiteral("agy_cli"),
                                   QStringLiteral("gemini_cli"), QStringLiteral("claude_cli")}) {
            const auto it = cliAgents_.constFind(cid);
            if (it == cliAgents_.constEnd()) continue;
            const QString status = it->available ? QStringLiteral("с веб-поиском · готов")
                                                 : QStringLiteral("не установлен");
            const int idx = providerBox_->count();
            providerBox_->addItem(QStringLiteral("%1 (%2)").arg(it->name, status),
                                  QStringList{QStringLiteral("cli_agent"), cid});
            if (it->available && defaultIdx < 0) {
                defaultIdx = idx;
            }
        }

        const core::CloudConfigResolution cfg = core::resolveCloudApiSettings(savedAi_);
        if (!cfg.apiKey.isEmpty()) {
            const auto* preset = core::findCloudApiPreset(cfg.presetId);
            const QString presetName = preset ? preset->name : QStringLiteral("Облачный API");
            const QString targetTag =
                !cfg.effectiveUrl.isEmpty() ? cfg.effectiveUrl : cfg.presetId;
            const int idx = providerBox_->count();
            providerBox_->addItem(QStringLiteral("%1 (облачный API)").arg(presetName),
                                  QStringList{QStringLiteral("cloud_api"), targetTag});
            if (defaultIdx < 0) {
                defaultIdx = idx;
            }
        }
    }

    // Local offline Unsloth Studio / GGUF / loopback server
    if (unslothInfo_.studioInstalled() || !unslothInfo_.studioApiKey.isEmpty()) {
        const int idx = providerBox_->count();
        providerBox_->addItem(QStringLiteral("Unsloth Studio (локальный, без интернета)"),
                              QStringList{QStringLiteral("unsloth_studio"), unslothInfo_.studioUrl});
        if (defaultIdx < 0) defaultIdx = idx;
    }
    if (unslothInfo_.ggufReady()) {
        const int idx = providerBox_->count();
        providerBox_->addItem(
            QStringLiteral("Unsloth GGUF: %1 (без интернета)").arg(unslothInfo_.defaultGgufLabel),
            QStringList{QStringLiteral("gguf"), unslothInfo_.defaultGgufPath});
        if (defaultIdx < 0) defaultIdx = idx;
    }

    const QString savedSrv = savedAi_.value(QStringLiteral("server_url")).toString().trimmed();
    if (!savedSrv.isEmpty()) {
        const int idx = providerBox_->count();
        providerBox_->addItem(QStringLiteral("Локальный сервер (%1)").arg(savedSrv),
                              QStringList{QStringLiteral("server"), savedSrv});
        if (defaultIdx < 0) defaultIdx = idx;
    }

    // Restore previously chosen provider if still valid under current access mode
    const auto savedChoiceVal = savedAi_.value(QStringLiteral("identify_provider"));
    if (savedChoiceVal.isArray() && savedChoiceVal.asArray().size() == 2) {
        const QStringList pair{savedChoiceVal.asArray()[0].toString(),
                               savedChoiceVal.asArray()[1].toString()};
        for (int i = 0; i < providerBox_->count(); ++i) {
            if (providerBox_->itemData(i).toStringList() == pair) {
                if (pair[0] == QStringLiteral("cli_agent") && !cliAgents_.value(pair[1]).available) {
                    break;
                }
                defaultIdx = i;
                break;
            }
        }
    }

    if (defaultIdx >= 0) {
        providerBox_->setCurrentIndex(defaultIdx);
    }
}

void AIIdentifyDialog::updateProviderNote() {
    const QStringList provData = providerBox_->currentData().toStringList();
    if (provData.size() != 2) {
        providerNote_->setText(
            offlineOnly_
                ? QStringLiteral("В режиме «Только офлайн» не найдено локальных моделей Unsloth / GGUF.")
                : QStringLiteral("Не найдено настроенных ИИ-агентов."));
        runBtn_->setEnabled(false);
        return;
    }

    const QString mode = provData[0];
    const QString target = provData[1];
    if (mode == QStringLiteral("cli_agent")) {
        const auto info = cliAgents_.value(target);
        if (info.available) {
            providerNote_->setText(QStringLiteral("✓ %1 умеет искать названия манги в интернете.").arg(info.name));
            runBtn_->setEnabled(!offlineOnly_);
        } else {
            providerNote_->setText(info.note.isEmpty() ? QStringLiteral("Агент не найден.") : info.note);
            runBtn_->setEnabled(false);
        }
    } else if (mode == QStringLiteral("cloud_api")) {
        const core::CloudConfigResolution cfg = core::resolveCloudApiSettings(savedAi_);
        if (cfg.requiresMigrationPrompt) {
            providerNote_->setText(cfg.migrationHint);
            runBtn_->setEnabled(false);
        } else {
            providerNote_->setText(
                QStringLiteral("Облачная модель (%1) определит автора по своим знаниям о манге.")
                    .arg(cfg.effectiveUrl));
            runBtn_->setEnabled(!offlineOnly_);
        }
    } else {
        providerNote_->setText(
            QStringLiteral("Локальная модель работает полностью офлайн (без выхода в интернет)."));
        runBtn_->setEnabled(true);
    }
}

core::AIEndpoint AIIdentifyDialog::buildEndpoint() const {
    const QStringList provData = providerBox_->currentData().toStringList();
    if (provData.size() != 2) {
        throw core::ModelError(QStringLiteral("Не выбран поставщик ИИ."));
    }
    const QString mode = provData[0];
    const QString target = provData[1];

    if (offlineOnly_ && (mode == QStringLiteral("cloud_api") || mode == QStringLiteral("cli_agent"))) {
        throw core::ModelError(QStringLiteral(
            "Включён режим «Только офлайн на этом ПК» — внешние запросы запрещены."));
    }

    if (mode == QStringLiteral("cli_agent")) {
        return core::AIEndpoint{QStringLiteral("cli_agent"), target, {}, {}, true};
    }
    if (mode == QStringLiteral("cloud_api")) {
        // Unified cloud_url resolver! NEVER reads legacy cloud_base_url silently or substitutes Gemini!
        return core::buildCloudEndpointFromSettings(savedAi_, false);
    }
    if (mode == QStringLiteral("unsloth_studio")) {
        return core::AIEndpoint{
            QStringLiteral("unsloth_studio"),
            unslothInfo_.studioUrl.isEmpty() ? QString::fromLatin1(core::kUnslothDefaultUrl)
                                             : unslothInfo_.studioUrl,
            unslothInfo_.studioModel,
            unslothInfo_.studioApiKey,
            false,
        };
    }
    if (mode == QStringLiteral("server")) {
        return core::AIEndpoint{QStringLiteral("server"), target, {}, {}, false};
    }
    return core::AIEndpoint{QStringLiteral("gguf"), target, {}, {}, false};
}

bool AIIdentifyDialog::migrateLegacyCloudConfig(bool adoptLegacyUrl) {
    if (!core::migrateLegacyCloudUrl(savedAi_, adoptLegacyUrl)) {
        return false;
    }
    if (store_) {
        store_->set(QStringLiteral("ai_assistant"), core::JsonValue(savedAi_));
    }
    legacyCloudNeedsMigration_ = false;
    migrationBanner_->hide();
    populateProviders();
    updateProviderNote();
    return true;
}

void AIIdentifyDialog::clearContent() {
    rows_.clear();
    while (QLayoutItem* child = contentLayout_->takeAt(0)) {
        if (QWidget* w = child->widget()) {
            w->deleteLater();
        }
        delete child;
    }
}

void AIIdentifyDialog::renderInitialItems() {
    clearContent();
    for (const auto& it : items_) {
        QFrame* card = makeCard(content_);
        auto* cl = new QVBoxLayout(card);
        cl->setContentsMargins(10, 8, 10, 8);
        cl->setSpacing(4);
        cl->addWidget(makeLabel(core::winFileName(it.path), QStringLiteral("section"), true, card));
        const QString sub = QStringLiteral("Текущий автор: %1   ·   %2 стр.")
                                .arg(it.author.isEmpty() ? QStringLiteral("Без автора") : it.author)
                                .arg(it.pages.size());
        cl->addWidget(makeLabel(sub, QStringLiteral("tiny"), false, card));
        contentLayout_->addWidget(card);
    }
    contentLayout_->addStretch(1);
}

void AIIdentifyDialog::startSearch() {
    if (worker_ != nullptr) return;
    errorBanner_->hide();
    lastError_.clear();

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

    if (store_) {
        const QStringList pair = providerBox_->currentData().toStringList();
        if (pair.size() == 2) {
            savedAi_.insert(QStringLiteral("identify_provider"), core::toJsonArray(pair));
        }
        savedAi_.insert(QStringLiteral("identify_auto_apply"), autoApplyChk_->isChecked());
        store_->set(QStringLiteral("ai_assistant"), core::JsonValue(savedAi_));
    }

    cancelFlag_.store(false);
    busyLabel_->setText(QStringLiteral("Запуск ИИ-поиска…"));
    busyRow_->show();
    runBtn_->setEnabled(false);
    providerBox_->setEnabled(false);
    applyBtn_->setEnabled(false);

    worker_ = new IdentifyWorkerThread(
        items_,
        existingAuthorMap_,
        ep,
        &cancelFlag_,
        [this](int, int, const QString& msg) {
            QMetaObject::invokeMethod(
                this, [this, msg]() { busyLabel_->setText(msg); }, Qt::QueuedConnection);
        },
        [this](const std::vector<core::AIIdentifiedWork>& res, const QString& err) {
            QMetaObject::invokeMethod(
                this, [this, res, err]() { finishWorker(res, err); }, Qt::QueuedConnection);
        },
        this);
    worker_->start();
}

void AIIdentifyDialog::cancelWorker() {
    cancelFlag_.store(true);
    if (worker_ != nullptr) {
        busyLabel_->setText(QStringLiteral("Отмена…"));
    }
}

void AIIdentifyDialog::waitForWorker(int timeoutMs) {
    if (worker_ != nullptr) {
        worker_->wait(timeoutMs);
        QApplication::processEvents();
    }
}

void AIIdentifyDialog::finishWorker(const std::vector<core::AIIdentifiedWork>& results,
                                    const QString& error) {
    if (worker_ != nullptr) {
        worker_->wait(1500);
        worker_->deleteLater();
        worker_ = nullptr;
    }
    busyRow_->hide();
    providerBox_->setEnabled(true);
    updateProviderNote();

    if (!error.isEmpty()) {
        lastError_ = error;
        errorBanner_->setText(error);
        errorBanner_->show();
        return;
    }
    presentResults(results);
    if (autoApplyChk_->isChecked() && !results_.empty()) {
        const bool allHigh = std::all_of(results_.begin(), results_.end(), [](const core::AIIdentifiedWork& r) {
            return !r.author.isEmpty() && r.confidence == QStringLiteral("high");
        });
        if (allHigh) {
            acceptResults();
        }
    }
}

void AIIdentifyDialog::presentResults(const std::vector<core::AIIdentifiedWork>& results) {
    results_ = results;
    renderResults();
}

void AIIdentifyDialog::renderResults() {
    clearContent();
    if (results_.empty()) {
        contentLayout_->addWidget(makeLabel(QStringLiteral("ИИ не вернул результатов."),
                                            QStringLiteral("muted"), false, content_));
        contentLayout_->addStretch(1);
        updateApplyButton();
        return;
    }

    for (const auto& res : results_) {
        QFrame* card = makeCard(content_);
        auto* cl = new QVBoxLayout(card);
        cl->setContentsMargins(12, 10, 12, 10);
        cl->setSpacing(6);

        auto* chk = new QCheckBox(core::winFileName(res.item.path), card);
        chk->setChecked(!res.author.isEmpty() && res.confidence != QStringLiteral("low"));
        cl->addWidget(chk);

        auto* editRow = new QHBoxLayout();
        auto* authorEdit = new QLineEdit(res.author, card);
        authorEdit->setPlaceholderText(QStringLiteral("Автор не найден (можно вписать вручную)"));
        editRow->addWidget(makeLabel(QStringLiteral("Автор:"), QStringLiteral("tiny"), false, card));
        editRow->addWidget(authorEdit, 1);
        cl->addLayout(editRow);

        QString confText = QStringLiteral("Не найдено / низкая");
        if (res.confidence == QStringLiteral("high")) {
            confText = QStringLiteral("Высокая уверенность");
        } else if (res.confidence == QStringLiteral("medium")) {
            confText = QStringLiteral("Средняя уверенность");
        }
        if (res.matchedLibrary) {
            confText += QStringLiteral("  ·  совпал с автором в библиотеке");
        }
        cl->addWidget(makeLabel(
            confText,
            (!res.author.isEmpty() && res.confidence == QStringLiteral("high"))
                ? QStringLiteral("good")
                : QStringLiteral("tiny"),
            true, card));

        if (!res.titleJp.isEmpty()) {
            cl->addWidget(makeLabel(QStringLiteral("Яп. название: %1").arg(res.titleJp),
                                    QStringLiteral("tiny"), true, card));
        }
        if (!res.reason.isEmpty() || !res.sourceUrl.isEmpty()) {
            auto* infoRow = new QHBoxLayout();
            if (!res.reason.isEmpty()) {
                infoRow->addWidget(makeLabel(res.reason, QStringLiteral("muted"), true, card), 1);
            } else {
                infoRow->addStretch(1);
            }
            if (!res.sourceUrl.isEmpty()) {
                const QString u = res.sourceUrl;
                infoRow->addWidget(makeButton(
                    QStringLiteral("Открыть источник"),
                    [u]() { QDesktopServices::openUrl(QUrl(u)); },
                    QStringLiteral("open"), QStringLiteral("flat"), u, card));
            }
            cl->addLayout(infoRow);
        }

        connect(chk, &QCheckBox::toggled, this, [this](bool) { updateApplyButton(); });
        connect(authorEdit, &QLineEdit::textChanged, this, [this](const QString&) { updateApplyButton(); });

        contentLayout_->addWidget(card);
        rows_.push_back(ResultRow{chk, res, authorEdit});
    }
    contentLayout_->addStretch(1);
    updateApplyButton();
}

void AIIdentifyDialog::updateApplyButton() {
    int count = 0;
    for (const auto& r : rows_) {
        if (r.check && r.check->isChecked() && r.authorEdit && !r.authorEdit->text().trimmed().isEmpty()) {
            ++count;
        }
    }
    applyBtn_->setEnabled(count > 0);
    applyBtn_->setText(count > 0 ? QStringLiteral("Применить (%1)").arg(count)
                                 : QStringLiteral("Применить"));
}

bool AIIdentifyDialog::acceptResults() {
    std::vector<AiIdentifyUpdate> updates;
    for (const auto& r : rows_) {
        if (!r.check || !r.check->isChecked() || !r.authorEdit) continue;
        const QString author = r.authorEdit->text().trimmed();
        if (author.isEmpty()) continue;
        updates.push_back(AiIdentifyUpdate{
            r.work.item,
            author,
            r.work.title,
            r.work.titleJp,
            r.work.releaseDate,
            r.work.sourceUrl,
        });
    }
    if (updates.empty()) {
        return false;
    }
    acceptedUpdates_ = std::move(updates);
    accept();
    return true;
}

void AIIdentifyDialog::closeEvent(QCloseEvent* event) {
    cancelWorker();
    waitForWorker(1500);
    QDialog::closeEvent(event);
}

}  // namespace mma::ui
