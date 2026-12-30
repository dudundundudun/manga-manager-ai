#include "ui/online_dialog.hpp"

#include "core/catalog.hpp"
#include "core/diagnostics.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QAbstractItemView>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QScrollArea>
#include <QSet>
#include <QUrl>
#include <QVBoxLayout>

namespace mma::ui {

namespace {

class OnlineNetThread final : public QThread {
public:
    explicit OnlineNetThread(std::function<std::any(const core::OnlineCancelCheck&)> fn,
                             QObject* parent = nullptr)
        : QThread(parent), fn_(std::move(fn)) {}

    std::any result;
    QString errorText;

protected:
    void run() override {
        auto check = [this]() {
            if (isInterruptionRequested()) {
                throw mma::diag::CancelledError();
            }
        };
        try {
            result = fn_(check);
        } catch (const mma::diag::CancelledError&) {
            errorText = QStringLiteral("Поиск отменён.");
        } catch (const core::OnlineError& exc) {
            errorText = QString::fromUtf8(exc.what());
        } catch (const std::exception& exc) {
            errorText = QStringLiteral("Ошибка поиска: %1").arg(QString::fromUtf8(exc.what()));
        }
    }

private:
    std::function<std::any(const core::OnlineCancelCheck&)> fn_;
};

QString seedStem(const core::Item& it) {
    const QString name = core::winFileName(it.path);
    if (!it.isArchive) return name;
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    return dot > 0 ? name.left(dot) : name;
}

}  // namespace

OnlineDialog::OnlineDialog(const AppConfig& config,
                           const std::vector<core::Item>& libraryItems,
                           const std::optional<core::Item>& seedItem,
                           int initialTab,
                           QWidget* parent)
    : QDialog(parent),
      config_(config),
      libraryItems_(libraryItems),
      seedItem_(seedItem),
      foundAuthor_(seedItem.has_value() ? seedItem->author : QString()) {
    setWindowTitle(QStringLiteral("Найти автора и порядок серии"));
    resize(840, 650);
    setMinimumSize(680, 520);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 16, 20, 16);
    root->setSpacing(12);

    root->addWidget(makeLabel(QStringLiteral("Найти автора и порядок серии"),
                              QStringLiteral("headline"), false, this));

    errorBanner_ = makeLabel({}, QStringLiteral("warning"), true, this);
    errorBanner_->hide();
    root->addWidget(errorBanner_);

    tabs_ = new QTabWidget(this);
    root->addWidget(tabs_, 1);

    buildSearchTab();
    buildSitesTab();
    buildOrderTab();

    // Slim busy row
    busyRow_ = new QFrame(this);
    auto* bl = new QHBoxLayout(busyRow_);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(10);
    busyLabel_ = makeLabel({}, QStringLiteral("tiny"), false, busyRow_);
    busyBar_ = new QProgressBar(busyRow_);
    busyBar_->setRange(0, 0);
    busyBar_->setFixedWidth(180);
    busyCancelBtn_ = makeButton(QStringLiteral("Отменить"), [this]() { cancelNetwork(); },
                                QStringLiteral("close"), QStringLiteral("mini"), {}, busyRow_);
    bl->addWidget(busyLabel_, 1);
    bl->addWidget(busyBar_);
    bl->addWidget(busyCancelBtn_);
    busyRow_->hide();
    root->addWidget(busyRow_);

    auto* foot = new QHBoxLayout();
    foot->addStretch(1);
    foot->addWidget(makeButton(QStringLiteral("Закрыть"), [this]() { reject(); }, {}, {}, {}, this));
    root->addLayout(foot);

    if (initialTab >= 0 && initialTab < tabs_->count()) {
        tabs_->setCurrentIndex(initialTab);
    }

    if (config_.offlineOnly) {
        errorBanner_->setText(QStringLiteral(
            "Включён режим «Только офлайн на этом ПК» — внешние онлайн-каталоги и загрузка по ссылкам отключены. "
            "Вы можете вручную вставить список оглавления на вкладке «Порядок серии»."));
        errorBanner_->show();
        if (searchBtn_) searchBtn_->setEnabled(false);
        if (btnFetchUrl_) btnFetchUrl_->setEnabled(false);
    }
}

