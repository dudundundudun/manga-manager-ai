#include "ui/order_dialog.hpp"

#include "core/ai_cluster.hpp"
#include "core/catalog.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QAbstractItemView>
#include <QBrush>
#include <QColor>
#include <QDesktopServices>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMessageBox>
#include <QMetaObject>
#include <QScrollArea>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace mma::ui {

// ============================================================================
// OrderNetThread
// ============================================================================

OrderNetThread::OrderNetThread(std::function<void(const std::atomic_bool&)> fn, QObject* parent)
    : QThread(parent), fn_(std::move(fn)) {}

void OrderNetThread::run() {
    if (fn_) {
        fn_(cancelled_);
    }
}

// ============================================================================
// OrderVerifyDialog
// ============================================================================

OrderVerifyDialog::OrderVerifyDialog(core::Store* store,
                                     const AppConfig& config,
                                     const std::vector<core::Item>& queuedItems,
                                     const std::vector<core::Item>& libraryItems,
                                     const QString& seriesTitle,
                                     const QString& author,
                                     bool autoStart,
                                     QWidget* parent)
    : QDialog(parent),
      store_(store),
      dbPath_(store ? store->path() : QString()),
      config_(config),
      libraryItems_(libraryItems) {
    for (const core::Item& it : queuedItems) {
        if (!it.offline) {
            queuedItems_.push_back(it);
        }
    }
    initialTitle_ = !seriesTitle.trimmed().isEmpty()
                        ? seriesTitle.trimmed()
                        : (!queuedItems_.empty() ? queuedItems_.front().title : QString());
    initialAuthor_ = author.trimmed();
    if (initialAuthor_.isEmpty()) {
        for (const core::Item& it : queuedItems_) {
            if (!it.author.trimmed().isEmpty()) {
                initialAuthor_ = it.author.trimmed();
                break;
            }
        }
    }

    setWindowTitle(QStringLiteral("Автопоиск и сверка порядка на сайтах"));
    resize(1040, 730);
    setMinimumSize(820, 580);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 16, 20, 16);
    root->setSpacing(12);

    root->addWidget(makeLabel(QStringLiteral("Поиск порядка на сайтах (%1 гл.)").arg(queuedItems_.size()),
                              QStringLiteral("headline"), false, this));

    errorBanner_ = makeLabel({}, QStringLiteral("warning"), true, this);
    errorBanner_->hide();
    root->addWidget(errorBanner_);

    tabs_ = new QTabWidget(this);
    root->addWidget(tabs_, 1);

    offlineOnly_ = config_.offlineOnly;
    if (!offlineOnly_ && store_ != nullptr) {
        const auto savedVal = store_->get(QStringLiteral("ai_assistant"));
        if (savedVal.has_value() && savedVal->isObject()) {
            offlineOnly_ = !core::isExternalNetworkAllowed(savedVal->asObject());
        }
    }

    buildAutoTab();
    buildSitesTab();
    buildManualTab();

    if (offlineOnly_) {
        errorBanner_->setText(QStringLiteral(
            "Включён режим «Только офлайн на этом ПК» — автопоиск по внешним каталогам и загрузка URL отключены. "
            "Показан локальный анализ названий и дат; ручное сопоставление списка и локальные модели доступны."));
        errorBanner_->show();
        if (btnRecheck_) btnRecheck_->setEnabled(false);
        if (btnFetchUrl_) btnFetchUrl_->setEnabled(false);
        if (btnAiAgy_) btnAiAgy_->setEnabled(false);
        if (btnAiCodex_) btnAiCodex_->setEnabled(false);
        if (!queuedItems_.empty()) {
            populateReport(core::analyzeOrderEvidence(queuedItems_, {}));
        }
    } else if (autoStart && !queuedItems_.empty()) {
        QTimer::singleShot(80, this, [this]() { startAutoSearch(); });
    } else if (!queuedItems_.empty()) {
        populateReport(core::analyzeOrderEvidence(queuedItems_, {}));
    }
}

OrderVerifyDialog::~OrderVerifyDialog() {
    waitForNetwork(2000);
}

