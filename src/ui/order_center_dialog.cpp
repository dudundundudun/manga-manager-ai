#include "ui/order_center_dialog.hpp"

#include "core/planner.hpp"
#include "core/search.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QAbstractItemView>
#include <QHBoxLayout>
#include <QSet>
#include <QVBoxLayout>

namespace mma::ui {

namespace {

constexpr int kEntryKindRole = Qt::UserRole;
constexpr int kEntryIndexRole = Qt::UserRole + 1;

constexpr int kKindDupAuthor = 1;
constexpr int kKindJpAuthor = 2;
constexpr int kKindSuggestion = 3;
constexpr int kKindInfoOnly = 0;

}  // namespace

OrderCenterSummary buildOrderCenterSummary(const std::vector<core::Item>& items,
                                           const core::DecisionsMap& decisions,
                                           const QMap<QString, core::WorkMeta>& workMeta,
                                           core::Store* store) {
    OrderCenterSummary out;
    const QMap<QString, QString> dispMap = core::buildAuthorDisplayMap(items);

    out.duplicateAuthors = core::findDuplicateAuthorCandidates(items, &dispMap);
    out.jpLatinAuthors = core::suggestJpLatinAuthorPairs(items, workMeta, &dispMap);
    out.authorSuggestions = core::suggestAuthorsFromLibrary(items, &dispMap);

    QSet<QString> suggestedUids;
    for (const auto& s : out.authorSuggestions) {
        suggestedUids.insert(s.item.uid);
    }

    for (const core::Item& it : items) {
        if (it.author.trimmed().isEmpty() && !suggestedUids.contains(it.uid)) {
            out.unassignedNoSuggestion.push_back(it);
        }
        const auto mIt = workMeta.constFind(it.uid);
        const core::WorkMeta* metaPtr = (mIt != workMeta.constEnd()) ? &mIt.value() : nullptr;
        if (core::itemTags(it, metaPtr).isEmpty()) {
            out.untaggedItems.push_back(it);
        }
    }

    core::ExactCopyHashCache hashCache;
    if (store != nullptr && !store->isClosed()) {
        hashCache.loadFromStore(*store);
    }
    core::ExactCopyOptions copyOpts;
    copyOpts.cache = &hashCache;
    out.exactCopies = core::findExactCopies(items, copyOpts);
    if (store != nullptr && !store->isClosed() && out.exactCopies.hashedPages > 0) {
        hashCache.saveToStore(*store);
    }

    out.versionStacks = buildVersionStacks(items, decisions, &workMeta);
    return out;
}

QString OrderCenterPlan::previewText() const {
    if (actionableCount() == 0) {
        return QStringLiteral("Отметьте галочками нужные исправления выше — здесь появится список изменений до подтверждения.");
    }
    QStringList lines;
    lines.append(QStringLiteral("Будут применены правки в базе данных (файлы на диске не удаляются, всё можно отменить):"));
    for (const auto& dup : mergesToApply) {
        lines.append(QStringLiteral("  • Объединить авторов: «%1» + «%2» → «%3»  (%4)")
                         .arg(dup.nameA, dup.nameB, dup.suggestedName, dup.reason));
    }
    for (const auto& jp : jpMergesToApply) {
        lines.append(QStringLiteral("  • Связать JP↔латиницу: «%1» + «%2» → «%3»  (%4)")
                         .arg(jp.jpName, jp.latinName, jp.suggestedTarget, jp.reason));
    }
    for (const auto& s : suggestionsToApply) {
        lines.append(QStringLiteral("  • Назначить автора «%1» для «%2»  (%3)")
                         .arg(s.authorName, core::winFileName(s.item.path), s.reason));
    }
    return lines.join(QLatin1Char('\n'));
}

OrderCenterDialog::OrderCenterDialog(const OrderCenterSummary& summary, QWidget* parent)
    : QDialog(parent), summary_(summary) {
    setWindowTitle(QStringLiteral("Центр порядка"));
    resize(880, 660);
    setMinimumSize(720, 520);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(10);

    layout->addWidget(makeLabel(
        QStringLiteral("Навести порядок · %1").arg(summary_.totalCount()),
        QStringLiteral("headline"), false, this));
    layout->addWidget(makeLabel(
        QStringLiteral("Проверьте найденные пункты, отметьте галочками нужные правки и просмотрите итог ниже. "
                       "Никакие файлы на диске здесь не удаляются; все правки можно отменить одной кнопкой."),
        QStringLiteral("muted"), true, this));

    tabs_ = new QTabWidget(this);

    // --- Tab 1: Similar authors (C01 + C08) ---
    auto* tabAuthors = new QWidget(tabs_);
    auto* tabAuthorsL = new QVBoxLayout(tabAuthors);
    tabAuthorsL->setContentsMargins(10, 10, 10, 10);
    authorsList_ = new QListWidget(tabAuthors);
    authorsList_->setSelectionMode(QAbstractItemView::NoSelection);
    for (int i = 0; i < static_cast<int>(summary_.duplicateAuthors.size()); ++i) {
        const auto& d = summary_.duplicateAuthors[static_cast<std::size_t>(i)];
        auto* li = new QListWidgetItem(
            QStringLiteral("«%1» + «%2»  →  «%3»   ·   Причина: %4")
                .arg(d.nameA, d.nameB, d.suggestedName, d.reason));
        li->setFlags(li->flags() | Qt::ItemIsUserCheckable);
        li->setCheckState(Qt::Unchecked);
        li->setData(kEntryKindRole, kKindDupAuthor);
        li->setData(kEntryIndexRole, i);
        authorsList_->addItem(li);
    }
    for (int i = 0; i < static_cast<int>(summary_.jpLatinAuthors.size()); ++i) {
        const auto& jp = summary_.jpLatinAuthors[static_cast<std::size_t>(i)];
        auto* li = new QListWidgetItem(
            QStringLiteral("[JP↔Lat] «%1» + «%2»  →  «%3»   ·   Причина: %4")
                .arg(jp.jpName, jp.latinName, jp.suggestedTarget, jp.reason));
        li->setFlags(li->flags() | Qt::ItemIsUserCheckable);
        li->setCheckState(Qt::Unchecked);
        li->setData(kEntryKindRole, kKindJpAuthor);
        li->setData(kEntryIndexRole, i);
        authorsList_->addItem(li);
    }
    if (authorsList_->count() == 0) {
        authorsList_->addItem(QStringLiteral("Похожих имён авторов не найдено."));
    }
    tabAuthorsL->addWidget(authorsList_, 1);
    tabs_->addTab(tabAuthors, QStringLiteral("Похожие авторы (%1)").arg(summary_.similarAuthorsCount()));

    // --- Tab 2: Works without author ---
    auto* tabUnassigned = new QWidget(tabs_);
    auto* tabUnassignedL = new QVBoxLayout(tabUnassigned);
    tabUnassignedL->setContentsMargins(10, 10, 10, 10);
    unassignedList_ = new QListWidget(tabUnassigned);
    unassignedList_->setSelectionMode(QAbstractItemView::NoSelection);
    for (int i = 0; i < static_cast<int>(summary_.authorSuggestions.size()); ++i) {
        const auto& s = summary_.authorSuggestions[static_cast<std::size_t>(i)];
        auto* li = new QListWidgetItem(
            QStringLiteral("%1  →  «%2»   ·   Причина: %3")
                .arg(core::winFileName(s.item.path), s.authorName, s.reason));
        li->setFlags(li->flags() | Qt::ItemIsUserCheckable);
        li->setCheckState(Qt::Unchecked);
        li->setData(kEntryKindRole, kKindSuggestion);
        li->setData(kEntryIndexRole, i);
        unassignedList_->addItem(li);
    }
    for (const core::Item& it : summary_.unassignedNoSuggestion) {
        auto* li = new QListWidgetItem(
            QStringLiteral("%1   ·   Причина: автор не указан (требуется ручное назначение)")
                .arg(core::winFileName(it.path)));
        li->setData(kEntryKindRole, kKindInfoOnly);
        unassignedList_->addItem(li);
    }
    if (unassignedList_->count() == 0) {
        unassignedList_->addItem(QStringLiteral("У всех работ указан автор."));
    }
    tabUnassignedL->addWidget(unassignedList_, 1);
    tabs_->addTab(tabUnassigned, QStringLiteral("Без автора (%1)").arg(summary_.unassignedCount()));

    // --- Tab 3: Exact copies (C07 report + separate E10 «В Корзину…» command) ---
    auto* tabCopies = new QWidget(tabs_);
    auto* tabCopiesL = new QVBoxLayout(tabCopies);
    tabCopiesL->setContentsMargins(10, 10, 10, 10);
    tabCopiesL->addWidget(makeLabel(
        QStringLiteral("Очистка копий выполняется только отдельной кнопкой «В Корзину…» с повторной "
                       "побайтовой проверкой перед действием. Потенциально освобождаемое место "
                       "(без сохраняемой копии и жёстких ссылок): %1.")
            .arg(core::humanSize(summary_.exactCopies.totalReclaimableBytes)),
        QStringLiteral("warning"), true, tabCopies));
    copiesList_ = new QListWidget(tabCopies);
    for (int i = 0; i < static_cast<int>(summary_.exactCopies.groups.size()); ++i) {
        const auto& grp = summary_.exactCopies.groups[static_cast<std::size_t>(i)];
        QStringList names;
        for (const auto& e : grp.entries) {
            names.append(core::winFileName(e.path) + (e.isKeeper ? QStringLiteral(" [оставить]") : QString()));
        }
        auto* li = new QListWidgetItem(
            QStringLiteral("%1  (%2 шт., освободится %3)   ·   %4")
                .arg(core::exactCopyKindLabel(grp.kind))
                .arg(grp.entries.size())
                .arg(core::humanSize(grp.reclaimableBytes), names.join(QStringLiteral("  |  "))));
        li->setData(Qt::UserRole, i);
        copiesList_->addItem(li);
    }
    if (copiesList_->count() == 0) {
        auto* emptyLi = new QListWidgetItem(QStringLiteral("Точных копий страниц не найдено."));
        emptyLi->setData(Qt::UserRole, -1);
        copiesList_->addItem(emptyLi);
    } else {
        copiesList_->setCurrentRow(0);
    }
    tabCopiesL->addWidget(copiesList_, 1);

    trashCopiesBtn_ = makeButton(
        QStringLiteral("В Корзину…"),
        [this]() {
            const auto req = selectedCopyCleanupRequest();
            if (!req.has_value()) {
                return;
            }
            const int grpIdx = copiesList_->currentItem()
                                   ? copiesList_->currentItem()->data(Qt::UserRole).toInt()
                                   : -1;
            const core::ExactCopyGroup* hint =
                (grpIdx >= 0 && static_cast<std::size_t>(grpIdx) < summary_.exactCopies.groups.size())
                    ? &summary_.exactCopies.groups[static_cast<std::size_t>(grpIdx)]
                    : nullptr;
            DuplicateCleanupConfirmDialog confirmDlg(*req, hint, this);
            if (confirmDlg.exec() == QDialog::Accepted && confirmDlg.wasConfirmed()) {
                requestedCopyCleanup_ = *req;
                accept();
            }
        },
        QStringLiteral("trash"), QStringLiteral("flat"),
        QStringLiteral("Переместить выбранные подтверждённые копии в Корзину Windows (без окончательного удаления)"),
        tabCopies);
    trashCopiesBtn_->setEnabled(!summary_.exactCopies.groups.empty());
    tabCopiesL->addWidget(trashCopiesBtn_, 0, Qt::AlignLeft);
    tabs_->addTab(tabCopies, QStringLiteral("Точные копии (%1)").arg(summary_.exactCopiesCount()));

    // --- Tab 4: Similar versions (D12 stacks) ---
    auto* tabVersions = new QWidget(tabs_);
    auto* tabVersionsL = new QVBoxLayout(tabVersions);
    tabVersionsL->setContentsMargins(10, 10, 10, 10);
    versionsList_ = new QListWidget(tabVersions);
    for (int i = 0; i < static_cast<int>(summary_.versionStacks.size()); ++i) {
        const auto& st = summary_.versionStacks[static_cast<std::size_t>(i)];
        const QString langs = st.languages.isEmpty() ? QStringLiteral("—") : st.languages.join(QStringLiteral("/"));
        auto* li = new QListWidgetItem(
            QStringLiteral("%1  (%2 верс. · %3)   ·   %4")
                .arg(st.displayTitle)
                .arg(st.versions.size())
                .arg(langs, st.ranking.summary));
        li->setData(Qt::UserRole, st.groupKey);
        versionsList_->addItem(li);
    }
    if (versionsList_->count() == 0) {
        versionsList_->addItem(QStringLiteral("Конкурирующих версий не найдено."));
    }
    tabVersionsL->addWidget(versionsList_, 1);
    auto* openStackBtn = makeButton(
        QStringLiteral("Сравнить выбранные версии…"),
        [this]() {
            if (QListWidgetItem* cur = versionsList_->currentItem()) {
                const QString gk = cur->data(Qt::UserRole).toString();
                if (!gk.isEmpty()) {
                    requestedStackKey_ = gk;
                    accept();
                }
            }
        },
        QStringLiteral("compare"), QStringLiteral("flat"), {}, tabVersions);
    openStackBtn->setEnabled(!summary_.versionStacks.empty());
    tabVersionsL->addWidget(openStackBtn, 0, Qt::AlignLeft);
    tabs_->addTab(tabVersions, QStringLiteral("Похожие версии (%1)").arg(summary_.versionStacksCount()));

    // --- Tab 5: Untagged cards ---
    auto* tabUntagged = new QWidget(tabs_);
    auto* tabUntaggedL = new QVBoxLayout(tabUntagged);
    tabUntaggedL->setContentsMargins(10, 10, 10, 10);
    untaggedList_ = new QListWidget(tabUntagged);
    for (const core::Item& it : summary_.untaggedItems) {
        untaggedList_->addItem(
            QStringLiteral("%1   ·   Автор: %2   ·   Причина: теги не заданы")
                .arg(core::winFileName(it.path),
                     it.author.isEmpty() ? QStringLiteral("Без автора") : it.author));
    }
    if (untaggedList_->count() == 0) {
        untaggedList_->addItem(QStringLiteral("У всех карточек есть теги."));
    }
    tabUntaggedL->addWidget(untaggedList_, 1);
    auto* untaggedBtnRow = new QHBoxLayout();
    untaggedBtnRow->setSpacing(8);
    auto* showUntaggedBtn = makeButton(
        QStringLiteral("Показать «Без тегов» в библиотеке"),
        [this]() {
            requestedFilter_ = QStringLiteral("untagged");
            accept();
        },
        QStringLiteral("filter"), QStringLiteral("flat"), {}, tabUntagged);
    showUntaggedBtn->setEnabled(!summary_.untaggedItems.empty());
    untaggedBtnRow->addWidget(showUntaggedBtn);

    wdTaggerBtn_ = makeButton(
        QStringLiteral("Подобрать локальные теги (WD-Tagger v3)…"),
        [this]() {
            requestedWdTagger_ = true;
            accept();
        },
        QStringLiteral("sparkle"), QStringLiteral("flat"),
        QStringLiteral("Запустить локальный WD-Tagger v3 без сети с предпросмотром уверенности и источника"),
        tabUntagged);
    wdTaggerBtn_->setEnabled(!summary_.untaggedItems.empty());
    untaggedBtnRow->addWidget(wdTaggerBtn_);
    untaggedBtnRow->addStretch(1);
    tabUntaggedL->addLayout(untaggedBtnRow);
    tabs_->addTab(tabUntagged, QStringLiteral("Без тегов (%1)").arg(summary_.untaggedCount()));

    layout->addWidget(tabs_, 1);

    // --- Live Preview before confirmation ---
    layout->addWidget(makeLabel(QStringLiteral("Предпросмотр выбранных правок"), QStringLiteral("section"), false, this));
    previewEdit_ = new QPlainTextEdit(this);
    previewEdit_->setReadOnly(true);
    previewEdit_->setFixedHeight(110);
    layout->addWidget(previewEdit_);

    // --- Bottom action buttons ---
    auto* btns = new QHBoxLayout();
    btns->setSpacing(10);
    btns->addStretch(1);
    cancelBtn_ = makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, QStringLiteral("flat"), {}, this);
    applyBtn_ = makeButton(
        QStringLiteral("Подтвердить и применить"),
        [this]() {
            if (currentPlan().actionableCount() > 0) {
                applied_ = true;
                accept();
            }
        },
        QStringLiteral("check"), QStringLiteral("primary"), {}, this);
    applyBtn_->setEnabled(false);
    btns->addWidget(cancelBtn_);
    btns->addWidget(applyBtn_);
    layout->addLayout(btns);

