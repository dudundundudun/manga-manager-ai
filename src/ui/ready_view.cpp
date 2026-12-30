#include "ui/ready_view.hpp"

#include "core/parser.hpp"
#include "core/planner.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QListView>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>
#include <QSizePolicy>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

#include <algorithm>

namespace mma::ui {

namespace {

constexpr int kReadyCardW = 216;
constexpr int kReadyCardH = 360;
constexpr int kReadyOuterMargin = 4;
constexpr int kReadyInnerPad = 9;
constexpr int kReadyCoverW = kReadyCardW - 2 * kReadyInnerPad;  // 198
constexpr int kReadyCoverH = 212;
constexpr int kReadyTitleTopGap = 8;
constexpr int kReadyTitleH = 98;  // 6 wrapped lines at 12px DemiBold (~190 chars)
constexpr int kRolePlanIndex = Qt::UserRole;
constexpr int kRoleCoverPix = Qt::UserRole + 1;
constexpr int kRoleReadProgress = Qt::UserRole + 2;

QPixmap loadReadyCardCover(const core::JsonObject& plan) {
    const auto readable = core::buildPublishedReadableItem(plan, /*preferArchive=*/false);
    if (!readable.has_value()) {
        return {};
    }
    return loadCoverPixmap(readable->item, kReadyCoverW, kReadyCoverH, 0);
}

int countPlanOutputPages(const core::JsonObject& plan) {
    int total = 0;
    if (const auto* inputs = plan.find(QStringLiteral("inputs")); inputs != nullptr && inputs->isArray()) {
        for (const auto& srcVal : inputs->asArray()) {
            if (!srcVal.isObject()) continue;
            if (const auto* pages = srcVal.asObject().find(QStringLiteral("pages"));
                pages != nullptr && pages->isArray()) {
                total += static_cast<int>(pages->asArray().size());
            }
        }
    }
    return total;
}

class ReadyCardDelegate final : public QStyledItemDelegate {
public:
    explicit ReadyCardDelegate(const std::vector<core::JsonObject>* plans, QObject* parent = nullptr)
        : QStyledItemDelegate(parent), plans_(plans) {}

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override {
        return QSize(kReadyCardW + 2 * kReadyOuterMargin, kReadyCardH + 2 * kReadyOuterMargin);
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        if (painter == nullptr || plans_ == nullptr) {
            return;
        }
        const int idx = index.data(kRolePlanIndex).toInt();
        if (idx < 0 || static_cast<std::size_t>(idx) >= plans_->size()) {
            return;
        }
        const core::JsonObject& plan = (*plans_)[static_cast<std::size_t>(idx)];
        const QPixmap pix = index.data(kRoleCoverPix).value<QPixmap>();

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setRenderHint(QPainter::SmoothPixmapTransform);

        const QRect rect = option.rect.adjusted(
            kReadyOuterMargin, kReadyOuterMargin, -kReadyOuterMargin, -kReadyOuterMargin);
        const bool selected = bool(option.state & QStyle::State_Selected);
        const bool hover = bool(option.state & QStyle::State_MouseOver);

        painter->setBrush(QColor(selected ? "#24203a" : (hover ? kColorCardHover : kColorCard)));
        painter->setPen(QPen(QColor(selected ? kColorPurple : (hover ? "#3a425c" : kColorBorder)),
                             selected ? 1.5 : 1.0));
        painter->drawRoundedRect(rect, 12, 12);

        const QRect covRect(rect.left() + kReadyInnerPad, rect.top() + kReadyInnerPad, kReadyCoverW, kReadyCoverH);
        QPainterPath clip;
        clip.addRoundedRect(covRect, 8, 8);
        painter->save();
        painter->setClipPath(clip);
        painter->fillRect(covRect, QColor("#0d0f15"));
        if (!pix.isNull()) {
            const int x = covRect.left() + (covRect.width() - pix.width()) / 2;
            const int y = covRect.top() + (covRect.height() - pix.height()) / 2;
            painter->drawPixmap(x, y, pix);
        } else {
            painter->setPen(QColor(kColorMuted));
            painter->drawText(covRect, Qt::AlignCenter, QStringLiteral("Готовый сборник"));
        }
        const double prog = index.data(kRoleReadProgress).toDouble();
        if (prog > 0.0) {
            const QRect track(covRect.left(), covRect.bottom() - 4, covRect.width(), 5);
            painter->fillRect(track, QColor(15, 17, 23, 190));
            const int fillW = std::max(4, static_cast<int>(covRect.width() * std::clamp(prog, 0.0, 1.0)));
            painter->fillRect(QRect(covRect.left(), covRect.bottom() - 4, fillW, 5), QColor(kColorPurple));
        }
        painter->restore();

        const QString arc = plan.value(QStringLiteral("archive")).toString();
        if (!arc.isEmpty()) {
            QString badge = arc.toUpper();
            if (badge.startsWith(QLatin1Char('.'))) {
                badge = badge.mid(1);
            }
            QFont bf(QStringLiteral("Segoe UI"));
            bf.setPixelSize(11);
            bf.setWeight(QFont::DemiBold);
            painter->setFont(bf);
            const int bw = painter->fontMetrics().horizontalAdvance(badge) + 12;
            const QRect br(covRect.right() - bw - 6, covRect.top() + 6, bw, 20);
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor("#1a352c"));
            painter->drawRoundedRect(br, 5, 5);
            painter->setPen(QColor(kColorMint));
            painter->drawText(br, Qt::AlignCenter, badge);
        }