void OrderVerifyDialog::buildAutoTab() {
    auto* tab = new QWidget(tabs_);
    auto* tl = new QVBoxLayout(tab);
    tl->setContentsMargins(14, 14, 14, 12);
    tl->setSpacing(10);

    summaryLabel_ = makeLabel(
        QStringLiteral("Программа автоматически проверит главы из «Сборки» в первую очередь по японским магазинам "
                       "(DLsite, BookWalker JP, Rakuten Kobo JP, DoujinLabo/FANZA, Melonbooks — дата появления и порядок серии на сайте), "
                       "сверит с E-Hentai/Chaika и датами Comiket/COMITIA и отдаст приоритет японскому сайту-продавцу."),
        QStringLiteral("muted"), true, tab);
    tl->addWidget(summaryLabel_);

    // Progress bar card
    busyRow_ = new QFrame(tab);
    busyRow_->setObjectName(QStringLiteral("card"));
    auto* bl = new QHBoxLayout(busyRow_);
    bl->setContentsMargins(10, 10, 10, 10);
    bl->setSpacing(10);
    busyLabel_ = makeLabel(QStringLiteral("Подготовка к проверке…"), QStringLiteral("tiny"), false, busyRow_);
    busyBar_ = new QProgressBar(busyRow_);
    busyBar_->setRange(0, std::max<int>(1, static_cast<int>(queuedItems_.size())));
    busyBar_->setFixedWidth(210);
    busyStop_ = makeButton(QStringLiteral("Остановить"), [this]() { stopVerify(); },
                           QStringLiteral("close"), QStringLiteral("mini"), {}, busyRow_);
    bl->addWidget(busyLabel_, 1);
    bl->addWidget(busyBar_);
    bl->addWidget(busyStop_);
    busyRow_->hide();
    tl->addWidget(busyRow_);

    // Warnings card
    warnCard_ = new QFrame(tab);
    warnCard_->setObjectName(QStringLiteral("card"));
    auto* wl = new QVBoxLayout(warnCard_);
    wl->setContentsMargins(10, 8, 10, 8);
    wl->setSpacing(6);
    warnHeading_ = makeLabel(QStringLiteral("Обнаружены расхождения между сайтами"),
                             QStringLiteral("section"), false, warnCard_);
    warnList_ = new QListWidget(warnCard_);
    warnList_->setSelectionMode(QAbstractItemView::SingleSelection);
    warnList_->setWordWrap(true);
    warnList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    warnList_->setSpacing(3);
    warnList_->setMaximumHeight(140);
    connect(warnList_, &QListWidget::currentRowChanged, this, &OrderVerifyDialog::highlightWarningRows);
    wl->addWidget(warnHeading_);
    wl->addWidget(warnList_);
    warnCard_->hide();
    tl->addWidget(warnCard_);

    // Source selector toolbar
    sourceCombo_ = new QComboBox(tab);
    sourceCombo_->setMinimumWidth(290);
    sourceCombo_->addItem(QStringLiteral("Итоговый порядок (сверка всех сайтов)"), QStringLiteral("consensus"));
    connect(sourceCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { refreshTable(); });

    btnRecheck_ = makeButton(QStringLiteral("Перепроверить сайты"), [this]() { startAutoSearch(); },
                             QStringLiteral("scan"), QStringLiteral("flat"), {}, tab);
    auto* srcRow = new QHBoxLayout();
    srcRow->setSpacing(8);
    srcRow->addWidget(makeLabel(QStringLiteral("Порядок по источнику:"), QStringLiteral("muted"), false, tab));
    srcRow->addWidget(sourceCombo_);
    srcRow->addStretch(1);
    srcRow->addWidget(btnRecheck_);
    tl->addLayout(srcRow);

    // Cross-source comparison table
    table_ = new QTableWidget(0, 6, tab);
    table_->setHorizontalHeaderLabels({
        QStringLiteral("№"),
        QStringLiteral("Глава (папка)"),
        QStringLiteral("Серия / Яп. название"),
        QStringLiteral("Яп. магазин / офиц."),
        QStringLiteral("Другие сайты"),
        QStringLiteral("Статус"),
    });
    table_->verticalHeader()->hide();
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setShowGrid(false);
    table_->setAlternatingRowColors(true);
    QHeaderView* hdr = table_->horizontalHeader();
    hdr->setSectionResizeMode(1, QHeaderView::Stretch);
    hdr->setSectionResizeMode(2, QHeaderView::Interactive);
    hdr->setSectionResizeMode(4, QHeaderView::Interactive);
    table_->setColumnWidth(0, 38);
    table_->setColumnWidth(2, 165);
    table_->setColumnWidth(3, 185);
    table_->setColumnWidth(4, 145);
    table_->setColumnWidth(5, 130);
    tl->addWidget(table_, 1);

    // 1-Click AI Conflict Resolution strip (hands off to Stage G AI / CLI providers)
    auto* aiBar = new QFrame(tab);
    aiBar->setObjectName(QStringLiteral("card"));
    auto* abl = new QHBoxLayout(aiBar);
    abl->setContentsMargins(10, 8, 10, 8);
    abl->setSpacing(8);
    btnAiAgy_ = makeButton(QStringLiteral("Antigravity"),
                           [this]() { handoffToAi(QStringLiteral("agy_cli"), true); },
                           QStringLiteral("sparkle"), {},
                           QStringLiteral("Отправить расхождения в Google Antigravity CLI (agy) в 1 клик"), aiBar);
    btnAiCodex_ = makeButton(QStringLiteral("Codex"),
                             [this]() { handoffToAi(QStringLiteral("codex_cli"), true); },
                             QStringLiteral("sparkle"), {},
                             QStringLiteral("Отправить расхождения в OpenAI Codex в 1 клик"), aiBar);
    btnAiUnsloth_ = makeButton(QStringLiteral("Unsloth"),
                               [this]() { handoffToAi(QStringLiteral("unsloth"), true); },
                               QStringLiteral("sparkle"), {},
                               QStringLiteral("Отправить расхождения в локальный Unsloth Studio / GGUF в 1 клик"), aiBar);
    btnAiLocal_ = makeButton(QStringLiteral("Другой ИИ / API…"),
                             [this]() { handoffToAi({}, false); },
                             QStringLiteral("sparkle"), QStringLiteral("flat"),
                             QStringLiteral("Открыть выбор локальной нейросети или облачного API"), aiBar);
    abl->addWidget(makeLabel(QStringLiteral("Сверить расхождения в 1 клик:"), QStringLiteral("section"), false, aiBar));
    abl->addWidget(btnAiAgy_);
    abl->addWidget(btnAiCodex_);
    abl->addWidget(btnAiUnsloth_);
    abl->addWidget(btnAiLocal_);
    abl->addStretch(1);
    tl->addWidget(aiBar);

    // Bottom buttons
    btnApply_ = makeButton(QStringLiteral("Применить порядок в Сборку"),
                           [this]() { applyCurrentOrder(); },
                           QStringLiteral("check"), QStringLiteral("primary"), {}, tab);
    btnApply_->setEnabled(false);
    auto* bot = new QHBoxLayout();
    bot->setSpacing(8);
    bot->addStretch(1);
    bot->addWidget(makeButton(QStringLiteral("Закрыть"), [this]() { reject(); }, {}, {}, {}, tab));
    bot->addWidget(btnApply_);
    tl->addLayout(bot);

    tabs_->addTab(tab, QStringLiteral("Автопоиск порядка (%1)").arg(queuedItems_.size()));
}