OnlineDialog::~OnlineDialog() {
    if (worker_ != nullptr) {
        worker_->requestInterruption();
        worker_->wait(1500);
    }
}

void OnlineDialog::buildSearchTab() {
    auto* tab = new QWidget(tabs_);
    auto* tl = new QVBoxLayout(tab);
    tl->setContentsMargins(14, 14, 14, 12);
    tl->setSpacing(10);

    tl->addWidget(makeLabel(
        QStringLiteral("Если в имени папки нет автора или нужно узнать оригинальное японское название — "
                       "поищите работу прямо здесь."),
        QStringLiteral("muted"), true, tab));

    QString initQuery;
    if (seedItem_.has_value()) {
        if (!seedItem_->parsed.codes.isEmpty()) {
            initQuery = seedItem_->parsed.codes.first();
        } else {
            initQuery = !seedItem_->title.isEmpty() ? seedItem_->title : seedStem(*seedItem_);
        }
    }

    queryEdit_ = new QLineEdit(initQuery, tab);
    queryEdit_->setPlaceholderText(QStringLiteral("Название манги или код RJ…"));
    connect(queryEdit_, &QLineEdit::returnPressed, this, &OnlineDialog::runAutoSearch);

    const bool exOk = core::hasExhentaiCookies(config_.exhentaiCookies);
    sourceBox_ = new QComboBox(tab);
    sourceBox_->addItem(
        exOk ? QStringLiteral("Умный каскад (все 9 источников с ExHentai)")
             : QStringLiteral("Умный каскад (все 8 источников)"),
        QStringLiteral("cascade"));
    sourceBox_->addItem(QStringLiteral("E-Hentai (додзинси и переводы)"), QStringLiteral("ehentai"));
    if (exOk) {
        sourceBox_->addItem(QStringLiteral("ExHentai (по вашим cookie)"), QStringLiteral("exhentai"));
    }
    sourceBox_->addItem(QStringLiteral("Chaika (архив удалённых и FAKKU)"), QStringLiteral("chaika"));
    sourceBox_->addItem(QStringLiteral("DLsite (японский, серии и RJ)"), QStringLiteral("dlsite"));
    sourceBox_->addItem(QStringLiteral("BookWalker JP (японский каталог манги)"), QStringLiteral("bookwalker"));
    sourceBox_->addItem(QStringLiteral("MangaDex (веб-манга и переводы)"), QStringLiteral("mangadex"));
    sourceBox_->addItem(QStringLiteral("AniList (манга, теги и связи серий)"), QStringLiteral("anilist"));
    sourceBox_->addItem(QStringLiteral("MangaUpdates (энциклопедия манги)"), QStringLiteral("mangaupdates"));
    if (seedItem_.has_value() && !seedItem_->pages.empty()) {
        sourceBox_->addItem(QStringLiteral("По обложке (SHA-1, без загрузки файла)"), QStringLiteral("cover"));
    }
    if (seedItem_.has_value() && !seedItem_->parsed.codes.isEmpty()) {
        const int dlIdx = sourceBox_->findData(QStringLiteral("dlsite"));
        if (dlIdx >= 0) sourceBox_->setCurrentIndex(dlIdx);
    }

    searchBtn_ = makeButton(QStringLiteral("Искать"), [this]() { runAutoSearch(); },
                            QStringLiteral("search"), QStringLiteral("primary"), {}, tab);
    auto* topRow = new QHBoxLayout();
    topRow->setSpacing(8);
    topRow->addWidget(queryEdit_, 1);
    topRow->addWidget(sourceBox_);
    topRow->addWidget(searchBtn_);
    tl->addLayout(topRow);

    resultsList_ = new QListWidget(tab);
    resultsList_->setSelectionMode(QAbstractItemView::SingleSelection);
    connect(resultsList_, &QListWidget::currentRowChanged, this, &OnlineDialog::updateHitDetails);
    tl->addWidget(resultsList_, 1);

    hitInfo_ = makeLabel(QStringLiteral("Введите название и нажмите «Искать»."),
                         QStringLiteral("muted"), true, tab);
    hitInfo_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    tl->addWidget(hitInfo_);

    btnApplyAuthor_ = makeButton(QStringLiteral("Применить автора"), [this]() { applyCurrentHit(); },
                                 QStringLiteral("check"), QStringLiteral("primary"), {}, tab);
    btnToSites_ = makeButton(QStringLiteral("Искать порядок по яп. названию →"),
                             [this]() { sendHitToSites(); }, QStringLiteral("globe"), {}, {}, tab);
    btnLoadDlsiteSeries_ = makeButton(QStringLiteral("Загрузить всю серию DLsite"),
                                      [this]() { loadHitDlsiteSeries(); },
                                      QStringLiteral("book"), {}, {}, tab);
    btnOpenHit_ = makeButton(QStringLiteral("Открыть страницу"), [this]() { openHitUrl(); },
                             QStringLiteral("open"), QStringLiteral("flat"), {}, tab);
    for (QPushButton* b : {btnApplyAuthor_, btnToSites_, btnLoadDlsiteSeries_, btnOpenHit_}) {
        b->setEnabled(false);
    }
    btnLoadDlsiteSeries_->hide();

    auto* actRow = new QHBoxLayout();
    actRow->setSpacing(8);
    actRow->addWidget(btnApplyAuthor_);
    actRow->addWidget(btnToSites_);
    actRow->addWidget(btnLoadDlsiteSeries_);
    actRow->addStretch(1);
    actRow->addWidget(btnOpenHit_);
    tl->addLayout(actRow);

    tabs_->addTab(tab, QStringLiteral("Автопоиск"));
}