        QFont tf(QStringLiteral("Segoe UI"));
        tf.setPixelSize(12);
        tf.setWeight(QFont::DemiBold);
        painter->setFont(tf);
        painter->setPen(QColor(kColorText));
        const QRect titleRect(rect.left() + kReadyInnerPad, covRect.bottom() + kReadyTitleTopGap,
                              kReadyCoverW, kReadyTitleH);
        drawWrappedElidedText(painter, titleRect, plan.value(QStringLiteral("title")).toString());

        QFont sf(QStringLiteral("Segoe UI"));
        sf.setPixelSize(11);
        painter->setFont(sf);
        painter->setPen(QColor(kColorMuted));
        const int pages = countPlanOutputPages(plan);
        const int chapters = (plan.find(QStringLiteral("inputs")) != nullptr &&
                              plan.value(QStringLiteral("inputs")).isArray())
                                 ? static_cast<int>(plan.value(QStringLiteral("inputs")).asArray().size())
                                 : 0;
        const QString author = plan.value(QStringLiteral("author")).toString().isEmpty()
                                   ? QStringLiteral("Без автора")
                                   : plan.value(QStringLiteral("author")).toString();
        const QString sub = QStringLiteral("%1 гл.  ·  %2 стр.  ·  %3").arg(chapters).arg(pages).arg(author);
        const QRect subRect(rect.left() + kReadyInnerPad, rect.bottom() - 25, kReadyCoverW, 18);
        painter->drawText(subRect, Qt::AlignLeft | Qt::AlignVCenter,
                          painter->fontMetrics().elidedText(sub, Qt::ElideRight, subRect.width()));

        painter->restore();
    }

private:
    const std::vector<core::JsonObject>* plans_ = nullptr;
};

}  // namespace