    connect(authorsList_, &QListWidget::itemChanged, this, [this](QListWidgetItem*) { refreshPreview(); });
    connect(unassignedList_, &QListWidget::itemChanged, this, [this](QListWidgetItem*) { refreshPreview(); });

    refreshPreview();
}

OrderCenterPlan OrderCenterDialog::currentPlan() const {
    OrderCenterPlan plan;
    for (int i = 0; i < authorsList_->count(); ++i) {
        QListWidgetItem* li = authorsList_->item(i);
        if (li->checkState() != Qt::Checked) continue;
        const int kind = li->data(kEntryKindRole).toInt();
        const int idx = li->data(kEntryIndexRole).toInt();
        if (kind == kKindDupAuthor && idx >= 0 && static_cast<std::size_t>(idx) < summary_.duplicateAuthors.size()) {
            plan.mergesToApply.push_back(summary_.duplicateAuthors[static_cast<std::size_t>(idx)]);
        } else if (kind == kKindJpAuthor && idx >= 0 &&
                   static_cast<std::size_t>(idx) < summary_.jpLatinAuthors.size()) {
            plan.jpMergesToApply.push_back(summary_.jpLatinAuthors[static_cast<std::size_t>(idx)]);
        }
    }
    for (int i = 0; i < unassignedList_->count(); ++i) {
        QListWidgetItem* li = unassignedList_->item(i);
        if (li->checkState() != Qt::Checked) continue;
        const int kind = li->data(kEntryKindRole).toInt();
        const int idx = li->data(kEntryIndexRole).toInt();
        if (kind == kKindSuggestion && idx >= 0 &&
            static_cast<std::size_t>(idx) < summary_.authorSuggestions.size()) {
            plan.suggestionsToApply.push_back(summary_.authorSuggestions[static_cast<std::size_t>(idx)]);
        }
    }
    return plan;
}

