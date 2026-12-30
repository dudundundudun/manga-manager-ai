#include "ui/builder_view.hpp"

#include "core/diagnostics.hpp"
#include "core/parser.hpp"
#include "core/visual_similarity.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"
#include "ui/viewer.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QDir>
#include <QFont>
#include <QHBoxLayout>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QScrollArea>
#include <QSize>
#include <QSizePolicy>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace mma::ui {

namespace {

constexpr int kRowH = 78;
constexpr int kThumbW = 46;
constexpr int kThumbH = 62;

constexpr int kRoleUid = Qt::UserRole;
constexpr int kRoleIndex = Qt::UserRole + 1;
constexpr int kRoleRange = Qt::UserRole + 2;
constexpr int kRoleAltCount = Qt::UserRole + 3;

class ChapterRowDelegate final : public QStyledItemDelegate {
public:
    explicit ChapterRowDelegate(const ChapterListWidget* list, QObject* parent = nullptr)
        : QStyledItemDelegate(parent), list_(list) {}

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override {
        return QSize(320, kRowH);
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        if (list_ == nullptr || list_->itemLookup() == nullptr) {
            return;
        }
        const QString uid = index.data(kRoleUid).toString();
        const auto it = list_->itemLookup()->constFind(uid);
        if (it == list_->itemLookup()->constEnd()) {
            return;
        }
        const core::Item& item = it.value();
        const int pos = std::max(1, index.data(kRoleIndex).toInt());
        const QString pageRange = index.data(kRoleRange).toString();
        const int altCount = index.data(kRoleAltCount).toInt();

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

        const QRect rect = option.rect.adjusted(4, 3, -4, -3);
        const bool selected = (option.state & QStyle::State_Selected) != 0;
        const bool hover = (option.state & QStyle::State_MouseOver) != 0;

        const QColor bg(selected ? QStringLiteral("#24203b")
                                 : (hover ? QString::fromUtf8(kColorCardHover) : QString::fromUtf8(kColorCard)));
        const QColor borderCol(selected ? QString::fromUtf8(kColorPurple)
                                        : (hover ? QStringLiteral("#3a425c") : QString::fromUtf8(kColorBorder)));
        painter->setBrush(bg);
        painter->setPen(QPen(borderCol, selected ? 1.4 : 1.0));
        painter->drawRoundedRect(rect, 10, 10);

        // Position badge
        const QRect numRect(rect.left() + 12, rect.center().y() - 14, 32, 28);
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(selected ? QStringLiteral("#2c2444") : QStringLiteral("#202534")));
        painter->drawRoundedRect(numRect, 7, 7);
        QFont nf(QStringLiteral("Segoe UI"));
        nf.setPixelSize(13);
        nf.setWeight(QFont::Bold);
        painter->setFont(nf);
        painter->setPen(QColor(selected ? QStringLiteral("#d9ccff") : QString::fromUtf8(kColorMuted)));
        painter->drawText(numRect, Qt::AlignCenter, QStringLiteral("%1").arg(pos, 2, 10, QLatin1Char('0')));

        // Cover thumbnail
        const QRect thumbRect(numRect.right() + 12, rect.top() + 5, kThumbW, kThumbH);
        QPainterPath clip;
        clip.addRoundedRect(thumbRect, 6, 6);
        painter->save();
        painter->setClipPath(clip);
        painter->fillRect(thumbRect, QColor(QStringLiteral("#0d0f15")));
        const QPixmap pix = loadCoverPixmap(item, kThumbW, kThumbH);
        if (!pix.isNull()) {
            const int x = thumbRect.left() + (thumbRect.width() - pix.width()) / 2;
            const int y = thumbRect.top() + (thumbRect.height() - pix.height()) / 2;
            painter->drawPixmap(x, y, pix);
        }
        painter->restore();

        // Right-side page range & language
        constexpr int kRightW = 148;
        const QRect rangeRect(rect.right() - kRightW - 12, rect.top() + 14, kRightW, 22);
        QFont rf(QStringLiteral("Segoe UI"));
        rf.setPixelSize(12);
        rf.setWeight(QFont::DemiBold);
        painter->setFont(rf);
        painter->setPen(QColor(QString::fromUtf8(kColorMint)));
        painter->drawText(rangeRect, Qt::AlignRight | Qt::AlignVCenter, pageRange);

        const QRect pagesRect(rect.right() - kRightW - 12, rect.top() + 38, kRightW, 20);
        QFont pf(QStringLiteral("Segoe UI"));
        pf.setPixelSize(11);
        painter->setFont(pf);
        painter->setPen(QColor(QString::fromUtf8(kColorMuted)));
        const QString langPrefix = item.lang.isEmpty() ? QString() : (item.lang + QStringLiteral("  ·  "));
        const QString altSuffix =
            (altCount > 1) ? QStringLiteral("  ·  %1 верс.").arg(altCount) : QString();
        painter->drawText(pagesRect, Qt::AlignRight | Qt::AlignVCenter,
                          QStringLiteral("%1%2 стр.%3").arg(langPrefix).arg(item.pages.size()).arg(altSuffix));

        // Chapter name & subtitle
        const int textLeft = thumbRect.right() + 14;
        const int textW = std::max(80, rangeRect.left() - textLeft - 12);
        QFont tf(QStringLiteral("Segoe UI"));
        tf.setPixelSize(14);
        tf.setWeight(QFont::DemiBold);
        painter->setFont(tf);
        painter->setPen(QColor(QString::fromUtf8(kColorText)));
        const QString name = core::winFileName(item.path);
        const QRect nameRect(textLeft, rect.top() + 13, textW, 24);
        painter->drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter,
                          painter->fontMetrics().elidedText(name, Qt::ElideMiddle, textW));

        const QRect subRect(textLeft, rect.top() + 39, textW, 20);
        painter->setFont(pf);
        painter->setPen(QColor(QString::fromUtf8(item.offline ? kColorGold : kColorMuted)));
        const QString sub = item.offline
                                ? QStringLiteral("Источник недоступен")
                                : QStringLiteral("%1   ·   %2%3")
                                      .arg(item.author.isEmpty() ? QStringLiteral("Без автора") : item.author,
                                           core::humanSize(item.totalSize()),
                                           item.isArchive ? QStringLiteral("   ·   Архив") : QString());
        painter->drawText(subRect, Qt::AlignLeft | Qt::AlignVCenter,
                          painter->fontMetrics().elidedText(sub, Qt::ElideRight, textW));

        painter->restore();
    }

private:
    const ChapterListWidget* list_ = nullptr;
};

}  // namespace

// --- ChapterListWidget ---

ChapterListWidget::ChapterListWidget(QWidget* parent) : QListWidget(parent) {
    setObjectName(QStringLiteral("clean"));
    setDragEnabled(true);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    setDragDropMode(QAbstractItemView::InternalMove);
    setDefaultDropAction(Qt::MoveAction);
    setSelectionMode(QAbstractItemView::SingleSelection);
    setItemDelegate(new ChapterRowDelegate(this, this));
    setMouseTracking(true);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
}

void ChapterListWidget::dragEnterEvent(QDragEnterEvent* event) {
    if (event != nullptr && event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
        return;
    }
    QListWidget::dragEnterEvent(event);
}