void OrderVerifyDialog::buildSitesTab() {
    auto* tab = new QWidget(tabs_);
    auto* tl = new QVBoxLayout(tab);
    tl->setContentsMargins(14, 14, 14, 12);
    tl->setSpacing(10);

    siteQuery_ = new QLineEdit(!initialAuthor_.isEmpty() ? initialAuthor_ : initialTitle_, tab);
    siteQuery_->setPlaceholderText(QStringLiteral("Что открыть на сайтах (автор, название или японское название)…"));
    auto* qRow = new QHBoxLayout();
    qRow->setSpacing(8);
    qRow->addWidget(siteQuery_, 1);
    qRow->addWidget(makeButton(QStringLiteral("Автор"), [this]() { siteQuery_->setText(initialAuthor_); },
                               {}, QStringLiteral("flat"), {}, tab));
    qRow->addWidget(makeButton(QStringLiteral("Название"), [this]() { siteQuery_->setText(initialTitle_); },
                               {}, QStringLiteral("flat"), {}, tab));
    tl->addLayout(qRow);

    auto* scroll = new QScrollArea(tab);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget(scroll);
    auto* cl = new QVBoxLayout(content);
    cl->setContentsMargins(0, 0, 0, 0);
    cl->setSpacing(8);

    const auto sites = config_.sites.empty() ? core::defaultSites() : config_.sites;
    for (const core::SiteEntry& site : sites) {
        auto* card = new QFrame(content);
        card->setObjectName(QStringLiteral("card"));
        auto* rl = new QHBoxLayout(card);
        rl->setContentsMargins(10, 10, 10, 10);
        rl->setSpacing(10);
        auto* info = new QVBoxLayout();
        info->setSpacing(2);
        info->addWidget(makeLabel(site.name, QStringLiteral("section"), false, card));
        if (!site.note.isEmpty()) {
            info->addWidget(makeLabel(site.note, QStringLiteral("tiny"), true, card));
        }
        rl->addLayout(info, 1);
        const QString tpl = site.url;
        rl->addWidget(makeButton(
            QStringLiteral("Открыть"),
            [this, tpl]() {
                const QString built = core::buildSiteUrl(tpl, siteQuery_->text());
                if (openUrlHook_) {
                    openUrlHook_(built);
                } else {
                    QDesktopServices::openUrl(QUrl(built));
                }
            },
            QStringLiteral("open"), {}, {}, card));
        cl->addWidget(card);
    }
    cl->addStretch(1);
    scroll->setWidget(content);
    tl->addWidget(scroll, 1);

    tabs_->addTab(tab, QStringLiteral("Сайты в 1 клик"));
}