void OnlineDialog::buildSitesTab() {
    auto* tab = new QWidget(tabs_);
    auto* tl = new QVBoxLayout(tab);
    tl->setContentsMargins(14, 14, 14, 12);
    tl->setSpacing(10);

    const QString seedTitle = seedItem_.has_value()
                                  ? (!seedItem_->title.isEmpty() ? seedItem_->title : seedStem(*seedItem_))
                                  : QString();
    siteQuery_ = new QLineEdit(seedTitle, tab);
    siteQuery_->setPlaceholderText(
        QStringLiteral("Что искать на сайтах (название, японское название или автор)…"));

    auto* btnTitle = makeButton(QStringLiteral("Название"), [this, seedTitle]() { siteQuery_->setText(seedTitle); },
                                {}, QStringLiteral("flat"), {}, tab);
    btnFillJp_ = makeButton(QStringLiteral("Японское"), [this]() { siteQuery_->setText(foundJpTitle_); },
                            {}, QStringLiteral("flat"), {}, tab);
    btnFillJp_->setVisible(false);
    btnFillAuthor_ = makeButton(QStringLiteral("Автор"), [this]() { siteQuery_->setText(foundAuthor_); },
                                {}, QStringLiteral("flat"), {}, tab);
    btnFillAuthor_->setVisible(!foundAuthor_.isEmpty());

    auto* qRow = new QHBoxLayout();
    qRow->setSpacing(8);
    qRow->addWidget(siteQuery_, 1);
    qRow->addWidget(btnTitle);
    qRow->addWidget(btnFillJp_);
    qRow->addWidget(btnFillAuthor_);
    tl->addLayout(qRow);

    auto* scroll = new QScrollArea(tab);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget(scroll);
    auto* cl = new QVBoxLayout(content);
    cl->setContentsMargins(6, 6, 6, 6);
    cl->setSpacing(8);
    scroll->setWidget(content);
    tl->addWidget(scroll, 1);

    const auto sites = config_.sites.empty() ? core::defaultSites() : config_.sites;
    std::vector<core::SiteEntry> authorSites;
    std::vector<core::SiteEntry> orderSites;
    for (const auto& s : sites) {
        if (s.category == QLatin1String("author")) authorSites.push_back(s);
        else orderSites.push_back(s);
    }

    auto addGroup = [&](const QString& heading, const std::vector<core::SiteEntry>& entries) {
        if (entries.empty()) return;
        cl->addWidget(makeLabel(heading, QStringLiteral("section"), false, content));
        for (const core::SiteEntry& s : entries) {
            auto* card = new QFrame(content);
            card->setObjectName(QStringLiteral("card"));
            auto* rl = new QHBoxLayout(card);
            rl->setContentsMargins(10, 8, 10, 8);
            rl->setSpacing(10);

            auto* infoCol = new QVBoxLayout();
            infoCol->setSpacing(2);
            infoCol->addWidget(makeLabel(s.name, QStringLiteral("section"), false, card));
            if (!s.note.isEmpty()) {
                infoCol->addWidget(makeLabel(s.note, QStringLiteral("tiny"), true, card));
            }
            rl->addLayout(infoCol, 1);
            if (s.id == QLatin1String("saucenao") && seedItem_.has_value()) {
                rl->addWidget(makeButton(QStringLiteral("Папка с обложкой"), [this]() { openSeedDir(); },
                                         QStringLiteral("folder"), QStringLiteral("flat"), {}, card));
            }
            const QString tpl = s.url;
            rl->addWidget(makeButton(QStringLiteral("Открыть"),
                                     [this, tpl]() { openSiteTemplate(tpl); },
                                     QStringLiteral("open"), {}, {}, card));
            cl->addWidget(card);
        }
    };

    addGroup(QStringLiteral("Найти автора, кружок и японское название"), authorSites);
    addGroup(QStringLiteral("Посмотреть порядок выхода и список частей серии"), orderSites);
    cl->addStretch(1);

    tl->addWidget(makeLabel(QStringLiteral("Список сайтов можно редактировать в Настройках → «Сайты»."),
                            QStringLiteral("tiny"), false, tab));
    tabs_->addTab(tab, QStringLiteral("Сайты в 1 клик"));
}