void ChapterListWidget::dragMoveEvent(QDragMoveEvent* event) {
    if (event != nullptr && event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
        return;
    }
    QListWidget::dragMoveEvent(event);
}

void ChapterListWidget::dropEvent(QDropEvent* event) {
    if (event != nullptr && event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
        QStringList paths;
        for (const QUrl& u : event->mimeData()->urls()) {
            if (u.isLocalFile()) {
                paths.append(u.toLocalFile());
            }
        }
        if (!paths.isEmpty()) {
            emit externalPathsDropped(paths);
        }
        event->acceptProposedAction();
        return;
    }
    QListWidget::dropEvent(event);
    emit reordered();
}

// --- PickItemsDialog ---

PickItemsDialog::PickItemsDialog(const std::vector<core::Item>& allItems,
                                 const QSet<QString>& alreadyQueuedUids,
                                 QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("Добавить главы в сборку"));
    resize(740, 540);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(12);
    layout->addWidget(makeLabel(QStringLiteral("Добавить папки или архивы"), QStringLiteral("headline"), false, this));

    searchEdit_ = new QLineEdit(this);
    searchEdit_->setPlaceholderText(QStringLiteral("Поиск по автору или названию…"));
    searchEdit_->setClearButtonEnabled(true);
    layout->addWidget(searchEdit_);

    list_ = new QListWidget(this);
    list_->setSelectionMode(QAbstractItemView::NoSelection);

    for (const core::Item& it : allItems) {
        if (!alreadyQueuedUids.contains(it.uid) && !it.offline) {
            available_.push_back(it);
        }
    }
    std::sort(available_.begin(), available_.end(), [](const core::Item& a, const core::Item& b) {
        const QString aa = a.author.isEmpty() ? QStringLiteral("\uffff") : a.author;
        const QString bb = b.author.isEmpty() ? QStringLiteral("\uffff") : b.author;
        const auto na = core::natural(aa);
        const auto nb = core::natural(bb);
        if (na != nb) return na < nb;
        return core::natural(a.path) < core::natural(b.path);
    });

    for (std::size_t i = 0; i < available_.size(); ++i) {
        const core::Item& it = available_[i];
        const QString prefix = it.author.isEmpty() ? QString() : QStringLiteral("[%1] ").arg(it.author);
        auto* cell = new QListWidgetItem(
            QStringLiteral("%1%2   ·   %3 стр.").arg(prefix, core::winFileName(it.path)).arg(it.pages.size()));
        cell->setData(Qt::UserRole, static_cast<int>(i));
        cell->setCheckState(Qt::Unchecked);
        cell->setToolTip(it.path);
        list_->addItem(cell);
    }
    layout->addWidget(list_, 1);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    btns->addWidget(makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, QStringLiteral("flat"), {}, this));
    addBtn_ = makeButton(QStringLiteral("Добавить выбранные"), [this]() { accept(); },
                         QStringLiteral("add"), QStringLiteral("primary"), {}, this);
    addBtn_->setEnabled(false);
    btns->addWidget(addBtn_);
    layout->addLayout(btns);

    connect(searchEdit_, &QLineEdit::textChanged, this, [this](const QString& text) {
        const QString q = core::key(text);
        for (int i = 0; i < list_->count(); ++i) {
            QListWidgetItem* cell = list_->item(i);
            const int idx = cell->data(Qt::UserRole).toInt();
            const core::Item& it = available_[static_cast<std::size_t>(idx)];
            const QString hay = core::key(
                it.author + QLatin1Char(' ') + it.title + QLatin1Char(' ') + core::winFileName(it.path));
            const bool match = q.isEmpty() || hay.contains(q);
            cell->setHidden(!match && cell->checkState() != Qt::Checked);
        }
    });

    connect(list_, &QListWidget::itemChanged, this, [this](QListWidgetItem*) {
        int n = 0;
        for (int i = 0; i < list_->count(); ++i) {
            if (list_->item(i)->checkState() == Qt::Checked) ++n;
        }
        addBtn_->setEnabled(n > 0);
        addBtn_->setText(n > 0 ? QStringLiteral("Добавить (%1)").arg(n) : QStringLiteral("Добавить выбранные"));
    });
}

std::vector<core::Item> PickItemsDialog::selectedItems() const {
    std::vector<core::Item> out;
    for (int i = 0; i < list_->count(); ++i) {
        if (list_->item(i)->checkState() == Qt::Checked) {
            const int idx = list_->item(i)->data(Qt::UserRole).toInt();
            if (idx >= 0 && static_cast<std::size_t>(idx) < available_.size()) {
                out.push_back(available_[static_cast<std::size_t>(idx)]);
            }
        }
    }
    return out;
}

// --- VersionPickerDialog ---

VersionPickerDialog::VersionPickerDialog(const QString& slotLabel,
                                         const std::vector<core::Item>& options,
                                         const QString& currentUid,
                                         QWidget* parent)
    : QDialog(parent), options_(options) {
    setWindowTitle(QStringLiteral("Выбор версии главы"));
    resize(660, 380);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(12);
    layout->addWidget(makeLabel(QStringLiteral("Издания для: %1").arg(slotLabel),
                                QStringLiteral("headline"), true, this));

    list_ = new QListWidget(this);
    int curRow = 0;
    for (std::size_t i = 0; i < options_.size(); ++i) {
        const core::Item& it = options_[i];
        const QString lang = it.lang.isEmpty() ? QStringLiteral("Без языка") : it.lang;
        const QString mark = (it.uid == currentUid) ? QStringLiteral("  [в очереди]") : QString();
        auto* cell = new QListWidgetItem(
            QStringLiteral("%1  ·  %2 стр.  ·  %3  ·  %4%5")
                .arg(lang)
                .arg(it.pages.size())
                .arg(core::humanSize(it.totalSize()), core::winFileName(it.path), mark));
        cell->setData(Qt::UserRole, static_cast<int>(i));
        cell->setToolTip(it.path);
        list_->addItem(cell);
        if (it.uid == currentUid) {
            curRow = static_cast<int>(i);
        }
    }
    if (!options_.empty()) {
        list_->setCurrentRow(curRow);
    }
    layout->addWidget(list_, 1);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    btns->addWidget(makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, QStringLiteral("flat"), {}, this));
    selectBtn_ = makeButton(QStringLiteral("Выбрать эту версию"), [this]() { accept(); },
                            QStringLiteral("check"), QStringLiteral("primary"), {}, this);
    selectBtn_->setEnabled(!options_.empty());
    btns->addWidget(selectBtn_);
    layout->addLayout(btns);

    connect(list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) { accept(); });
}

std::optional<core::Item> VersionPickerDialog::chosenItem() const {
    const int row = list_ ? list_->currentRow() : -1;
    if (row < 0 || static_cast<std::size_t>(row) >= options_.size()) {
        return std::nullopt;
    }
    return options_[static_cast<std::size_t>(row)];
}

// --- BuildConfirmDialog ---