void OrderVerifyDialog::buildManualTab() {
    auto* tab = new QWidget(tabs_);
    auto* tl = new QVBoxLayout(tab);
    tl->setContentsMargins(14, 14, 14, 12);
    tl->setSpacing(10);

    tl->addWidget(makeLabel(
        QStringLiteral("Если нужно загрузить готовый порядок по конкретной ссылке японского магазина "
                       "(DLsite, BookWalker JP, Rakuten Kobo JP) или Wikipedia, либо вставить свой список вручную:"),
        QStringLiteral("muted"), true, tab));

    urlEdit_ = new QLineEdit(tab);
    urlEdit_->setPlaceholderText(QStringLiteral("https://www.dlsite.com/.../series_id/SRI…  или  https://bookwalker.jp/series/…"));
    btnFetchUrl_ = makeButton(QStringLiteral("Загрузить список"), [this]() { fetchUrl(); },
                              QStringLiteral("globe"), {}, {}, tab);
    auto* urlRow = new QHBoxLayout();
    urlRow->setSpacing(8);
    urlRow->addWidget(urlEdit_, 1);
    urlRow->addWidget(btnFetchUrl_);
    tl->addLayout(urlRow);

    manualTitle_ = new QLineEdit(initialTitle_, tab);
    manualTitle_->setPlaceholderText(QStringLiteral("Название сборника"));
    manualAuthor_ = new QLineEdit(initialAuthor_, tab);
    manualAuthor_->setPlaceholderText(QStringLiteral("Автор"));
    auto* metaRow = new QHBoxLayout();
    metaRow->setSpacing(8);
    metaRow->addWidget(manualTitle_, 1);
    metaRow->addWidget(manualAuthor_, 1);
    tl->addLayout(metaRow);

    tocEdit_ = new QPlainTextEdit(tab);
    tocEdit_->setPlaceholderText(QStringLiteral("Вставьте названия частей по порядку — по одному в строке…"));
    tl->addWidget(tocEdit_, 1);

    manualStatus_ = makeLabel({}, QStringLiteral("muted"), true, tab);
    tl->addWidget(manualStatus_);

    auto* bot = new QHBoxLayout();
    bot->setSpacing(8);
    bot->addStretch(1);
    bot->addWidget(makeButton(QStringLiteral("Сопоставить с ИИ"), [this]() { manualAiMatch(); },
                              QStringLiteral("sparkle"), {}, {}, tab));
    bot->addWidget(makeButton(QStringLiteral("Найти в библиотеке"), [this]() { manualLocalMatch(); },
                              QStringLiteral("search"), QStringLiteral("primary"), {}, tab));
    tl->addLayout(bot);

    tabs_->addTab(tab, QStringLiteral("Вручную / по ссылке"));
}

// ============================================================================
// Auto Verification Execution
// ============================================================================