void OnlineDialog::buildOrderTab() {
    auto* tab = new QWidget(tabs_);
    auto* tl = new QVBoxLayout(tab);
    tl->setContentsMargins(14, 14, 14, 12);
    tl->setSpacing(10);

    tl->addWidget(makeLabel(
        QStringLiteral("Вставьте ссылку на серию японского магазина (DLsite, BookWalker JP, Rakuten Kobo JP) или Wikipedia, "
                       "либо просто скопируйте список названий по порядку — по одному в строке."),
        QStringLiteral("muted"), true, tab));

    urlEdit_ = new QLineEdit(tab);
    urlEdit_->setPlaceholderText(
        QStringLiteral("Ссылка на серию (dlsite.com/..., bookwalker.jp/series/..., kobo.com/...)"));
    btnFetchUrl_ = makeButton(QStringLiteral("Загрузить список"), [this]() { fetchFromUrl(); },
                              QStringLiteral("globe"), {}, {}, tab);
    auto* urlRow = new QHBoxLayout();
    urlRow->setSpacing(8);
    urlRow->addWidget(urlEdit_, 1);
    urlRow->addWidget(btnFetchUrl_);
    tl->addLayout(urlRow);

    seriesTitleEdit_ = new QLineEdit(seedItem_.has_value() ? seedItem_->title : QString(), tab);
    seriesTitleEdit_->setPlaceholderText(QStringLiteral("Название общего сборника"));
    seriesAuthorEdit_ = new QLineEdit(foundAuthor_, tab);
    seriesAuthorEdit_->setPlaceholderText(QStringLiteral("Автор (пусто — искать по всей библиотеке)"));
    auto* metaRow = new QHBoxLayout();
    metaRow->setSpacing(8);
    metaRow->addWidget(seriesTitleEdit_, 1);
    metaRow->addWidget(seriesAuthorEdit_, 1);
    tl->addLayout(metaRow);

    tocEdit_ = new QPlainTextEdit(tab);
    tocEdit_->setPlaceholderText(QStringLiteral(
        "Вставьте названия частей сверху вниз, например:\n"
        "1. Первая часть\n"
        "2. Вторая часть\n"
        "или просто скопированные строки со страницы каталога"));
    tl->addWidget(tocEdit_, 1);

    matchSummary_ = makeLabel({}, QStringLiteral("muted"), true, tab);
    tl->addWidget(matchSummary_);

    btnMatchLocal_ = makeButton(QStringLiteral("Найти в библиотеке"), [this]() { applyLocalMatch(); },
                                QStringLiteral("search"), QStringLiteral("primary"), {}, tab);
    btnMatchAi_ = makeButton(QStringLiteral("Сопоставить с ИИ"), [this]() { requestAiMatch(); },
                             QStringLiteral("sparkle"), {}, {}, tab);
    auto* btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    btnRow->addStretch(1);
    btnRow->addWidget(btnMatchAi_);
    btnRow->addWidget(btnMatchLocal_);
    tl->addLayout(btnRow);

    tabs_->addTab(tab, QStringLiteral("Порядок серии"));
}