BuildConfirmDialog::BuildConfirmDialog(const core::JsonObject& plan,
                                       const std::optional<core::JsonObject>& oldActive,
                                       bool dryRunOnly,
                                       QWidget* parent)
    : QDialog(parent) {
    const bool isRestore = !plan.value(QStringLiteral("restore")).toString().isEmpty();
    const bool isPartial = plan.value(QStringLiteral("partial")).toBool(false);
    setWindowTitle(dryRunOnly ? QStringLiteral("Предпросмотр плана сборки")
                              : QStringLiteral("Подтверждение сборки"));
    resize(760, 520);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(10);

    const QString title = plan.value(QStringLiteral("title")).toString();
    const QString dest = core::normalizeWinPath(plan.value(QStringLiteral("dest")).toString());
    const QString archiveExt = plan.value(QStringLiteral("archive")).toString();
    const qint64 reqBytes = core::requiredSpace(plan);
    int pageCount = 0;
    if (const auto* inputs = plan.find(QStringLiteral("inputs")); inputs && inputs->isArray()) {
        for (const auto& entry : inputs->asArray()) {
            if (entry.isObject()) {
                if (const auto* p = entry.asObject().find(QStringLiteral("pages")); p && p->isArray()) {
                    pageCount += static_cast<int>(p->asArray().size());
                }
            }
        }
    }

    const QString headline =
        isRestore ? QStringLiteral("Вернуть предыдущую версию: %1").arg(title)
        : oldActive.has_value() ? QStringLiteral("Обновить сборник: %1").arg(title)
        : isPartial ? QStringLiteral("Собрать неполную серию: %1").arg(title)
                    : QStringLiteral("Собрать сборник: %1").arg(title);
    layout->addWidget(makeLabel(headline, QStringLiteral("headline"), true, this));

    destLabel_ = makeLabel(QStringLiteral("Папка назначения: %1").arg(dest), QStringLiteral("section"), true, this);
    layout->addWidget(destLabel_);

    if (!archiveExt.isEmpty()) {
        if (core::isPlanArchiveOnly(plan)) {
            layout->addWidget(makeLabel(
                QStringLiteral("Режим «Только CBZ»: будет создан один архив %1 без постоянной папки-дубликата.")
                    .arg(core::archivePath(dest, archiveExt)),
                QStringLiteral("muted"), true, this));
        } else {
            layout->addWidget(makeLabel(
                QStringLiteral("Архив рядом: %1").arg(core::archivePath(dest, archiveExt)),
                QStringLiteral("muted"), true, this));
        }
    }

    if (plan.value(QStringLiteral("export_comic_info")).toBool(false)) {
        layout->addWidget(makeLabel(
            QStringLiteral("Метаданные: ComicInfo.xml будет записан в сборку%1 (PageCount: %2).")
                .arg(archiveExt.isEmpty() ? QString() : QStringLiteral(" и внутрь архива"))
                .arg(pageCount),
            QStringLiteral("muted"), true, this));
    }

    // Walk up to existing ancestor so new author subfolder (not yet created on disk) probes free space cleanly
    QString spaceProbe = core::winParentPath(dest);
    if (!QDir(spaceProbe).exists()) {
        const QString targetRoot = plan.value(QStringLiteral("target_root")).toString();
        spaceProbe = !targetRoot.isEmpty() ? targetRoot : spaceProbe;
        while (!spaceProbe.isEmpty() && !QDir(spaceProbe).exists()) {
            const QString up = core::winParentPath(spaceProbe);
            if (up.isEmpty() || up == spaceProbe) break;
            spaceProbe = up;
        }
    }
    const qint64 freeBytes = core::freeDiskSpaceBytes(spaceProbe);

    layout->addWidget(makeLabel(
        QStringLiteral("Страниц: %1   ·   Нужно около %2   /   Свободно %3   ·   Исходные файлы не изменяются.")
            .arg(pageCount)
            .arg(core::humanSize(reqBytes), core::humanSize(freeBytes)),
        QStringLiteral("muted"), true, this));

    if (oldActive.has_value() && !dryRunOnly) {
        const QString prevArc = oldActive->value(QStringLiteral("archive")).toString().toUpper();
        layout->addWidget(makeLabel(
            QStringLiteral("Прошлая версия • %1   /   Архив • %2\n"
                           "Предыдущая папка и её архив останутся в резерве.")
                .arg(oldActive->value(QStringLiteral("coverage")).toString(),
                     prevArc.isEmpty() ? QStringLiteral("нет") : prevArc),
            QStringLiteral("warning"), true, this));
    }

    if (dryRunOnly) {
        layout->addWidget(makeLabel(
            QStringLiteral("Режим предварительного просмотра: план полностью проверен, "
                           "но запись файлов на диск отключена."),
            QStringLiteral("warning"), true, this));
    }

    QStringList lines;
    QStringList pageLines;
    if (const auto* inputs = plan.find(QStringLiteral("inputs")); inputs && inputs->isArray()) {
        lines.append(QStringLiteral("Главы в порядке чтения (%1):").arg(inputs->asArray().size()));
        int idx = 1;
        for (const auto& entry : inputs->asArray()) {
            if (!entry.isObject()) continue;
            const auto& obj = entry.asObject();
            const QString srcName = core::winFileName(obj.value(QStringLiteral("path")).toString());
            const auto* pagesVal = obj.find(QStringLiteral("pages"));
            const int chapPages = (pagesVal && pagesVal->isArray())
                                      ? static_cast<int>(pagesVal->asArray().size())
                                      : 0;
            lines.append(QStringLiteral("  %1. %2  (%3 стр.)")
                             .arg(idx++, 2, 10, QLatin1Char('0'))
                             .arg(srcName)
                             .arg(chapPages));
            if (pagesVal && pagesVal->isArray()) {
                for (const auto& pgVal : pagesVal->asArray()) {
                    if (!pgVal.isArray() || pgVal.asArray().size() < 4) continue;
                    const auto& tup = pgVal.asArray();
                    pageLines.append(QStringLiteral("  %1  ←  %2\\%3")
                                         .arg(tup[3].toString(), srcName, tup[0].toString()));
                }
            }
        }
    }
    if (!pageLines.isEmpty()) {
        lines.append(QString());
        lines.append(QStringLiteral("Первые страницы плана (всего %1):").arg(pageLines.size()));
        const int limit = std::min<int>(static_cast<int>(pageLines.size()), 30);
        for (int i = 0; i < limit; ++i) {
            lines.append(pageLines[i]);
        }
        if (static_cast<int>(pageLines.size()) > limit) {
            lines.append(QStringLiteral("  … и ещё %1 стр.").arg(static_cast<int>(pageLines.size()) - limit));
        }
    }

    detailsEdit_ = new QPlainTextEdit(this);
    detailsEdit_->setReadOnly(true);
    detailsEdit_->setPlainText(lines.join(QLatin1Char('\n')));
    layout->addWidget(detailsEdit_, 1);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    cancelBtn_ = makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, QStringLiteral("flat"), {}, this);
    confirmBtn_ = makeButton(
        dryRunOnly ? QStringLiteral("План проверен (без записи)") : QStringLiteral("Подтвердить"),
        [this]() {
            confirmed_ = true;
            accept();
        },
        QStringLiteral("check"), QStringLiteral("primary"), {}, this);
    btns->addWidget(cancelBtn_);
    btns->addWidget(confirmBtn_);
    layout->addLayout(btns);
}

// --- D16 Series Queue Resolution (respects skips, chosen versions, manual order & C10 ranking) ---