void OrderVerifyDialog::startAutoSearch() {
    if (offlineOnly_) {
        errorBanner_->setText(QStringLiteral(
            "Включён режим «Только офлайн на этом ПК» — запросы к внешним каталогам запрещены."));
        errorBanner_->show();
        return;
    }
    if (verifyThread_ != nullptr || queuedItems_.empty()) {
        return;
    }
    errorBanner_->hide();
    busyLabel_->setText(QStringLiteral("Автоматический поиск по каталогам (0/%1)…").arg(queuedItems_.size()));
    busyBar_->setRange(0, static_cast<int>(queuedItems_.size()) + 1);
    busyBar_->setValue(0);
    busyStop_->setEnabled(true);
    busyRow_->show();
    btnRecheck_->setEnabled(false);
    btnApply_->setEnabled(false);
    for (QPushButton* b : {btnAiAgy_, btnAiCodex_, btnAiUnsloth_, btnAiLocal_}) {
        b->setEnabled(false);
    }

    const QString dbPath = dbPath_;
    const auto itemsCopy = queuedItems_;
    const auto cookiesCopy = config_.exhentaiCookies;
    const auto transport = transport_;
    const auto verifier = verifier_;
    const int delayMs = delayMs_;

    verifyThread_ = new OrderNetThread([this, dbPath, itemsCopy, cookiesCopy, transport, verifier, delayMs](
                                           const std::atomic_bool& cancelled) {
        std::optional<core::OrderReport> rep;
        QString err;
        try {
            std::unique_ptr<core::Store> bgStore;
            if (!dbPath.isEmpty()) {
                bgStore = std::make_unique<core::Store>(dbPath);
            }
            core::OrderVerifyOptions opts;
            opts.exhentaiCookies = cookiesCopy;
            opts.delayMs = delayMs;
            opts.transport = transport;
            opts.verifier = verifier;
            opts.check = [&cancelled]() {
                if (cancelled.load()) {
                    throw core::OnlineError(QStringLiteral("Поиск остановлен пользователем."));
                }
            };
            opts.progress = [this](int cur, int tot, const QString& msg) {
                QMetaObject::invokeMethod(
                    this,
                    [this, cur, tot, msg]() {
                        busyBar_->setRange(0, std::max(1, tot));
                        busyBar_->setValue(cur);
                        busyLabel_->setText(msg);
                    },
                    Qt::QueuedConnection);
            };
            rep = core::verifyQueueOrder(itemsCopy, bgStore.get(), opts);
            if (bgStore) {
                bgStore->close();
            }
        } catch (const core::OnlineError& exc) {
            err = QString::fromUtf8(exc.what());
        } catch (const std::exception& exc) {
            err = QStringLiteral("Ошибка автопоиска: %1").arg(QString::fromUtf8(exc.what()));
        }
        QMetaObject::invokeMethod(
            this,
            [this, rep = std::move(rep), err]() mutable {
                OrderNetThread* t = verifyThread_;
                verifyThread_ = nullptr;
                if (t != nullptr) {
                    t->wait(1000);
                    t->deleteLater();
                }
                busyRow_->hide();
                btnRecheck_->setEnabled(true);
                for (QPushButton* b : {btnAiAgy_, btnAiCodex_, btnAiUnsloth_, btnAiLocal_}) {
                    b->setEnabled(true);
                }
                if (!err.isEmpty()) {
                    errorBanner_->setText(err);
                    errorBanner_->show();
                    if (!report_.has_value()) {
                        populateReport(core::analyzeOrderEvidence(queuedItems_, {}));
                    } else {
                        btnApply_->setEnabled(true);
                    }
                    return;
                }
                if (rep.has_value()) {
                    populateReport(*rep);
                }
            },
            Qt::QueuedConnection);
    }, this);
    verifyThread_->start();
}

void OrderVerifyDialog::stopVerify() {
    if (verifyThread_ != nullptr) {
        verifyThread_->cancel();
        busyStop_->setEnabled(false);
        busyLabel_->setText(QStringLiteral("Остановка поиска…"));
    }
}

void OrderVerifyDialog::populateReport(const core::OrderReport& report) {
    report_ = report;
    summaryLabel_->setText(report.summary);
    btnApply_->setEnabled(!report.recommendedUids.isEmpty());

    sourceCombo_->blockSignals(true);
    sourceCombo_->clear();
    sourceCombo_->addItem(QStringLiteral("Итоговый порядок (приоритет яп. магазинов)"), QStringLiteral("consensus"));
    for (const core::SourceOrder& so : report.sourceOrders) {
        const QString tag = so.jpStore
                                ? QStringLiteral("яп. магазин — приоритет")
                                : (so.official ? QStringLiteral("официальный") : QStringLiteral("даты загрузки"));
        sourceCombo_->addItem(
            QStringLiteral("%1 — %2 из %3 (%4)")
                .arg(so.label)
                .arg(so.orderedUids.size())
                .arg(report.items.size())
                .arg(tag),
            so.sourceId);
    }
    sourceCombo_->blockSignals(false);

    warnList_->clear();
    if (!report.warnings.empty()) {
        int nConf = 0;
        for (const core::OrderWarning& w : report.warnings) {
            if (w.severity == QLatin1String("conflict")) ++nConf;
        }
        if (nConf > 0) {
            warnHeading_->setText(
                QStringLiteral("Внимание: найдено расхождений между сайтами (%1) и заметок (%2)")
                    .arg(nConf)
                    .arg(report.warnings.size()));
        } else {
            warnHeading_->setText(QStringLiteral("Предупреждения и заметки (%1)").arg(report.warnings.size()));
        }
        for (const core::OrderWarning& w : report.warnings) {
            const QString prefix =
                (w.severity == QLatin1String("conflict")) ? QStringLiteral("[КОНФЛИКТ] ")
                : (w.severity == QLatin1String("warning")) ? QStringLiteral("[Внимание] ")
                                                           : QStringLiteral("[Инфо] ");
            auto* cell = new QListWidgetItem(prefix + w.title + QLatin1Char('\n') + w.detail);
            cell->setData(Qt::UserRole, w.uids);
            if (w.severity == QLatin1String("conflict")) {
                cell->setForeground(QBrush(QColor(QStringLiteral("#ff9b85"))));
            } else if (w.severity == QLatin1String("warning")) {
                cell->setForeground(QBrush(QColor(QString::fromUtf8(kColorGold))));
            } else {
                cell->setForeground(QBrush(QColor(QString::fromUtf8(kColorMuted))));
            }
            warnList_->addItem(cell);
        }
        warnCard_->show();
    } else {
        warnCard_->hide();
    }

    refreshTable();
}