void OrderCenterDialog::refreshPreview() {
    const OrderCenterPlan plan = currentPlan();
    previewEdit_->setPlainText(plan.previewText());
    const int n = plan.actionableCount();
    applyBtn_->setEnabled(n > 0);
    applyBtn_->setText(n > 0 ? QStringLiteral("Подтвердить и применить (%1)").arg(n)
                             : QStringLiteral("Подтвердить и применить"));
}

std::optional<core::DuplicateCleanupRequest> OrderCenterDialog::selectedCopyCleanupRequest() const {
    if (copiesList_ == nullptr || copiesList_->currentItem() == nullptr) {
        return std::nullopt;
    }
    const int idx = copiesList_->currentItem()->data(Qt::UserRole).toInt();
    if (idx < 0 || static_cast<std::size_t>(idx) >= summary_.exactCopies.groups.size()) {
        return std::nullopt;
    }
    return core::buildCleanupRequestFromGroup(summary_.exactCopies.groups[static_cast<std::size_t>(idx)]);
}

DuplicateCleanupConfirmDialog::DuplicateCleanupConfirmDialog(const core::DuplicateCleanupRequest& request,
                                                             const core::ExactCopyGroup* groupHint,
                                                             QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("Переместить подтверждённые копии в Корзину"));
    setMinimumWidth(640);
    resize(720, 440);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(10);

    layout->addWidget(makeLabel(QStringLiteral("Отправить копии в Корзину Windows?"),
                                QStringLiteral("headline"), true, this));

    keeperLabel_ = makeLabel(
        QStringLiteral("Сохраняемый экземпляр (останется на диске):\n%1").arg(request.keeperPath),
        QStringLiteral("section"), true, this);
    layout->addWidget(keeperLabel_);

    QStringList lines;
    lines.append(QStringLiteral("К перемещению в Корзину (%1 шт.):").arg(request.targetPaths.size()));
    for (const QString& p : request.targetPaths) {
        lines.append(QStringLiteral("  • %1").arg(p));
    }
    if (groupHint != nullptr) {
        lines.append(QString());
        lines.append(QStringLiteral("Категория: %1   ·   Освободится: %2")
                         .arg(core::exactCopyKindLabel(groupHint->kind),
                              core::humanSize(groupHint->reclaimableBytes)));
        if (groupHint->xmlDiffers || groupHint->attachmentsDiffer) {
            lines.append(QStringLiteral(
                "Внимание: обнаружены отличия в ComicInfo.xml или вложениях — такие копии будут "
                "дополнительно защищены при проверке перед удалением."));
        }
    }

    targetsEdit_ = new QPlainTextEdit(this);
    targetsEdit_->setReadOnly(true);
    targetsEdit_->setPlainText(lines.join(QLatin1Char('\n')));
    layout->addWidget(targetsEdit_, 1);

    layout->addWidget(makeLabel(
        QStringLiteral("Непосредственно перед переносом программа повторно сверит состав, ссылки и все байты. "
                       "Постоянное удаление отключено — используется только Корзина Windows."),
        QStringLiteral("muted"), true, this));

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    cancelBtn_ = makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, QStringLiteral("flat"), {}, this);
    trashBtn_ = makeButton(
        QStringLiteral("В Корзину"),
        [this]() {
            confirmed_ = true;
            accept();
        },
        QStringLiteral("trash"), QStringLiteral("primary"), {}, this);
    cancelBtn_->setDefault(true);
    btns->addWidget(cancelBtn_);
    btns->addWidget(trashBtn_);
    layout->addLayout(btns);
}

}  // namespace mma::ui