std::vector<core::Item> resolveSeriesQueueItems(const core::Series& series,
                                                const core::DecisionsMap& decisions,
                                                const QMap<QString, core::WorkMeta>* workMeta) {
    std::vector<core::Item> out;
    for (const core::Slot& sl : series.slotList) {
        if (sl.excluded) {
            continue;
        }
        if (sl.selected.has_value() && !sl.selected->offline) {
            out.push_back(*sl.selected);
            continue;
        }
        std::vector<core::Item> liveOpts;
        for (const core::Item& opt : sl.options) {
            if (!opt.offline) {
                liveOpts.push_back(opt);
            }
        }
        if (liveOpts.empty()) {
            continue;
        }
        if (liveOpts.size() == 1) {
            out.push_back(liveOpts.front());
            continue;
        }

        // Rank multiple unpicked editions with C10 rankBestVersion (honors pin_version & preferred RU > EN > JA)
        core::VersionRankingOptions opts;
        opts.metaMap = workMeta;
        opts.decisions = &decisions;
        opts.slotSid = sl.sid;
        opts.computeQualityIfMissing = false;
        const core::VersionRankingResult ranked = core::rankBestVersion(liveOpts, opts);
        const core::Item* best = &liveOpts.front();
        for (const core::Item& opt : liveOpts) {
            if (opt.uid == ranked.recommendedUid) {
                best = &opt;
                break;
            }
        }
        out.push_back(*best);
    }
    return out;
}

// --- BuilderView ---

BuilderView::BuilderView(QWidget* parent) : QWidget(parent) {
    setAcceptDrops(true);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 16, 24, 14);
    layout->setSpacing(12);

    // --- Top metadata card ---
    auto* metaCard = new QFrame(this);
    metaCard->setObjectName(QStringLiteral("card"));
    auto* ml = new QVBoxLayout(metaCard);
    ml->setContentsMargins(16, 12, 16, 12);
    ml->setSpacing(10);

    titleEdit_ = new QLineEdit(metaCard);
    titleEdit_->setPlaceholderText(QStringLiteral("Название истории (так будет называться итоговая папка)"));
    authorEdit_ = new QLineEdit(metaCard);
    authorEdit_->setPlaceholderText(QStringLiteral("Имя автора (если пусто — «Без автора»)"));

    auto* fields = new QHBoxLayout();
    fields->setSpacing(10);
    fields->addWidget(titleEdit_, 3);
    fields->addWidget(authorEdit_, 2);
    ml->addLayout(fields);

    destPreview_ = makeLabel({}, QStringLiteral("tiny"), false, metaCard);
    destPreview_->setMinimumWidth(80);
    destPreview_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    pickDestBtn_ = makeButton(QStringLiteral("Папка каталога…"), [this]() { emit chooseTargetRequested(); },
                              QStringLiteral("folder"), QStringLiteral("flat"), {}, metaCard);
    auto* destRow = new QHBoxLayout();
    destRow->setSpacing(10);
    destRow->addWidget(destPreview_, 1);
    destRow->addWidget(pickDestBtn_);
    ml->addLayout(destRow);
    layout->addWidget(metaCard);

    // --- Quick toolbar ---
    auto* toolRow = new QHBoxLayout();
    toolRow->setSpacing(8);
    btnAdd_ = makeButton(QStringLiteral("Добавить главы"), [this]() { onAddFromLibrary(); },
                         QStringLiteral("add"), {}, {}, this);
    seriesCombo_ = new QComboBox(this);
    seriesCombo_->setMinimumWidth(210);
    seriesCombo_->setToolTip(QStringLiteral("Быстро загрузить автоматически найденную серию"));

    btnVerifyOrder_ = makeButton(QStringLiteral("Найти порядок на сайтах"), [this]() { emit verifyOrderRequested(); },
                                 QStringLiteral("globe"), {},
                                 QStringLiteral("Проверить порядок глав из очереди сразу на нескольких сайтах и сравнить расхождения"),
                                 this);
    btnManualToc_ = makeButton(QStringLiteral("Ручное оглавление…"), [this]() { emit manualTocRequested(); },
                               QStringLiteral("book"), {},
                               QStringLiteral("Вставить оглавление или выбрать каталог для расстановки глав"), this);
    btnClear_ = makeButton(QStringLiteral("Очистить"), [this]() { clearQueue(); },
                           {}, QStringLiteral("flat"), {}, this);

    toolRow->addWidget(btnAdd_);
    toolRow->addWidget(seriesCombo_);
    toolRow->addStretch(1);
    toolRow->addWidget(btnVerifyOrder_);
    toolRow->addWidget(btnManualToc_);
    toolRow->addWidget(btnClear_);
    layout->addLayout(toolRow);

    // --- Empty-queue «Автособрать серию» suggestion panel (D16) ---
    autoAssemblePanel_ = new QFrame(this);
    autoAssemblePanel_->setObjectName(QStringLiteral("card"));
    auto* aapOuter = new QVBoxLayout(autoAssemblePanel_);
    aapOuter->setContentsMargins(16, 12, 16, 12);
    aapOuter->setSpacing(8);
    aapOuter->addWidget(makeLabel(QStringLiteral("Автособрать серию в один щелчок"),
                                  QStringLiteral("section"), false, autoAssemblePanel_));
    aapOuter->addWidget(makeLabel(
        QStringLiteral("Выберите готовую серию 1…N — очередь заполнится с учётом выбранных версий, порядка и пропусков. "
                       "Файлы на диске появятся только после отдельного подтверждения сборки."),
        QStringLiteral("tiny"), true, autoAssemblePanel_));
    auto* aapScroll = new QScrollArea(autoAssemblePanel_);
    aapScroll->setFrameShape(QFrame::NoFrame);
    aapScroll->setWidgetResizable(true);
    aapScroll->setMaximumHeight(220);
    auto* aapBody = new QWidget(aapScroll);
    autoAssembleListLayout_ = new QVBoxLayout(aapBody);
    autoAssembleListLayout_->setContentsMargins(0, 0, 0, 0);
    autoAssembleListLayout_->setSpacing(6);
    aapScroll->setWidget(aapBody);
    aapOuter->addWidget(aapScroll);
    autoAssemblePanel_->hide();
    layout->addWidget(autoAssemblePanel_);

    // --- Chapters list + empty hint ---
    emptyHint_ = makeLabel(
        QStringLiteral("Перетащите сюда папки или архивы из Проводника,\n"
                       "либо выберите главы на вкладке «Библиотека» и нажмите «Собрать вместе»."),
        QStringLiteral("muted"), true, this);
    emptyHint_->setAlignment(Qt::AlignCenter);
    layout->addWidget(emptyHint_);

    chapters_ = new ChapterListWidget(this);
    chapters_->setItemLookup(&queuedItemByUid_);
    chapters_->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(chapters_, 1);

    // --- Row actions strip ---
    auto* actRow = new QHBoxLayout();
    actRow->setSpacing(8);
    btnUp_ = makeButton({}, [this]() { shiftRow(-1); }, QStringLiteral("up"), QStringLiteral("mini"),
                        QStringLiteral("Поднять выше"), this);
    btnDown_ = makeButton({}, [this]() { shiftRow(1); }, QStringLiteral("down"), QStringLiteral("mini"),
                          QStringLiteral("Опустить ниже"), this);
    btnView_ = makeButton(QStringLiteral("Листать"), [this]() { onViewCurrent(); },
                          QStringLiteral("eye"), QStringLiteral("flat"), {}, this);
    btnSeam_ = makeButton(QStringLiteral("Стык глав"), [this]() { onCheckSeam(); },
                          QStringLiteral("compare"), QStringLiteral("flat"),
                          QStringLiteral("Показать последнюю страницу этой главы и первую следующей"), this);
    btnVersion_ = makeButton(QStringLiteral("Версия…"), [this]() { onPickVersionForCurrent(); },
                             QStringLiteral("edit"), QStringLiteral("flat"),
                             QStringLiteral("Выбрать другое издание или перевод для этой главы"), this);
    btnRemove_ = makeButton(QStringLiteral("Убрать из списка"), [this]() { removeRowAt(chapters_->currentRow()); },
                            QStringLiteral("trash"), QStringLiteral("flat"), {}, this);
    actRow->addWidget(btnUp_);
    actRow->addWidget(btnDown_);
    actRow->addWidget(btnView_);
    actRow->addWidget(btnSeam_);
    actRow->addWidget(btnVersion_);
    actRow->addWidget(btnRemove_);
    actRow->addStretch(1);
    layout->addLayout(actRow);

    // --- Bottom build bar ---
    auto* bar = new QFrame(this);
    bar->setObjectName(QStringLiteral("card"));
    auto* bl = new QHBoxLayout(bar);
    bl->setContentsMargins(14, 10, 14, 10);
    bl->setSpacing(10);
    statsLabel_ = makeLabel(QStringLiteral("Добавьте хотя бы одну главу"), QStringLiteral("muted"), false, bar);
    archiveCombo_ = new QComboBox(bar);
    archiveCombo_->addItem(QStringLiteral("Только папка"), QString());
    archiveCombo_->addItem(QStringLiteral("Только CBZ"), QString::fromLatin1(core::kArchiveModeCbzOnly));
    archiveCombo_->addItem(QStringLiteral("Папка + CBZ"), QStringLiteral(".cbz"));
    archiveCombo_->addItem(QStringLiteral("Папка + ZIP"), QStringLiteral(".zip"));
    exportComicInfoCheck_ = new QCheckBox(QStringLiteral("ComicInfo.xml"), bar);
    exportComicInfoCheck_->setToolTip(QStringLiteral(
        "По выбору записать метаданные ComicInfo.xml (серия, название, авторы, язык, номера, PageCount) "
        "в папку и архив сборки"));
    buildBtn_ = makeButton(QStringLiteral("Собрать в каталог"), [this]() { onTriggerBuild(); },
                           QStringLiteral("build"), QStringLiteral("primary"), {}, bar);
    bl->addWidget(statsLabel_, 1);
    bl->addWidget(exportComicInfoCheck_);
    bl->addWidget(archiveCombo_);
    bl->addWidget(buildBtn_);
    layout->addWidget(bar);

    connect(titleEdit_, &QLineEdit::textChanged, this, [this](const QString&) { refreshSummary(); });
    connect(authorEdit_, &QLineEdit::textChanged, this, [this](const QString&) { refreshSummary(); });
    connect(seriesCombo_, QOverload<int>::of(&QComboBox::activated), this,
            [this](int idx) { onLoadDetectedSeries(idx); });
    connect(chapters_, &ChapterListWidget::reordered, this, [this]() { renumberRows(); });
    connect(chapters_, &ChapterListWidget::externalPathsDropped, this,
            [this](const QStringList& paths) { emit externalPathsDropped(paths); });
    connect(chapters_, &QListWidget::currentRowChanged, this, [this](int) { updateRowActions(); });
    connect(chapters_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) { onViewCurrent(); });
    connect(chapters_, &QWidget::customContextMenuRequested, this,
            [this](const QPoint& pos) { onShowChapterMenu(pos); });

    renumberRows();
}