void OrderVerifyDialog::refreshTable() {
    if (!report_.has_value()) {
        return;
    }
    const QString srcId = sourceCombo_->currentData().toString();
    const auto ordered = report_->orderedItems(srcId.isEmpty() ? QStringLiteral("consensus") : srcId);
    const QSet<QString> conflictUids = report_->conflictUids();

    table_->setRowCount(static_cast<int>(ordered.size()));
    for (int r = 0; r < static_cast<int>(ordered.size()); ++r) {
        const core::Item& it = ordered[static_cast<std::size_t>(r)];
        auto* numCell = new QTableWidgetItem(QStringLiteral("%1").arg(r + 1, 2, 10, QLatin1Char('0')));
        numCell->setTextAlignment(Qt::AlignCenter);
        numCell->setData(Qt::UserRole, it.uid);
        table_->setItem(r, 0, numCell);

        auto* folderCell = new QTableWidgetItem(core::winFileName(it.path));
        folderCell->setToolTip(it.path);
        table_->setItem(r, 1, folderCell);

        const auto evIt = report_->evidence.constFind(it.uid);
        if (evIt == report_->evidence.constEnd()) {
            continue;
        }
        const core::ItemEvidence& ev = evIt.value();

        QStringList serBits;
        if (!ev.seriesName.isEmpty()) serBits.append(ev.seriesName);
        if (!ev.titleJp.isEmpty()) serBits.append(ev.titleJp);
        const QString serTxt = serBits.join(QStringLiteral(" · "));
        auto* serCell = new QTableWidgetItem(serTxt.isEmpty() ? QStringLiteral("—") : serTxt);
        serCell->setToolTip(serTxt);
        table_->setItem(r, 2, serCell);

        QStringList offParts;
        const QList<QPair<QString, QString>> storeSeriesList = {
            {QStringLiteral("dlsite_series"), QStringLiteral("DL")},
            {QStringLiteral("bookwalker_series"), QStringLiteral("BW")},
            {QStringLiteral("kobo_series"), QStringLiteral("Kobo")},
        };
        const QList<QPair<QString, QString>> storeSingleList = {
            {QStringLiteral("dlsite"), QStringLiteral("DL")},
            {QStringLiteral("bookwalker"), QStringLiteral("BW")},
            {QStringLiteral("kobo"), QStringLiteral("Kobo")},
            {QStringLiteral("melonbooks"), QStringLiteral("Melon")},
            {QStringLiteral("doujinlabo"), QStringLiteral("FANZA")},
        };
        QSet<QString> shownStoreTags;
        for (const auto& [sid, tag] : storeSeriesList) {
            if (const auto fIt = ev.findings.constFind(sid); fIt != ev.findings.constEnd()) {
                offParts.append(!fIt->date.isEmpty()
                                    ? QStringLiteral("%1 #%2 · %3").arg(tag).arg(fIt->position).arg(fIt->date)
                                    : QStringLiteral("%1 #%2").arg(tag).arg(fIt->position));
                shownStoreTags.insert(tag);
            }
        }
        for (const auto& [sid, tag] : storeSingleList) {
            if (shownStoreTags.contains(tag)) continue;
            if (const auto fIt = ev.findings.constFind(sid); fIt != ev.findings.constEnd()) {
                const QString val = !fIt->date.isEmpty() ? fIt->date : fIt->rjCode;
                if (!val.isEmpty()) {
                    offParts.append(tag + QLatin1Char(' ') + val);
                    shownStoreTags.insert(tag);
                }
            }
        }
        if (!ev.eventLabel.isEmpty()) {
            if (!offParts.isEmpty()) {
                offParts.append(ev.eventLabel);
            } else if (!ev.eventDate.isEmpty()) {
                offParts.append(QStringLiteral("%1 (%2)").arg(ev.eventLabel, ev.eventDate));
            } else {
                offParts.append(ev.eventLabel);
            }
        }
        for (const QString& sid : {QStringLiteral("anilist"), QStringLiteral("mangaupdates")}) {
            if (const auto fIt = ev.findings.constFind(sid); fIt != ev.findings.constEnd() && !fIt->date.isEmpty()) {
                const QString shortLbl = fIt->sourceLabel.section(QLatin1Char(' '), 0, 0);
                offParts.append(shortLbl + QLatin1Char(' ') + fIt->date);
            }
        }
        const QString offTxt = offParts.join(QStringLiteral(" · "));
        auto* offCell = new QTableWidgetItem(offTxt.isEmpty() ? QStringLiteral("—") : offTxt);
        offCell->setToolTip(offTxt);
        table_->setItem(r, 3, offCell);

        QStringList otherParts;
        const QList<QPair<QString, QString>> uploadSites = {
            {QStringLiteral("exhentai"), QStringLiteral("ExH")},
            {QStringLiteral("ehentai"), QStringLiteral("EH")},
            {QStringLiteral("chaika"), QStringLiteral("Chaika")},
        };
        for (const auto& pair : uploadSites) {
            if (const auto fIt = ev.findings.constFind(pair.first); fIt != ev.findings.constEnd() && !fIt->date.isEmpty()) {
                otherParts.append(pair.second + QLatin1Char(' ') + fIt->date);
            }
        }
        table_->setItem(r, 4, new QTableWidgetItem(otherParts.isEmpty() ? QStringLiteral("—")
                                                                        : otherParts.join(QStringLiteral(" · "))));

        QTableWidgetItem* stCell = nullptr;
        if (conflictUids.contains(it.uid)) {
            stCell = new QTableWidgetItem(QStringLiteral("! Расхождение"));
            stCell->setForeground(QBrush(QColor(QStringLiteral("#ff9b85"))));
        } else if (ev.hasJpStoreEvidence()) {
            stCell = new QTableWidgetItem(QStringLiteral("Яп. магазин"));
            stCell->setForeground(QBrush(QColor(QString::fromUtf8(kColorMint))));
        } else if (!ev.bestOfficialDate().first.isEmpty()) {
            stCell = new QTableWidgetItem(QStringLiteral("Официально"));
            stCell->setForeground(QBrush(QColor(QString::fromUtf8(kColorMint))));
        } else if (!ev.bestAnyDate().first.isEmpty()) {
            stCell = new QTableWidgetItem(QStringLiteral("По загрузке"));
            stCell->setForeground(QBrush(QColor(QString::fromUtf8(kColorGold))));
        } else {
            stCell = new QTableWidgetItem(QStringLiteral("Не найдено"));
            stCell->setForeground(QBrush(QColor(QString::fromUtf8(kColorMuted))));
        }
        table_->setItem(r, 5, stCell);

        if (conflictUids.contains(it.uid)) {
            const QBrush tint(QColor(QStringLiteral("#2c2020")));
            for (int c = 0; c < 6; ++c) {
                if (QTableWidgetItem* cell = table_->item(r, c); cell != nullptr) {
                    cell->setBackground(tint);
                }
            }
        }
    }
}