void OnlineDialog::startNetworkTask(const QString& labelText,
                                    std::function<std::any(const core::OnlineCancelCheck&)> fn,
                                    std::function<void(const std::any&)> onDone) {
    if (worker_ != nullptr) return;
    errorBanner_->hide();
    busyLabel_->setText(labelText);
    busyRow_->show();
    tabs_->setEnabled(false);
    networkFinished_ = false;

    auto* thread = new OnlineNetThread(std::move(fn), this);
    worker_ = thread;
    connect(thread, &QThread::finished, this, [this, thread, onDone = std::move(onDone)]() {
        if (worker_ == thread) {
            worker_ = nullptr;
        }
        const std::any res = std::move(thread->result);
        const QString err = thread->errorText;
        thread->deleteLater();
        busyRow_->hide();
        tabs_->setEnabled(true);
        networkFinished_ = true;
        if (!err.isEmpty()) {
            errorBanner_->setText(err);
            errorBanner_->show();
            return;
        }
        onDone(res);
    });
    thread->start();
}

void OnlineDialog::cancelNetwork() {
    if (worker_ != nullptr) {
        worker_->requestInterruption();
    }
}

bool OnlineDialog::waitForNetwork(int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!networkFinished_ && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    QCoreApplication::processEvents();
    return networkFinished_;
}

void OnlineDialog::runAutoSearch() {
    if (config_.offlineOnly) {
        errorBanner_->setText(QStringLiteral(
            "Включён режим «Только офлайн на этом ПК» — поиск по внешним каталогам запрещён."));
        errorBanner_->show();
        return;
    }
    const QString q = queryEdit_->text().trimmed();
    const QString src = sourceBox_->currentData().toString();
    if (src == QLatin1String("cover") && !config_.allowCoverSha1) {
        errorBanner_->setText(QStringLiteral(
            "Поиск по SHA-1 хешу обложки отключён в Настройках («Для опытных»)."));
        errorBanner_->show();
        return;
    }
    if (src != QLatin1String("cover") && q.isEmpty()) {
        return;
    }
    const auto cookies = config_.exhentaiCookies;
    const auto seed = seedItem_;
    const bool allowSha1 = config_.allowCoverSha1;
    const QString lblName = sourceBox_->currentText().section(QLatin1Char('('), 0, 0).trimmed();

    startNetworkTask(
        QStringLiteral("Поиск: %1…").arg(lblName),
        [q, src, cookies, seed, allowSha1](const core::OnlineCancelCheck& chk) -> std::any {
            if (src == QLatin1String("cascade")) {
                return core::searchCascade(
                    q, (allowSha1 && seed.has_value()) ? &(*seed) : nullptr, 6, cookies, chk);
            }
            if (src == QLatin1String("ehentai")) return core::searchEHentai(q, 8, chk);
            if (src == QLatin1String("exhentai")) return core::searchExHentai(q, cookies, 8, chk);
            if (src == QLatin1String("chaika")) return core::searchChaika(q, 6, chk);
            if (src == QLatin1String("dlsite")) return core::searchDlsite(q, 6, chk);
            if (src == QLatin1String("bookwalker")) return core::searchBookWalkerJp(q, 6, chk);
            if (src == QLatin1String("mangadex")) return core::searchMangaDex(q, 6, chk);
            if (src == QLatin1String("anilist")) return core::searchAniList(q, 6, chk);
            if (src == QLatin1String("mangaupdates")) return core::searchMangaUpdates(q, 8, chk);
            if (src == QLatin1String("cover") && seed.has_value()) {
                return core::searchByCoverHash(*seed, 4, cookies, chk);
            }
            return std::vector<core::OnlineHit>{};
        },
        [this](const std::any& res) {
            if (res.has_value()) {
                showHits(std::any_cast<const std::vector<core::OnlineHit>&>(res));
            }
        });
}