void BuilderView::setContext(const std::vector<core::Item>& allItems,
                             const std::vector<core::Series>& detectedSeries,
                             const AppConfig& config,
                             core::Store* store,
                             const core::DecisionsMap& decisions,
                             const QMap<QString, core::WorkMeta>* workMeta) {
    allItems_ = allItems;
    store_ = store;
    config_ = config;
    decisions_ = decisions;
    workMeta_ = workMeta ? *workMeta : QMap<QString, core::WorkMeta>{};
    detectedSeries_.clear();
    for (const core::Series& s : detectedSeries) {
        if (s.slotList.size() >= 2 && !s.hidden) {
            detectedSeries_.push_back(s);
        }
    }

    if (chapters_->count() == 0) {
        const int idx = archiveCombo_->findData(config_.archive);
        if (idx >= 0) {
            archiveCombo_->setCurrentIndex(idx);
        }
        if (exportComicInfoCheck_ != nullptr) {
            exportComicInfoCheck_->setChecked(config_.exportComicInfo);
        }
    }

    seriesCombo_->blockSignals(true);
    seriesCombo_->clear();
    seriesCombo_->addItem(QStringLiteral("Авто-серии из библиотеки…"), -1);
    for (std::size_t i = 0; i < detectedSeries_.size(); ++i) {
        const core::Series& s = detectedSeries_[i];
        const QString who = s.author.isEmpty() ? QString() : (QStringLiteral(" · ") + s.author);
        seriesCombo_->addItem(QStringLiteral("%1%2 (%3 гл.)").arg(s.title, who).arg(s.slotList.size()),
                              static_cast<int>(i));
    }
    seriesCombo_->setVisible(!detectedSeries_.empty());
    seriesCombo_->blockSignals(false);

    // Refresh queued snapshots if library rescanned
    QHash<QString, core::Item> byUid;
    for (const core::Item& it : allItems_) {
        byUid.insert(it.uid, it);
    }
    for (int i = 0; i < chapters_->count(); ++i) {
        const QString uid = chapters_->item(i)->data(kRoleUid).toString();
        if (byUid.contains(uid)) {
            queuedItemByUid_.insert(uid, byUid.value(uid));
        }
    }

    rebuildAutoAssemblePanel();
    renumberRows();
}