ReadyView::ReadyView(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // Header with separate backup cleanup action (distinct from published collections)
    auto* head = new QFrame(this);
    auto* hl = new QHBoxLayout(head);
    hl->setContentsMargins(24, 16, 24, 10);
    hl->setSpacing(10);

    heading_ = makeLabel(QStringLiteral("Готовый каталог"), QStringLiteral("headline"), false, head);
    countTag_ = makeLabel(QStringLiteral("0"), QStringLiteral("tag"), false, head);
    hl->addWidget(heading_);
    hl->addWidget(countTag_);
    hl->addStretch(1);

    btnPhone_ = makeButton(
        QStringLiteral("Читать на телефоне…"),
        [this]() {
            if (const auto plan = currentPlan()) {
                emit phoneReadRequested(*plan);
            }
        },
        {}, {},
        QStringLiteral("Открыть выбранный сборник на телефоне по домашнему Wi-Fi и QR (по умолчанию выключено)"),
        head);
    hl->addWidget(btnPhone_);

    btnPdf_ = makeButton(
        QStringLiteral("Экспорт в PDF…"),
        [this]() {
            if (const auto plan = currentPlan()) {
                emit exportPdfRequested(*plan);
            }
        },
        {}, {}, QStringLiteral("Сохранить выбранный сборник в новый PDF без потери качества"), head);
    hl->addWidget(btnPdf_);

    btnBackups_ = makeButton(
        QStringLiteral("Резервные копии: нет"),
        [this]() { emit cleanupBackupsRequested(); },
        QStringLiteral("trash"),
        QStringLiteral("flat"),
        QStringLiteral("Очистить старые резервные папки (.mma-*) отдельно от готовых сборников"),
        head);
    btnBackups_->setEnabled(false);
    hl->addWidget(btnBackups_);
    layout->addWidget(head);

    emptyLabel_ = makeLabel(
        QStringLiteral("Здесь появятся ваши собранные серии.\n"
                       "Выберите нужные главы в «Библиотеке» и нажмите «Собрать вместе»."),
        QStringLiteral("muted"), true, this);
    emptyLabel_->setAlignment(Qt::AlignCenter);
    layout->addWidget(emptyLabel_, 1);

    gridWrap_ = new QFrame(this);
    auto* wl = new QVBoxLayout(gridWrap_);
    wl->setContentsMargins(16, 0, 16, 8);
    wl->setSpacing(0);

    grid_ = new QListWidget(gridWrap_);
    grid_->setObjectName(QStringLiteral("clean"));
    grid_->setViewMode(QListView::IconMode);
    grid_->setResizeMode(QListView::Adjust);
    grid_->setMovement(QListView::Static);
    grid_->setWrapping(true);
    grid_->setSpacing(6);
    grid_->setUniformItemSizes(true);
    grid_->setMouseTracking(true);
    grid_->setSelectionMode(QAbstractItemView::SingleSelection);
    grid_->setContextMenuPolicy(Qt::CustomContextMenu);
    grid_->setItemDelegate(new ReadyCardDelegate(&plans_, grid_));
    wl->addWidget(grid_, 1);
    layout->addWidget(gridWrap_, 1);

    connect(grid_, &QListWidget::customContextMenuRequested, this, &ReadyView::showContextMenu);
    connect(grid_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem*, QListWidgetItem*) {
        updateBar();
    });
    connect(grid_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        if (const auto plan = currentPlan(); plan.has_value()) {
            emit readPlanRequested(*plan);
        }
    });

    // Bottom action bar for the selected published result
    auto* bar = new QFrame(this);
    bar->setObjectName(QStringLiteral("bar"));
    auto* bl = new QHBoxLayout(bar);
    bl->setContentsMargins(20, 10, 20, 10);
    bl->setSpacing(10);

    info_ = makeLabel(QStringLiteral("Выберите сборник"), QStringLiteral("muted"), false, bar);
    info_->setMinimumWidth(100);
    info_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    bl->addWidget(info_, 1);

    btnRead_ = makeButton(
        QStringLiteral("Читать"),
        [this]() {
            if (const auto plan = currentPlan(); plan.has_value()) {
                emit readPlanRequested(*plan);
            }
        },
        QStringLiteral("eye"), QStringLiteral("primary"),
        QStringLiteral("Открыть готовый сборник в читалке по карте страниц"), bar);

    btnOpen_ = makeButton(
        QStringLiteral("Открыть папку"),
        [this]() {
            if (const auto plan = currentPlan(); plan.has_value()) {
                emit openPlanRequested(*plan);
            }
        },
        QStringLiteral("open"), QStringLiteral("flat"),
        QStringLiteral("Открыть папку сборника в Проводнике Windows"), bar);

    btnEdit_ = makeButton(
        QStringLiteral("Добавить главы / Изменить"),
        [this]() {
            if (const auto plan = currentPlan(); plan.has_value()) {
                emit editPlanRequested(*plan);
            }
        },
        QStringLiteral("edit"), {}, {}, bar);

    btnRollback_ = makeButton(
        QStringLiteral("Откатить"),
        [this]() {
            if (const auto plan = currentPlan(); plan.has_value()) {
                emit rollbackRequested(*plan);
            }
        },
        QStringLiteral("reset"), QStringLiteral("flat"), {}, bar);

    btnForget_ = makeButton(
        QStringLiteral("Убрать из списка"),
        [this]() {
            if (const auto plan = currentPlan(); plan.has_value()) {
                emit forgetRequested(*plan);
            }
        },
        QStringLiteral("trash"), QStringLiteral("flat"),
        QStringLiteral("Отключить сборник от реестра без удаления файлов на диске"), bar);

    bl->addWidget(btnRead_);
    bl->addWidget(btnOpen_);
    bl->addWidget(btnEdit_);
    bl->addWidget(btnRollback_);
    bl->addWidget(btnForget_);
    layout->addWidget(bar);

    gridWrap_->setVisible(false);
    updateBar();
}