void OnlineDialog::showHits(const std::vector<core::OnlineHit>& hits) {
    hits_ = hits;
    resultsList_->clear();
    if (hits_.empty()) {
        hitInfo_->setText(QStringLiteral(
            "Ничего не найдено. Попробуйте укоротить название, переключить сайт "
            "или поискать на вкладке «Сайты в 1 клик»."));
        updateHitDetails(-1);
        return;
    }

    // F08: sort verified matches first, disputed proposals next, rejected last
    std::vector<core::CandidateVerification> vers;
    if (seedItem_.has_value()) {
        const auto checkFn = verifier_ ? verifier_ : core::defaultVerifyOnlineCandidate;
        std::vector<std::pair<core::OnlineHit, core::CandidateVerification>> ranked;
        ranked.reserve(hits_.size());
        for (const core::OnlineHit& h : hits_) {
            ranked.emplace_back(h, checkFn(*seedItem_, h));
        }
        std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
            auto tier = [](const core::CandidateVerification& v) {
                if (v.accepted && !v.uncertain) return 2;
                if (v.accepted && v.uncertain) return 1;
                return 0;
            };
            const int ta = tier(a.second);
            const int tb = tier(b.second);
            if (ta != tb) return ta > tb;
            return a.second.score > b.second.score;
        });
        hits_.clear();
        for (auto& [h, v] : ranked) {
            hits_.push_back(std::move(h));
            vers.push_back(std::move(v));
        }
    }

    for (std::size_t i = 0; i < hits_.size(); ++i) {
        const core::OnlineHit& h = hits_[i];
        QString prefix;
        if (i < vers.size()) {
            if (vers[i].accepted && !vers[i].uncertain) prefix = QStringLiteral("[✓] ");
            else if (vers[i].accepted && vers[i].uncertain) prefix = QStringLiteral("[? Предложение] ");
            else prefix = QStringLiteral("[✕ Не совпало] ");
        }
        QStringList parts{prefix + h.title};
        if (!h.author.isEmpty()) parts.append(QStringLiteral("Автор: %1").arg(h.author));
        if (!h.series.isEmpty()) parts.append(QStringLiteral("Серия: %1").arg(h.series));
        if (!h.date.isEmpty()) parts.append(h.date);
        if (h.pages > 0) parts.append(QStringLiteral("%1 стр.").arg(h.pages));
        resultsList_->addItem(parts.join(QStringLiteral("   ·   ")));
    }
    resultsList_->setCurrentRow(0);
}

const core::OnlineHit* OnlineDialog::currentHit() const {
    const int i = resultsList_->currentRow();
    if (i < 0 || static_cast<std::size_t>(i) >= hits_.size()) return nullptr;
    return &hits_[static_cast<std::size_t>(i)];
}

void OnlineDialog::updateHitDetails(int /*rowIdx*/) {
    const core::OnlineHit* hit = currentHit();
    const bool has = (hit != nullptr);
    btnApplyAuthor_->setEnabled(has && (!hit->author.isEmpty() || !hit->title.isEmpty()));
    btnToSites_->setEnabled(has);
    btnOpenHit_->setEnabled(has && !hit->url.isEmpty());
    btnLoadDlsiteSeries_->setVisible(has && !hit->seriesUrl.isEmpty());
    btnLoadDlsiteSeries_->setEnabled(has && !hit->seriesUrl.isEmpty());
    if (!has) return;

    QStringList lines{QStringLiteral("Название: %1").arg(hit->title)};
    if (!hit->titleJp.isEmpty() && hit->titleJp != hit->title) {
        lines.append(QStringLiteral("Японское название: %1").arg(hit->titleJp));
    }
    lines.append(QStringLiteral("Автор / Кружок: %1")
                     .arg(hit->author.isEmpty() ? QStringLiteral("не указан") : hit->author));
    if (!hit->series.isEmpty()) lines.append(QStringLiteral("Серия: %1").arg(hit->series));
    if (!hit->rjCode.isEmpty()) lines.append(QStringLiteral("Код: %1").arg(hit->rjCode));
    if (!hit->tags.isEmpty()) lines.append(QStringLiteral("Теги: ") + hit->tags.mid(0, 10).join(QStringLiteral(", ")));
    if (!hit->extra.isEmpty() &&
        (hit->source == QLatin1String("AniList") || hit->source == QLatin1String("MangaUpdates"))) {
        lines.append(QStringLiteral("Связи: ") + hit->extra.mid(0, 4).join(QStringLiteral("  ·  ")));
    }
    lines.append(QStringLiteral("Источник: %1").arg(hit->source));

    if (seedItem_.has_value()) {
        const auto checkFn = verifier_ ? verifier_ : core::defaultVerifyOnlineCandidate;
        const core::CandidateVerification ver = checkFn(*seedItem_, *hit);
        if (!ver.accepted || ver.uncertain) {
            lines.append(QStringLiteral("⚠ Проверка совпадения: %1").arg(ver.reason));
        }
    }
    hitInfo_->setText(lines.join(QLatin1Char('\n')));

    if (!hit->titleJp.isEmpty()) {
        foundJpTitle_ = hit->titleJp;
        btnFillJp_->setVisible(true);
    }
    if (!hit->author.isEmpty()) {
        foundAuthor_ = hit->author;
        btnFillAuthor_->setVisible(true);
    }
}