void BuilderView::rebuildAutoAssemblePanel() {
    if (autoAssembleListLayout_ == nullptr) return;
    while (QLayoutItem* child = autoAssembleListLayout_->takeAt(0)) {
        if (QWidget* w = child->widget()) {
            w->deleteLater();
        }
        delete child;
    }
    autoAssembleOptions_.clear();

    for (const core::Series& s : detectedSeries_) {
        const auto resolved = resolveSeriesQueueItems(s, decisions_, &workMeta_);
        if (resolved.size() < 2) {
            continue;
        }
        int totalPages = 0;
        for (const auto& it : resolved) {
            totalPages += static_cast<int>(it.pages.size());
        }

        AutoAssembleOption opt;
        opt.sid = s.sid;
        opt.title = s.title;
        opt.author = s.author;
        opt.chapterCount = static_cast<int>(resolved.size());
        opt.totalPages = totalPages;
        opt.partial = s.partial;
        opt.coverageNote = !s.coverage.isEmpty()
                               ? s.coverage
                               : (s.partial ? QStringLiteral("Есть пропуски глав") : QStringLiteral("Полная серия"));
        opt.resolvedItems = resolved;

        auto* rowFrame = new QFrame(autoAssemblePanel_);
        auto* rl = new QHBoxLayout(rowFrame);
        rl->setContentsMargins(8, 6, 8, 6);
        rl->setSpacing(10);

        const QString who = s.author.isEmpty() ? QStringLiteral("Без автора") : s.author;
        const QString warnPart = s.partial ? (QStringLiteral("  ·  ⚠ ") + opt.coverageNote)
                                           : (QStringLiteral("  ·  ") + opt.coverageNote);
        auto* infoLbl = makeLabel(
            QStringLiteral("%1  (%2)   ·   %3 гл., %4 стр.%5")
                .arg(s.title, who)
                .arg(opt.chapterCount)
                .arg(opt.totalPages)
                .arg(warnPart),
            s.partial ? QStringLiteral("warning") : QStringLiteral("muted"),
            true, rowFrame);

        const QString sidCopy = s.sid;
        auto* btn = makeButton(
            QStringLiteral("Автособрать серию"),
            [this, sidCopy]() { autoAssembleSeriesBySid(sidCopy); },
            QStringLiteral("sparkle"), QStringLiteral("primary"),
            QStringLiteral("Заполнить очередь сборки главами этой серии без публикации на диск"),
            rowFrame);
        opt.assembleButton = btn;

        rl->addWidget(infoLbl, 1);
        rl->addWidget(btn);
        autoAssembleListLayout_->addWidget(rowFrame);
        autoAssembleOptions_.push_back(std::move(opt));
    }
    autoAssembleListLayout_->addStretch(1);
}

bool BuilderView::autoAssembleSeriesBySid(const QString& sid) {
    for (const core::Series& s : detectedSeries_) {
        if (s.sid != sid) continue;
        const auto items = resolveSeriesQueueItems(s, decisions_, &workMeta_);
        if (items.empty()) return false;
        loadItems(items, s.title, s.author, /*replaceQueue=*/true,
                  s.active.has_value() ? s.sid : QString(), s.active);
        return true;
    }
    return false;
}

void BuilderView::loadItems(const std::vector<core::Item>& items,
                            const QString& title,
                            const QString& author,
                            bool replaceQueue,
                            const QString& activeSid,
                            const std::optional<core::JsonObject>& activePlan) {
    if (replaceQueue) {
        chapters_->clear();
        queuedItemByUid_.clear();
        activeSid_ = activeSid;
        activePlan_ = activePlan;
    }

    QSet<QString> existing;
    for (int i = 0; i < chapters_->count(); ++i) {
        existing.insert(chapters_->item(i)->data(kRoleUid).toString());
    }

    int added = 0;
    for (const core::Item& it : items) {
        if (existing.contains(it.uid)) {
            continue;
        }
        existing.insert(it.uid);
        queuedItemByUid_.insert(it.uid, it);
        auto* cell = new QListWidgetItem();
        cell->setData(kRoleUid, it.uid);
        cell->setToolTip(it.path);
        chapters_->addItem(cell);
        ++added;
    }

    if (!title.isEmpty()) {
        titleEdit_->setText(title);
    } else if (titleEdit_->text().trimmed().isEmpty() && !items.empty()) {
        const QString fallback = !items.front().title.isEmpty()
                                     ? items.front().title
                                     : core::winFileName(items.front().path);
        titleEdit_->setText(fallback);
    }

    if (!author.isEmpty()) {
        authorEdit_->setText(author);
    } else if (authorEdit_->text().trimmed().isEmpty()) {
        for (const core::Item& it : items) {
            if (!it.author.isEmpty()) {
                authorEdit_->setText(it.author);
                break;
            }
        }
    }

    if (activePlan_.has_value()) {
        const QString ext = core::isPlanArchiveOnly(*activePlan_)
                                ? QString::fromLatin1(core::kArchiveModeCbzOnly)
                                : activePlan_->value(QStringLiteral("archive")).toString();
        const int idx = archiveCombo_->findData(ext);
        if (idx >= 0) {
            archiveCombo_->setCurrentIndex(idx);
        }
        if (exportComicInfoCheck_ != nullptr) {
            exportComicInfoCheck_->setChecked(
                activePlan_->value(QStringLiteral("export_comic_info")).toBool(false));
        }
    }

    renumberRows();
    if (added > 0 && chapters_->currentRow() < 0) {
        chapters_->setCurrentRow(0);
    }
}

std::vector<core::Item> BuilderView::queuedItems() const {
    std::vector<core::Item> out;
    out.reserve(static_cast<std::size_t>(chapters_->count()));
    for (int i = 0; i < chapters_->count(); ++i) {
        const QString uid = chapters_->item(i)->data(kRoleUid).toString();
        const auto it = queuedItemByUid_.constFind(uid);
        if (it != queuedItemByUid_.constEnd()) {
            out.push_back(it.value());
        }
    }
    return out;
}

void BuilderView::clearQueue() {
    chapters_->clear();
    queuedItemByUid_.clear();
    titleEdit_->clear();
    authorEdit_->clear();
    activeSid_.clear();
    activePlan_.reset();
    renumberRows();
}

void BuilderView::removeUids(const QSet<QString>& uids) {
    bool changed = false;
    for (int i = chapters_->count() - 1; i >= 0; --i) {
        const QString uid = chapters_->item(i)->data(kRoleUid).toString();
        if (uids.contains(uid)) {
            delete chapters_->takeItem(i);
            queuedItemByUid_.remove(uid);
            changed = true;
        }
    }
    if (changed) {
        renumberRows();
    }
}

bool BuilderView::shiftRow(int delta) {
    return shiftRowAt(chapters_->currentRow(), delta);
}

bool BuilderView::shiftRowAt(int rowIndex, int delta) {
    const int newIdx = rowIndex + delta;
    if (rowIndex < 0 || newIdx < 0 || newIdx >= chapters_->count()) {
        return false;
    }
    QListWidgetItem* cell = chapters_->takeItem(rowIndex);
    chapters_->insertItem(newIdx, cell);
    chapters_->setCurrentRow(newIdx);
    renumberRows();
    return true;
}

bool BuilderView::removeRowAt(int rowIndex) {
    if (rowIndex < 0 || rowIndex >= chapters_->count()) {
        return false;
    }
    QListWidgetItem* cell = chapters_->takeItem(rowIndex);
    const QString uid = cell->data(kRoleUid).toString();
    delete cell;
    queuedItemByUid_.remove(uid);
    renumberRows();
    return true;
}

std::vector<core::Item> BuilderView::alternativeVersionsForRow(int rowIndex) const {
    if (rowIndex < 0 || rowIndex >= chapters_->count()) {
        return {};
    }
    const QString uid = chapters_->item(rowIndex)->data(kRoleUid).toString();
    for (const core::Series& s : detectedSeries_) {
        for (const core::Slot& sl : s.slotList) {
            for (const core::Item& opt : sl.options) {
                if (opt.uid == uid) {
                    return sl.options;
                }
            }
        }
    }
    return {};
}