void ReadyView::setPlans(const std::vector<core::JsonObject>& plans) {
    plans_ = plans;
    std::sort(plans_.begin(), plans_.end(), [](const core::JsonObject& a, const core::JsonObject& b) {
        const QString aa = core::casefold(a.value(QStringLiteral("author")).toString());
        const QString ba = core::casefold(b.value(QStringLiteral("author")).toString());
        if (aa != ba) return aa < ba;
        return core::casefold(a.value(QStringLiteral("title")).toString()) <
               core::casefold(b.value(QStringLiteral("title")).toString());
    });

    countTag_->setText(QString::number(plans_.size()));
    emptyLabel_->setVisible(plans_.empty());
    gridWrap_->setVisible(!plans_.empty());
    grid_->clear();

    for (std::size_t i = 0; i < plans_.size(); ++i) {
        const core::JsonObject& plan = plans_[i];
        auto* cell = new QListWidgetItem();
        cell->setData(kRolePlanIndex, static_cast<int>(i));
        const QPixmap pix = loadReadyCardCover(plan);
        if (!pix.isNull()) {
            cell->setData(kRoleCoverPix, pix);
        }
        const QString rUid = core::readyCollectionReadingUid(plan.value(QStringLiteral("series")).toString());
        if (const auto it = readingStates_.constFind(rUid); it != readingStates_.constEnd()) {
            cell->setData(kRoleReadProgress, it->progressFraction());
        }
        const QString tipText = QStringLiteral("%1\n%2").arg(
            plan.value(QStringLiteral("title")).toString(), core::planPublishedPath(plan));
        cell->setToolTip(QStringLiteral("<div>") +
                         tipText.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")) +
                         QStringLiteral("</div>"));
        grid_->addItem(cell);
    }

    if (grid_->count() > 0) {
        grid_->setCurrentRow(0);
    }
    updateBar();
}

void ReadyView::setReadingStates(const QMap<QString, core::ReadingProgress>& readingStates) {
    readingStates_ = readingStates;
    for (int i = 0; i < grid_->count(); ++i) {
        QListWidgetItem* cell = grid_->item(i);
        const int idx = cell->data(kRolePlanIndex).toInt();
        if (idx >= 0 && static_cast<std::size_t>(idx) < plans_.size()) {
            const QString rUid = core::readyCollectionReadingUid(
                plans_[static_cast<std::size_t>(idx)].value(QStringLiteral("series")).toString());
            const auto it = readingStates_.constFind(rUid);
            cell->setData(kRoleReadProgress, it != readingStates_.constEnd() ? it->progressFraction() : 0.0);
        }
    }
    grid_->viewport()->update();
}

void ReadyView::setBackupSummary(const std::vector<core::BackupEntry>& backups) {
    backups_ = backups;
    backupBytes_ = 0;
    for (const auto& b : backups_) {
        backupBytes_ += b.bytes;
    }
    if (backups_.empty()) {
        btnBackups_->setText(QStringLiteral("Резервные копии: нет"));
        btnBackups_->setEnabled(false);
    } else {
        btnBackups_->setText(QStringLiteral("Очистить резервы · %1 (%2)")
                                 .arg(backups_.size())
                                 .arg(core::humanSize(backupBytes_)));
        btnBackups_->setEnabled(true);
    }
}