void OnlineDialog::applyCurrentHit() {
    const core::OnlineHit* hit = currentHit();
    if (hit == nullptr) return;

    if (hit->source == QLatin1String("MangaUpdates") && hit->author.isEmpty() && !hit->extra.isEmpty()) {
        const QString sid = hit->extra.first();
        startNetworkTask(
            QStringLiteral("Загрузка карточки MangaUpdates…"),
            [sid](const core::OnlineCancelCheck& chk) -> std::any {
                return core::fetchMangaUpdatesSeries(sid, chk);
            },
            [this](const std::any& res) {
                if (!res.has_value()) return;
                const auto& detail = std::any_cast<const core::OnlineHit&>(res);
                outcome_.action = OnlineDialogOutcome::Action::ApplyMeta;
                outcome_.author = detail.author;
                outcome_.title = detail.title;
                outcome_.titleJp = detail.titleJp;
                outcome_.series = detail.series;
                outcome_.releaseDate = detail.date;
                outcome_.rjCode = detail.rjCode;
                outcome_.sourceUrl = detail.url;
                outcome_.tags = detail.tags;
                accept();
            });
        return;
    }

    outcome_.action = OnlineDialogOutcome::Action::ApplyMeta;
    outcome_.author = hit->author;
    outcome_.title = !hit->series.isEmpty() ? hit->series : hit->title;
    outcome_.titleJp = hit->titleJp;
    outcome_.series = hit->series;
    outcome_.releaseDate = hit->date;
    outcome_.rjCode = hit->rjCode;
    outcome_.sourceUrl = hit->url;
    outcome_.tags = hit->tags;
    accept();
}

void OnlineDialog::sendHitToSites() {
    const core::OnlineHit* hit = currentHit();
    if (hit == nullptr) return;
    const QString query = !hit->titleJp.isEmpty() ? hit->titleJp
                          : (!hit->author.isEmpty() ? hit->author : hit->title);
    siteQuery_->setText(query);
    if (!hit->author.isEmpty()) seriesAuthorEdit_->setText(hit->author);
    tabs_->setCurrentIndex(1);
}

void OnlineDialog::loadHitDlsiteSeries() {
    const core::OnlineHit* hit = currentHit();
    if (hit == nullptr || hit->seriesUrl.isEmpty()) return;
    urlEdit_->setText(hit->seriesUrl);
    tabs_->setCurrentIndex(2);
    fetchFromUrl();
}

void OnlineDialog::openHitUrl() {
    const core::OnlineHit* hit = currentHit();
    if (hit == nullptr || hit->url.isEmpty()) return;
    if (openUrlHook_) openUrlHook_(hit->url);
    else QDesktopServices::openUrl(QUrl(hit->url));
}

void OnlineDialog::openSiteTemplate(const QString& urlTemplate) {
    const QString url = core::buildSiteUrl(urlTemplate, siteQuery_->text());
    if (openUrlHook_) openUrlHook_(url);
    else QDesktopServices::openUrl(QUrl(url));
}

void OnlineDialog::openSeedDir() {
    if (!seedItem_.has_value()) return;
    const QString target = seedItem_->isArchive ? core::winParentPath(seedItem_->path) : seedItem_->path;
    if (openFolderHook_) openFolderHook_(target);
    else QDesktopServices::openUrl(QUrl::fromLocalFile(target));
}