bool BuilderView::replaceRowItem(int rowIndex, const core::Item& replacement) {
    if (rowIndex < 0 || rowIndex >= chapters_->count()) {
        return false;
    }
    const QString oldUid = chapters_->item(rowIndex)->data(kRoleUid).toString();
    if (oldUid == replacement.uid) {
        return true;
    }
    // Reject if replacement is already in another row of the queue
    for (int i = 0; i < chapters_->count(); ++i) {
        if (i != rowIndex && chapters_->item(i)->data(kRoleUid).toString() == replacement.uid) {
            return false;
        }
    }
    queuedItemByUid_.remove(oldUid);
    queuedItemByUid_.insert(replacement.uid, replacement);
    chapters_->item(rowIndex)->setData(kRoleUid, replacement.uid);
    chapters_->item(rowIndex)->setToolTip(replacement.path);
    renumberRows();
    return true;
}

std::optional<core::JsonObject> BuilderView::buildDryRunPlan(const QString& appDir, QString* errorOut) const {
    const auto items = queuedItems();
    const QString title = titleEdit_->text().trimmed();
    const QString author = authorEdit_->text().trimmed();
    if (items.empty() || title.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Добавьте главы и укажите название истории.");
        return std::nullopt;
    }
    if (config_.target.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Укажите папку общего каталога в настройках.");
        return std::nullopt;
    }

    const QString layoutMode = config_.catalogLayout.isEmpty()
                                   ? QString::fromUtf8(core::kCatalogAuthorFolder)
                                   : config_.catalogLayout;
    const auto [authorSub, folderName] = core::catalogDestination(title, author, layoutMode);
    core::Series series = core::customSeries(title, author, items, activeSid_, activePlan_);
    if (!series.errors.isEmpty()) {
        if (errorOut) *errorOut = series.errors.join(QLatin1Char('\n'));
        return std::nullopt;
    }

    QStringList sources = config_.sources;
    for (const core::Item& it : items) {
        if (!it.root.isEmpty() && !sources.contains(it.root)) {
            sources.append(it.root);
        }
    }

    core::PlanOptions opts;
    const QString selectedArc = archiveCombo_->currentData().toString();
    if (selectedArc == QLatin1String(core::kArchiveModeCbzOnly)) {
        opts.archive = QStringLiteral(".cbz");
        opts.archiveOnly = true;
    } else {
        opts.archive = selectedArc;
        opts.archiveOnly = false;
    }
    opts.appDir = appDir;
    opts.authorFolder = authorSub;
    opts.minDigits = config_.pageDigits;
    opts.exportComicInfo =
        exportComicInfoCheck_ ? exportComicInfoCheck_->isChecked() : config_.exportComicInfo;

    try {
        return core::makePlan(series, sources, config_.target, folderName, opts);
    } catch (const mma::diag::AppError& e) {
        if (errorOut) *errorOut = QString::fromUtf8(e.what());
        return std::nullopt;
    }
}

QString BuilderView::pageRangeForRow(int rowIndex) const {
    if (rowIndex < 0 || rowIndex >= chapters_->count()) {
        return {};
    }
    return chapters_->item(rowIndex)->data(kRoleRange).toString();
}

void BuilderView::renumberRows() {
    const auto items = queuedItems();
    int totalPages = 0;
    for (const core::Item& it : items) {
        totalPages += static_cast<int>(it.pages.size());
    }
    const int minDigits = std::max(1, config_.pageDigits);
    const int width = totalPages > 0 ? std::max(minDigits, static_cast<int>(QString::number(totalPages).size()))
                                     : minDigits;

    int cursor = 1;
    for (int i = 0; i < chapters_->count(); ++i) {
        QListWidgetItem* cell = chapters_->item(i);
        const QString uid = cell->data(kRoleUid).toString();
        const auto it = queuedItemByUid_.constFind(uid);
        if (it == queuedItemByUid_.constEnd()) continue;

        const int count = static_cast<int>(it->pages.size());
        const int end = cursor + count - 1;
        cell->setData(kRoleIndex, i + 1);
        cell->setData(kRoleRange, count > 0
                                      ? QStringLiteral("%1–%2")
                                            .arg(cursor, width, 10, QLatin1Char('0'))
                                            .arg(end, width, 10, QLatin1Char('0'))
                                      : QStringLiteral("0 стр."));
        cell->setData(kRoleAltCount, static_cast<int>(alternativeVersionsForRow(i).size()));
        cursor = end + 1;
    }

    chapters_->viewport()->update();
    const bool isEmpty = items.empty();
    if (autoAssemblePanel_ != nullptr) {
        autoAssemblePanel_->setVisible(isEmpty && !autoAssembleOptions_.empty());
    }
    emptyHint_->setVisible(isEmpty);
    chapters_->setVisible(!isEmpty);
    btnClear_->setEnabled(!isEmpty);
    emit queueChanged(static_cast<int>(items.size()));
    updateRowActions();
    refreshSummary();
}

void BuilderView::updateRowActions() {
    const int idx = chapters_->currentRow();
    const int n = chapters_->count();
    const bool has = (idx >= 0 && idx < n);
    btnUp_->setEnabled(has && idx > 0);
    btnDown_->setEnabled(has && idx < n - 1);
    btnView_->setEnabled(has);
    btnSeam_->setEnabled(has && idx < n - 1);
    btnVersion_->setEnabled(has && alternativeVersionsForRow(idx).size() > 1);
    btnRemove_->setEnabled(has);
}

void BuilderView::refreshSummary() {
    const auto items = queuedItems();
    const QString title = titleEdit_->text().trimmed();
    const QString author = authorEdit_->text().trimmed();
    const QString target = config_.target.trimmed();
    const QString layoutMode = config_.catalogLayout.isEmpty()
                                   ? QString::fromUtf8(core::kCatalogAuthorFolder)
                                   : config_.catalogLayout;

    if (!target.isEmpty() && !title.isEmpty()) {
        const auto [authorSub, folderName] = core::catalogDestination(title, author, layoutMode);
        QDir base(target);
        const QString dest = core::normalizeWinPath(
            authorSub.isEmpty() ? base.filePath(folderName)
                                : QDir(base.filePath(authorSub)).filePath(folderName));
        destPreview_->setText(QStringLiteral("Папка результата:  %1").arg(dest));
        destPreview_->setToolTip(dest);
    } else if (target.isEmpty()) {
        destPreview_->setText(
            QStringLiteral("Папка общего каталога ещё не выбрана — укажите один раз через «Папка каталога…»"));
        destPreview_->setToolTip({});
    } else {
        destPreview_->setText(QStringLiteral("Введите название истории сверху"));
        destPreview_->setToolTip({});
    }

    int totalPages = 0;
    qint64 totalSize = 0;
    bool hasOffline = false;
    for (const core::Item& it : items) {
        totalPages += static_cast<int>(it.pages.size());
        totalSize += it.totalSize();
        if (it.offline) hasOffline = true;
    }

    const int minDigits = std::max(1, config_.pageDigits);
    const int width = totalPages > 0 ? std::max(minDigits, static_cast<int>(QString::number(totalPages).size()))
                                     : minDigits;

    if (!items.empty()) {
        statsLabel_->setText(QStringLiteral("Глав: %1   ·   Страниц: %2 (%3–%4)   ·   %5")
                                 .arg(items.size())
                                 .arg(totalPages)
                                 .arg(1, width, 10, QLatin1Char('0'))
                                 .arg(totalPages, width, 10, QLatin1Char('0'))
                                 .arg(core::humanSize(totalSize)));
    } else {
        statsLabel_->setText(QStringLiteral("Добавьте хотя бы одну главу"));
    }

    const bool ready = !items.empty() && !title.isEmpty() && !core::safeName(title).isEmpty() && !hasOffline;
    buildBtn_->setEnabled(ready);
    buildBtn_->setText(activePlan_.has_value() ? QStringLiteral("Обновить в каталоге")
                                               : QStringLiteral("Собрать в каталог"));
}

