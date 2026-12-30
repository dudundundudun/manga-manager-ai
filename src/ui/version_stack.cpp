#include "ui/version_stack.hpp"

#include "core/parser.hpp"
#include "core/planner.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QFrame>
#include <QHBoxLayout>
#include <QHash>
#include <QScrollArea>
#include <QSet>
#include <QVBoxLayout>

#include <algorithm>

namespace mma::ui {

namespace {

QString computeStackGroupKey(const core::Item& it) {
    const QString ct = core::canonicalTitle(it.title);
    if (ct.isEmpty()) {
        return {};
    }
    const QString ak = it.author.isEmpty() ? QStringLiteral("_") : core::canonicalAuthorKey(it.author);
    return QStringLiteral("%1|%2|%3|%4").arg(ak, ct, it.number.trimmed(), it.marker.trimmed());
}

}  // namespace

std::vector<VersionStackGroup> buildVersionStacks(
    const std::vector<core::Item>& items,
    const core::DecisionsMap& decisions,
    const QMap<QString, core::WorkMeta>* metaMap,
    const QMap<QString, core::ScanQualityReport>* qualityMap) {
    QMap<QString, std::vector<core::Item>> buckets;
    QStringList bucketOrder;

    for (const core::Item& it : items) {
        if (decisions.value({QStringLiteral("split"), it.uid}).toBool(false)) {
            continue;
        }
        const QString gk = computeStackGroupKey(it);
        if (gk.isEmpty()) {
            continue;
        }
        if (decisions.value({QStringLiteral("split_stack"), gk}).toBool(false)) {
            continue;
        }
        if (!buckets.contains(gk)) {
            bucketOrder.append(gk);
        }
        buckets[gk].push_back(it);
    }

    std::vector<VersionStackGroup> stacks;
    for (const QString& gk : bucketOrder) {
        const auto& members = buckets[gk];
        if (members.size() < 2) {
            continue;
        }

        core::VersionRankingOptions opts;
        opts.metaMap = metaMap;
        opts.qualityMap = qualityMap;
        opts.decisions = &decisions;
        opts.groupKey = gk;
        opts.computeQualityIfMissing = false;

        core::VersionRankingResult ranking = core::rankBestVersion(members, opts);

        VersionStackGroup g;
        g.groupKey = gk;
        g.versions = members;
        g.ranking = std::move(ranking);
        g.isPinned = g.ranking.manualOverride;

        // Resolve representative item (recommendedUid from ranking)
        g.representative = members.front();
        for (const core::Item& m : members) {
            if (m.uid == g.ranking.recommendedUid) {
                g.representative = m;
                break;
            }
        }

        g.displayTitle = !g.representative.title.isEmpty()
                             ? g.representative.title
                             : core::winFileName(g.representative.path);
        if (!g.representative.number.isEmpty() && !g.displayTitle.contains(g.representative.number)) {
            g.displayTitle += QStringLiteral(" · %1").arg(g.representative.number);
        }

        QSet<QString> langs;
        for (const core::Item& m : members) {
            if (!m.lang.trimmed().isEmpty()) {
                langs.insert(m.lang.trimmed().toUpper());
            }
        }
        g.languages = langs.values();
        g.languages.sort(Qt::CaseInsensitive);

        stacks.push_back(std::move(g));
    }

    return stacks;
}

VersionStackDialog::VersionStackDialog(const VersionStackGroup& group, QWidget* parent)
    : QDialog(parent), group_(group) {
    setWindowTitle(QStringLiteral("Стек версий — %1").arg(group_.displayTitle));
    resize(820, 560);
    setMinimumSize(680, 440);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(12);

    const QString langSummary =
        group_.languages.isEmpty() ? QStringLiteral("Язык не указан") : group_.languages.join(QStringLiteral(" · "));
    layout->addWidget(makeLabel(
        QStringLiteral("%1   ·   %2 верс. (%3)")
            .arg(group_.displayTitle)
            .arg(group_.versions.size())
            .arg(langSummary),
        QStringLiteral("headline"), true, this));

    if (!group_.ranking.summary.isEmpty()) {
        layout->addWidget(makeLabel(group_.ranking.summary, QStringLiteral("muted"), true, this));
    }

    QHash<QString, core::Item> byUid;
    for (const core::Item& it : group_.versions) {
        byUid.insert(it.uid, it);
    }

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* container = new QWidget(scroll);
    auto* listLayout = new QVBoxLayout(container);
    listLayout->setContentsMargins(0, 0, 0, 0);
    listLayout->setSpacing(10);

    for (const core::RankedVersion& rv : group_.ranking.versions) {
        const auto itFound = byUid.constFind(rv.uid);
        if (itFound == byUid.constEnd()) continue;
        const core::Item& item = itFound.value();

        auto* card = new QFrame(container);
        card->setObjectName(QStringLiteral("card"));
        auto* cl = new QHBoxLayout(card);
        cl->setContentsMargins(14, 12, 14, 12);
        cl->setSpacing(14);

        // Cover thumbnail
        auto* coverLbl = new QLabel(card);
        coverLbl->setFixedSize(74, 100);
        coverLbl->setAlignment(Qt::AlignCenter);
        coverLbl->setStyleSheet(QStringLiteral("background: #0d0f15; border-radius: 6px;"));
        const QPixmap pix = loadCoverPixmap(item, 74, 100);
        if (!pix.isNull()) {
            coverLbl->setPixmap(pix);
        } else {
            coverLbl->setText(QStringLiteral("Нет\nобложки"));
        }
        cl->addWidget(coverLbl);

        // Metadata, comparison metrics & C10 reasons
        auto* infoL = new QVBoxLayout();
        infoL->setSpacing(4);

        auto* topLine = new QHBoxLayout();
        topLine->setSpacing(8);
        auto* nameLbl = makeLabel(core::winFileName(item.path), QStringLiteral("section"), true, card);
        topLine->addWidget(nameLbl, 1);

        QString badgeText;
        QString badgeRole = QStringLiteral("tag");
        if (rv.isManualChoice) {
            badgeText = QStringLiteral("★ Закреплено вручную");
            badgeRole = QStringLiteral("good");
        } else if (rv.isRecommended) {
            badgeText = QStringLiteral("✓ Лучшая версия");
            badgeRole = QStringLiteral("good");
        }
        auto* badgeLbl = makeLabel(badgeText, badgeRole, false, card);
        badgeLbl->setVisible(!badgeText.isEmpty());
        topLine->addWidget(badgeLbl);
        infoL->addLayout(topLine);

        QStringList qualParts;
        qualParts.append(rv.lang.isEmpty() ? QStringLiteral("Язык: —") : QStringLiteral("Язык: %1").arg(rv.lang));
        qualParts.append(QStringLiteral("%1 стр.").arg(rv.pageCount));
        qualParts.append(core::humanSize(item.totalSize()));
        if (rv.medianShortSide > 0) {
            qualParts.append(QStringLiteral("разрешение ~%1px").arg(rv.medianShortSide));
        }
        if (rv.isDigital) qualParts.append(QStringLiteral("Digital"));
        if (rv.isScan) qualParts.append(QStringLiteral("Скан"));
        if (rv.isDecensored) qualParts.append(QStringLiteral("Decensored"));
        if (rv.isMtl) qualParts.append(QStringLiteral("MTL"));
        qualParts.append(QStringLiteral("оценка %1").arg(rv.score));

        auto* qualityLbl = makeLabel(qualParts.join(QStringLiteral("  ·  ")), QStringLiteral("muted"), true, card);
        infoL->addWidget(qualityLbl);

        const QString reasonsText = rv.reasons.isEmpty()
                                        ? QStringLiteral("Стандартная версия без дополнительных отличий")
                                        : (QStringLiteral("Причины: ") + rv.reasons.join(QStringLiteral("; ")));
        auto* reasonsLbl = makeLabel(reasonsText, QStringLiteral("tiny"), true, card);
        infoL->addWidget(reasonsLbl);

        auto* rowBtns = new QHBoxLayout();
        rowBtns->setSpacing(8);
        auto* openBtn = makeButton(
            QStringLiteral("Открыть"),
            [this, item]() {
                action_ = Action::OpenEdition;
                chosenEdition_ = item;
                accept();
            },
            QStringLiteral("eye"), QStringLiteral("primary"),
            QStringLiteral("Открыть именно это издание в читалке"), card);

        auto* pinBtn = makeButton(
            rv.isManualChoice ? QStringLiteral("Закреплено") : QStringLiteral("Закрепить как лучшую"),
            [this, item]() {
                action_ = Action::PinEdition;
                chosenEdition_ = item;
                accept();
            },
            QStringLiteral("check"), QStringLiteral("flat"),
            QStringLiteral("Закрепить это издание основным в стеке (перекрывает автооценку)"), card);
        pinBtn->setEnabled(!rv.isManualChoice);

        rowBtns->addWidget(openBtn);
        rowBtns->addWidget(pinBtn);
        rowBtns->addStretch(1);
        infoL->addLayout(rowBtns);

        cl->addLayout(infoL, 1);
        listLayout->addWidget(card);

        rows_.push_back(EditionRowWidgets{rv.uid, badgeLbl, qualityLbl, reasonsLbl, openBtn, pinBtn});
    }

    listLayout->addStretch(1);
    scroll->setWidget(container);
    layout->addWidget(scroll, 1);

    auto* bottomRow = new QHBoxLayout();
    bottomRow->setSpacing(8);
    expandBtn_ = makeButton(
        QStringLiteral("Раскрыть в сетке"),
        [this]() {
            action_ = Action::ExpandInGrid;
            accept();
        },
        {}, QStringLiteral("flat"),
        QStringLiteral("Временно показать все версии отдельными карточками в сетке"), this);
    splitBtn_ = makeButton(
        QStringLiteral("Разделить группу"),
        [this]() {
            action_ = Action::SplitGroup;
            accept();
        },
        QStringLiteral("close"), QStringLiteral("flat"),
        QStringLiteral("Больше не объединять эти издания в один стек"), this);
    closeBtn_ = makeButton(QStringLiteral("Закрыть"), [this]() { reject(); }, {}, QStringLiteral("flat"), {}, this);

    bottomRow->addWidget(expandBtn_);
    bottomRow->addWidget(splitBtn_);
    bottomRow->addStretch(1);
    bottomRow->addWidget(closeBtn_);
    layout->addLayout(bottomRow);
}

}  // namespace mma::ui