void OnlineDialog::fetchFromUrl() {
    if (config_.offlineOnly) {
        errorBanner_->setText(QStringLiteral(
            "Включён режим «Только офлайн на этом ПК» — загрузка страниц из интернета запрещена."));
        errorBanner_->show();
        return;
    }
    const QString url = urlEdit_->text().trimmed();
    if (url.isEmpty()) return;
    startNetworkTask(
        QStringLiteral("Загрузка списка серии…"),
        [url](const core::OnlineCancelCheck& chk) -> std::any {
            return core::fetchSeriesFromUrl(url, chk);
        },
        [this](const std::any& res) {
            if (res.has_value()) {
                populateSeriesList(std::any_cast<const core::SeriesListResult&>(res));
            }
        });
}

void OnlineDialog::populateSeriesList(const core::SeriesListResult& res) {
    if (!res.title.isEmpty() && seriesTitleEdit_->text().trimmed().isEmpty()) {
        seriesTitleEdit_->setText(res.title);
    }
    if (!res.author.isEmpty() && seriesAuthorEdit_->text().trimmed().isEmpty()) {
        seriesAuthorEdit_->setText(res.author);
    }
    QStringList lines;
    for (int i = 0; i < res.titles.size(); ++i) {
        lines.append(QStringLiteral("%1. %2").arg(i + 1).arg(res.titles[i]));
    }
    tocEdit_->setPlainText(lines.join(QLatin1Char('\n')));
    matchSummary_->setText(QStringLiteral("Загружено позиций: %1 (%2). Теперь нажмите «Найти в библиотеке» "
                                          "или «Сопоставить с ИИ».")
                               .arg(res.titles.size())
                               .arg(res.source));
}

void OnlineDialog::applyLocalMatch() {
    const QStringList titles = core::parseFlexibleToc(tocEdit_->toPlainText());
    if (titles.isEmpty()) {
        matchSummary_->setText(QStringLiteral("Список пуст — вставьте хотя бы одно название части."));
        return;
    }
    const QString author = seriesAuthorEdit_->text().trimmed();
    const auto rows = core::matchTocToItems(titles, libraryItems_, author);

    std::vector<core::Item> matched;
    QSet<QString> seen;
    for (const auto& cands : rows) {
        for (const core::Item& it : cands) {
            if (!seen.contains(it.uid)) {
                seen.insert(it.uid);
                matched.push_back(it);
                break;
            }
        }
    }
    if (matched.empty()) {
        matchSummary_->setText(QStringLiteral(
            "По точному совпадению папок не нашлось — если названия в библиотеке на английском/ромадзи, "
            "а список на японском, нажмите «Сопоставить с ИИ»."));
        return;
    }

    outcome_.action = OnlineDialogOutcome::Action::LoadBuilder;
    outcome_.title = !seriesTitleEdit_->text().trimmed().isEmpty()
                         ? seriesTitleEdit_->text().trimmed()
                         : titles.first();
    outcome_.author = author;
    outcome_.items = std::move(matched);
    accept();
}

void OnlineDialog::requestAiMatch() {
    const QStringList titles = core::parseFlexibleToc(tocEdit_->toPlainText());
    if (titles.size() < 2) {
        matchSummary_->setText(QStringLiteral("Вставьте хотя бы два названия для сверки с ИИ."));
        return;
    }
    outcome_.action = OnlineDialogOutcome::Action::AiMatch;
    outcome_.title = !seriesTitleEdit_->text().trimmed().isEmpty()
                         ? seriesTitleEdit_->text().trimmed()
                         : titles.first();
    outcome_.author = seriesAuthorEdit_->text().trimmed();
    outcome_.titles = titles;
    outcome_.source = !urlEdit_->text().trimmed().isEmpty()
                          ? urlEdit_->text().trimmed()
                          : QStringLiteral("Вставленный список");
    accept();
}

void OnlineDialog::closeEvent(QCloseEvent* event) {
    if (worker_ != nullptr) {
        worker_->requestInterruption();
        worker_->wait(1500);
    }
    QDialog::closeEvent(event);
}

}  // namespace mma::ui