void BuilderView::onAddFromLibrary() {
    QSet<QString> already;
    for (const core::Item& it : queuedItems()) {
        already.insert(it.uid);
    }
    PickItemsDialog dlg(allItems_, already, this);
    if (dlg.exec() == QDialog::Accepted) {
        const auto picked = dlg.selectedItems();
        if (!picked.empty()) {
            loadItems(picked);
        }
    }
}

void BuilderView::onLoadDetectedSeries(int index) {
    const int sIdx = seriesCombo_->itemData(index).toInt();
    if (sIdx < 0 || static_cast<std::size_t>(sIdx) >= detectedSeries_.size()) {
        return;
    }
    const core::Series& s = detectedSeries_[static_cast<std::size_t>(sIdx)];
    const auto items = resolveSeriesQueueItems(s, decisions_, &workMeta_);
    loadItems(items, s.title, s.author, true, s.active.has_value() ? s.sid : QString(), s.active);
    seriesCombo_->setCurrentIndex(0);
}

void BuilderView::onViewCurrent() {
    const int rowIdx = chapters_->currentRow();
    if (rowIdx < 0 || rowIdx >= chapters_->count()) return;
    const QString uid = chapters_->item(rowIdx)->data(kRoleUid).toString();
    const auto it = queuedItemByUid_.constFind(uid);
    if (it == queuedItemByUid_.constEnd()) return;
    PageViewer pv(it.value(), store_, 0, this);
    pv.exec();
}

void BuilderView::onCheckSeam() {
    const int rowIdx = chapters_->currentRow();
    if (rowIdx < 0 || rowIdx >= chapters_->count() - 1) return;
    const QString leftUid = chapters_->item(rowIdx)->data(kRoleUid).toString();
    const QString rightUid = chapters_->item(rowIdx + 1)->data(kRoleUid).toString();
    const auto leftIt = queuedItemByUid_.constFind(leftUid);
    const auto rightIt = queuedItemByUid_.constFind(rightUid);
    if (leftIt == queuedItemByUid_.constEnd() || rightIt == queuedItemByUid_.constEnd()) return;
    SeamViewer sv(leftIt.value(), rightIt.value(), this);
    sv.exec();
}

void BuilderView::onPickVersionForCurrent() {
    const int rowIdx = chapters_->currentRow();
    if (rowIdx < 0 || rowIdx >= chapters_->count()) return;
    const auto alts = alternativeVersionsForRow(rowIdx);
    if (alts.size() <= 1) return;
    const QString uid = chapters_->item(rowIdx)->data(kRoleUid).toString();
    const auto it = queuedItemByUid_.constFind(uid);
    const QString lbl = (it != queuedItemByUid_.constEnd()) ? core::chapterLabel(it.value()) : QStringLiteral("Глава");

    VersionPickerDialog dlg(lbl, alts, uid, this);
    if (dlg.exec() == QDialog::Accepted) {
        if (const auto chosen = dlg.chosenItem(); chosen.has_value()) {
            replaceRowItem(rowIdx, *chosen);
        }
    }
}

void BuilderView::onShowChapterMenu(const QPoint& pos) {
    QListWidgetItem* cell = chapters_->itemAt(pos);
    if (cell == nullptr) return;
    const int rowIdx = chapters_->row(cell);
    chapters_->setCurrentRow(rowIdx);
    const int n = chapters_->count();

    QMenu menu(this);
    menu.addAction(svgIcon(QStringLiteral("eye")), QStringLiteral("Листать страницы"), [this]() { onViewCurrent(); });
    const QString rowUid = cell->data(kRoleUid).toString();
    if (const auto rowIt = queuedItemByUid_.constFind(rowUid); rowIt != queuedItemByUid_.constEnd()) {
        const core::Item item = rowIt.value();
        menu.addAction(svgIcon(QStringLiteral("grid")), QStringLiteral("Показать в «Связи»"),
                       [this, item]() { emit showItemInGraphRequested(item); });
        if (!item.author.isEmpty()) {
            const QString ak = core::canonicalAuthorKey(item.author);
            menu.addAction(svgIcon(QStringLiteral("user")),
                           QStringLiteral("Показать автора «%1» в «Связи»").arg(item.author),
                           [this, ak]() { emit showAuthorInGraphRequested(ak); });
        }
    }
    if (rowIdx < n - 1) {
        menu.addAction(svgIcon(QStringLiteral("compare")), QStringLiteral("Проверить стык со следующей главой"),
                       [this]() { onCheckSeam(); });
    }
    if (alternativeVersionsForRow(rowIdx).size() > 1) {
        menu.addAction(svgIcon(QStringLiteral("edit")), QStringLiteral("Выбрать другую версию…"),
                       [this]() { onPickVersionForCurrent(); });
    }
    menu.addSeparator();
    if (rowIdx > 0) {
        menu.addAction(svgIcon(QStringLiteral("up")), QStringLiteral("Поднять выше"), [this]() { shiftRow(-1); });
    }
    if (rowIdx < n - 1) {
        menu.addAction(svgIcon(QStringLiteral("down")), QStringLiteral("Опустить ниже"), [this]() { shiftRow(1); });
    }
    menu.addSeparator();
    menu.addAction(svgIcon(QStringLiteral("trash"), QString::fromUtf8(kColorDanger)),
                   QStringLiteral("Убрать из очереди сборки"),
                   [this, rowIdx]() { removeRowAt(rowIdx); });
    menu.exec(chapters_->viewport()->mapToGlobal(pos));
}

void BuilderView::onTriggerBuild() {
    const auto items = queuedItems();
    const QString title = titleEdit_->text().trimmed();
    const QString author = authorEdit_->text().trimmed();
    if (items.empty() || title.isEmpty()) {
        return;
    }
    BuildRequestPayload payload;
    payload.title = title;
    payload.author = author;
    payload.items = items;
    payload.archive = archiveCombo_->currentData().toString();
    payload.exportComicInfo =
        exportComicInfoCheck_ ? exportComicInfoCheck_->isChecked() : config_.exportComicInfo;
    payload.activeSid = activeSid_;
    payload.activePlan = activePlan_;
    emit buildRequested(payload);
}

void BuilderView::dragEnterEvent(QDragEnterEvent* event) {
    if (event != nullptr && event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
        return;
    }
    QWidget::dragEnterEvent(event);
}

void BuilderView::dragMoveEvent(QDragMoveEvent* event) {
    if (event != nullptr && event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
        return;
    }
    QWidget::dragMoveEvent(event);
}

void BuilderView::dropEvent(QDropEvent* event) {
    if (event != nullptr && event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
        QStringList paths;
        for (const QUrl& u : event->mimeData()->urls()) {
            if (u.isLocalFile()) {
                paths.append(u.toLocalFile());
            }
        }
        if (!paths.isEmpty()) {
            emit externalPathsDropped(paths);
        }
        event->acceptProposedAction();
        return;
    }
    QWidget::dropEvent(event);
}

}  // namespace mma::ui