void OrderVerifyDialog::highlightWarningRows(int rowIdx) {
    if (rowIdx < 0 || rowIdx >= warnList_->count()) {
        return;
    }
    const QStringList uidList = warnList_->item(rowIdx)->data(Qt::UserRole).toStringList();
    if (uidList.isEmpty()) {
        return;
    }
    const QSet<QString> uids(uidList.begin(), uidList.end());
    table_->clearSelection();
    int firstRow = -1;
    for (int r = 0; r < table_->rowCount(); ++r) {
        if (QTableWidgetItem* cell = table_->item(r, 0); cell != nullptr && uids.contains(cell->data(Qt::UserRole).toString())) {
            table_->selectRow(r);
            if (firstRow < 0) firstRow = r;
        }
    }
    if (firstRow >= 0) {
        table_->scrollToItem(table_->item(firstRow, 0));
    }
}

void OrderVerifyDialog::applyCurrentOrder() {
    if (!report_.has_value()) {
        return;
    }
    const QString srcId = sourceCombo_->currentData().toString();
    outcome_ = OrderDialogOutcome{};
    outcome_.action = OrderDialogOutcome::Action::ApplyOrder;
    outcome_.items = report_->orderedItems(srcId.isEmpty() ? QStringLiteral("consensus") : srcId);
    outcome_.title = !report_->seriesTitle.isEmpty() ? report_->seriesTitle : initialTitle_;
    outcome_.author = !report_->author.isEmpty() ? report_->author : initialAuthor_;
    outcome_.report = report_;
    accept();
}

void OrderVerifyDialog::handoffToAi(const QString& provider, bool autoRun) {
    outcome_ = OrderDialogOutcome{};
    outcome_.action = OrderDialogOutcome::Action::AiVerify;
    outcome_.report = report_;
    outcome_.provider = provider;
    outcome_.autoRun = autoRun;
    accept();
}

// ============================================================================
// Tab 3: Manual URL / Paste List
// ============================================================================