std::optional<core::JsonObject> ReadyView::currentPlan() const {
    QListWidgetItem* cell = grid_->currentItem();
    if (cell == nullptr) {
        return std::nullopt;
    }
    const int idx = cell->data(kRolePlanIndex).toInt();
    if (idx < 0 || static_cast<std::size_t>(idx) >= plans_.size()) {
        return std::nullopt;
    }
    return plans_[static_cast<std::size_t>(idx)];
}

void ReadyView::updateBar() {
    const auto plan = currentPlan();
    const bool has = plan.has_value();
    const bool canRollback = has && !plan->value(QStringLiteral("base")).toString().isEmpty() &&
                             core::planBackupExists(*plan);
    btnRead_->setEnabled(has);
    btnPhone_->setEnabled(has);
    btnPdf_->setEnabled(has);
    btnOpen_->setEnabled(has);
    btnEdit_->setEnabled(has);
    btnRollback_->setEnabled(canRollback);
    btnForget_->setEnabled(has);

    if (!has) {
        info_->setText(QStringLiteral("Выберите сборник"));
        info_->setToolTip(QString());
        return;
    }
    const QString shownPath = core::planPublishedPath(*plan);
    const qint64 sz = plan->value(QStringLiteral("size")).toInt64(0);
    info_->setText(QStringLiteral("%1   ·   %2").arg(shownPath, core::humanSize(sz)));
    info_->setToolTip(shownPath);
}

void ReadyView::showContextMenu(const QPoint& pos) {
    QListWidgetItem* cell = grid_->itemAt(pos);
    if (cell == nullptr) {
        return;
    }
    grid_->setCurrentItem(cell);
    const auto planOpt = currentPlan();
    if (!planOpt.has_value()) {
        return;
    }
    const core::JsonObject plan = *planOpt;
    const QString shownPath = core::planPublishedPath(plan);
    const bool canRollback = !plan.value(QStringLiteral("base")).toString().isEmpty() &&
                             core::planBackupExists(plan);

    QMenu menu(this);
    menu.addAction(svgIcon(QStringLiteral("eye")), QStringLiteral("Читать сборник"),
                   [this, plan]() { emit readPlanRequested(plan); });
    menu.addAction(QStringLiteral("Читать на телефоне…"),
                   [this, plan]() { emit phoneReadRequested(plan); });
    menu.addAction(QStringLiteral("Экспорт в PDF…"),
                   [this, plan]() { emit exportPdfRequested(plan); });
    menu.addAction(svgIcon(QStringLiteral("open")), QStringLiteral("Открыть папку сборника"),
                   [this, plan]() { emit openPlanRequested(plan); });
    menu.addAction(svgIcon(QStringLiteral("graph")), QStringLiteral("Связи (граф продолжений)"),
                   [this, plan]() { emit openRelationsRequested(plan); });
    menu.addAction(svgIcon(QStringLiteral("folder")), QStringLiteral("Показать в Проводнике"),
                   [this, plan]() { emit revealPlanRequested(plan); });
    menu.addAction(svgIcon(QStringLiteral("edit")), QStringLiteral("Добавить главы / Изменить сборку"),
                   [this, plan]() { emit editPlanRequested(plan); });
    if (canRollback) {
        menu.addAction(svgIcon(QStringLiteral("reset")), QStringLiteral("Откатить к прошлой версии"),
                       [this, plan]() { emit rollbackRequested(plan); });
    }
    menu.addAction(QStringLiteral("Копировать путь"), [shownPath]() {
        if (QClipboard* cb = QApplication::clipboard()) {
            cb->setText(shownPath);
        }
    });
    menu.addSeparator();
    menu.addAction(QStringLiteral("Убрать из списка (папку оставить)"),
                   [this, plan]() { emit forgetRequested(plan); });
    menu.addAction(svgIcon(QStringLiteral("trash"), QString::fromUtf8(kColorDanger)),
                   QStringLiteral("Удалить папку сборника в Корзину…"),
                   [this, plan]() { emit deletePlanRequested(plan); });
    menu.exec(grid_->viewport()->mapToGlobal(pos));
}

}  // namespace mma::ui