void OrderVerifyDialog::fetchUrl() {
    if (offlineOnly_) {
        errorBanner_->setText(QStringLiteral(
            "Включён режим «Только офлайн на этом ПК» — загрузка страниц по URL запрещена."));
        errorBanner_->show();
        return;
    }
    const QString url = urlEdit_->text().trimmed();
    if (url.isEmpty() || urlThread_ != nullptr) {
        return;
    }
    btnFetchUrl_->setEnabled(false);
    manualStatus_->setText(QStringLiteral("Загрузка списка серии…"));

    const auto transport = transport_;
    urlThread_ = new OrderNetThread([this, url, transport](const std::atomic_bool& cancelled) {
        std::optional<core::SeriesListResult> res;
        QString err;
        try {
            auto check = [&cancelled]() {
                if (cancelled.load()) {
                    throw core::OnlineError(QStringLiteral("Загрузка отменена."));
                }
            };
            res = core::fetchSeriesFromUrl(url, check, transport);
        } catch (const core::OnlineError& exc) {
            err = QString::fromUtf8(exc.what());
        } catch (const std::exception& exc) {
            err = QStringLiteral("Ошибка загрузки: %1").arg(QString::fromUtf8(exc.what()));
        }
        QMetaObject::invokeMethod(
            this,
            [this, res = std::move(res), err]() {
                OrderNetThread* t = urlThread_;
                urlThread_ = nullptr;
                if (t != nullptr) {
                    t->wait(1000);
                    t->deleteLater();
                }
                btnFetchUrl_->setEnabled(true);
                if (!err.isEmpty()) {
                    manualStatus_->setText(err);
                    return;
                }
                if (res.has_value()) {
                    if (!res->title.isEmpty() && manualTitle_->text().trimmed().isEmpty()) {
                        manualTitle_->setText(res->title);
                    }
                    if (!res->author.isEmpty() && manualAuthor_->text().trimmed().isEmpty()) {
                        manualAuthor_->setText(res->author);
                    }
                    QStringList numbered;
                    for (int i = 0; i < res->titles.size(); ++i) {
                        numbered.append(QStringLiteral("%1. %2").arg(i + 1).arg(res->titles[i]));
                    }
                    tocEdit_->setPlainText(numbered.join(QLatin1Char('\n')));
                    manualStatus_->setText(QStringLiteral("Загружено позиций: %1 (%2).")
                                               .arg(res->titles.size())
                                               .arg(res->source));
                }
            },
            Qt::QueuedConnection);
    }, this);
    urlThread_->start();
}

void OrderVerifyDialog::manualLocalMatch() {
    const QStringList titles = core::parseFlexibleToc(tocEdit_->toPlainText());
    if (titles.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Список пуст"),
                                 QStringLiteral("Вставьте хотя бы одно название части."));
        return;
    }
    const QString author = manualAuthor_->text().trimmed();
    const auto rows = core::matchTocToItems(titles, libraryItems_, author);
    std::vector<core::Item> matched;
    QSet<QString> seen;
    for (const auto& candidates : rows) {
        for (const core::Item& it : candidates) {
            if (!seen.contains(it.uid)) {
                seen.insert(it.uid);
                matched.push_back(it);
                break;
            }
        }
    }
    if (matched.empty()) {
        manualStatus_->setText(QStringLiteral("Совпадений по точному названию не нашлось — нажмите «Сопоставить с ИИ»."));
        return;
    }
    outcome_ = OrderDialogOutcome{};
    outcome_.action = OrderDialogOutcome::Action::LoadBuilder;
    outcome_.title = !manualTitle_->text().trimmed().isEmpty() ? manualTitle_->text().trimmed() : titles.first();
    outcome_.author = author;
    outcome_.items = std::move(matched);
    accept();
}

void OrderVerifyDialog::manualAiMatch() {
    const QStringList titles = core::parseFlexibleToc(tocEdit_->toPlainText());
    if (titles.size() < 2) {
        QMessageBox::information(this, QStringLiteral("Нужен список частей"),
                                 QStringLiteral("Вставьте хотя бы два названия для сверки с ИИ."));
        return;
    }
    outcome_ = OrderDialogOutcome{};
    outcome_.action = OrderDialogOutcome::Action::AiMatch;
    outcome_.title = !manualTitle_->text().trimmed().isEmpty() ? manualTitle_->text().trimmed() : titles.first();
    outcome_.author = manualAuthor_->text().trimmed();
    outcome_.titles = titles;
    outcome_.source = !urlEdit_->text().trimmed().isEmpty() ? urlEdit_->text().trimmed()
                                                            : QStringLiteral("Вставленный список");
    accept();
}

void OrderVerifyDialog::waitForNetwork(int timeoutMs) {
    for (OrderNetThread* t : {verifyThread_, urlThread_}) {
        if (t != nullptr) {
            t->cancel();
            t->wait(timeoutMs);
        }
    }
}

void OrderVerifyDialog::closeEvent(QCloseEvent* event) {
    waitForNetwork(1500);
    QDialog::closeEvent(event);
}

}  // namespace mma::ui
