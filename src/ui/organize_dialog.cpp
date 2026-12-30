#include "ui/organize_dialog.hpp"

#include "core/diagnostics.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QTableWidgetItem>
#include <QVBoxLayout>

namespace mma::ui {

OrganizeDialog::OrganizeDialog(const std::vector<core::Item>& items,
                               const QStringList& sources,
                               const QString& initialTarget,
                               const QString& appDir,
                               core::Store* store,
                               QWidget* parent)
    : QDialog(parent), items_(items), sources_(sources), appDir_(appDir), store_(store) {
    setWindowTitle(QStringLiteral("Разложить по папкам"));
    setMinimumWidth(860);
    resize(1040, 640);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(12);
    layout->addWidget(makeLabel(QStringLiteral("Разложить по папкам"), QStringLiteral("headline"), false, this));
    layout->addWidget(makeLabel(
        QStringLiteral("Каждое издание получит отдельную папку. Снимите отметки с ненужных вариантов. "
                       "Двойной щелчок по имени позволяет его исправить."),
        QStringLiteral("muted"), true, this));

    // Mode & helper controls
    auto* ctrlRow = new QHBoxLayout();
    ctrlRow->setSpacing(8);
    modeCombo_ = new QComboBox(this);
    modeCombo_->addItems({QStringLiteral("По автору"), QStringLiteral("По группе перевода")});
    int savedMode = 0;
    if (store_ != nullptr && !store_->isClosed()) {
        if (const auto v = store_->get(QStringLiteral("organize_mode")); v.has_value()) {
            savedMode = static_cast<int>(v->toInt64(0));
        }
    }
    modeCombo_->setCurrentIndex((savedMode == 1) ? 1 : 0);

    fallbackEdit_ = new QLineEdit(this);
    fallbackEdit_->setPlaceholderText(QStringLiteral("Имя для пустых строк"));

    ctrlRow->addWidget(modeCombo_);
    ctrlRow->addWidget(fallbackEdit_, 1);
    ctrlRow->addWidget(makeButton(
        QStringLiteral("Заполнить пустые"),
        [this]() { fillEmptyWithFallback(fallbackEdit_->text()); }, {}, {}, {}, this));
    ctrlRow->addWidget(makeButton(
        QStringLiteral("Из имени источника"),
        [this]() { fillEmptyFromSourceRoot(); }, {}, {},
        QStringLiteral("Взять имя папки библиотеки для пустых строк"), this));
    ctrlRow->addWidget(makeButton(
        QStringLiteral("Все"), [this]() { selectAllRows(true); }, {}, QStringLiteral("flat"), {}, this));
    ctrlRow->addWidget(makeButton(
        QStringLiteral("Снять все"), [this]() { selectAllRows(false); }, {}, QStringLiteral("flat"), {}, this));
    layout->addLayout(ctrlRow);

    // Table
    table_ = new QTableWidget(static_cast<int>(items_.size()), 4, this);
    table_->setHorizontalHeaderLabels({
        QStringLiteral("Серия"),
        QStringLiteral("Папка источника"),
        QStringLiteral("Имя для раскладки"),
        QStringLiteral("Будущий путь"),
    });
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setDefaultSectionSize(34);
    table_->setShowGrid(false);
    table_->setAlternatingRowColors(true);
    table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    table_->setColumnWidth(0, 185);
    table_->setColumnWidth(1, 190);
    table_->setColumnWidth(2, 185);

    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        const core::Item& it = items_[static_cast<std::size_t>(i)];
        const QString reason = core::organizeBlockedReason(it);
        const QString cols[4] = {it.title, core::winFileName(it.path), QString(), QString()};
        for (int c = 0; c < 4; ++c) {
            auto* cell = new QTableWidgetItem(cols[c]);
            if (c != 2) {
                cell->setFlags(cell->flags() & ~Qt::ItemIsEditable);
            }
            if (c == 0) {
                cell->setCheckState(reason.isEmpty() ? Qt::Checked : Qt::Unchecked);
            }
            if (!reason.isEmpty()) {
                cell->setFlags(cell->flags() & ~Qt::ItemIsEnabled);
            }
            cell->setToolTip(reason.isEmpty() ? it.path : reason);
            table_->setItem(i, c, cell);
        }
    }
    layout->addWidget(table_, 1);

    // Target row
    auto* targetRow = new QHBoxLayout();
    targetRow->setSpacing(8);
    targetEdit_ = new QLineEdit(initialTarget, this);
    targetEdit_->setReadOnly(true);
    targetEdit_->setPlaceholderText(QStringLiteral("Выберите отдельную папку вне источников"));
    targetRow->addWidget(targetEdit_, 1);
    targetRow->addWidget(makeButton(
        QStringLiteral("Куда сохранить"),
        [this]() {
            const QString chosen =
                browseHook_ ? browseHook_()
                            : QFileDialog::getExistingDirectory(this, QStringLiteral("Папка вне источников"));
            if (!chosen.trimmed().isEmpty()) {
                setTargetDir(chosen.trimmed());
            }
        },
        QStringLiteral("folder"), {}, {}, this));
    layout->addLayout(targetRow);

    // Footer
    auto* footer = new QHBoxLayout();
    footer->setSpacing(10);
    summaryLabel_ = makeLabel({}, QStringLiteral("muted"), true, this);
    footer->addWidget(summaryLabel_, 1);
    cancelBtn_ = makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, QStringLiteral("flat"), {}, this);
    applyBtn_ = makeButton(
        QStringLiteral("Скопировать"), [this]() { validateAndAccept(); },
        QStringLiteral("folder"), QStringLiteral("primary"), {}, this);
    footer->addWidget(cancelBtn_);
    footer->addWidget(applyBtn_);
    layout->addLayout(footer);

    connect(modeCombo_, &QComboBox::currentIndexChanged, this, [this](int) { populateMode(); });
    connect(table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* cell) {
        if (cell != nullptr && cell->column() == 2) {
            const int k = modeCombo_->currentIndex();
            edits_[static_cast<std::size_t>(k)][cell->row()] = cell->text();
        }
        recomputePaths();
    });

    populateMode();
}

void OrganizeDialog::setTargetDir(const QString& dir) {
    targetEdit_->setText(core::normalizeWinPath(dir));
    recomputePaths();
}

void OrganizeDialog::setModeIndex(int modeIndex) {
    modeCombo_->setCurrentIndex((modeIndex == 1) ? 1 : 0);
}

void OrganizeDialog::fillEmptyWithFallback(const QString& text) {
    const int k = modeCombo_->currentIndex();
    const QString clean = text.trimmed();
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        if (table_->item(i, 2)->text().trimmed().isEmpty() &&
            core::organizeBlockedReason(items_[static_cast<std::size_t>(i)]).isEmpty()) {
            edits_[static_cast<std::size_t>(k)][i] = clean;
        }
    }
    populateMode();
}

void OrganizeDialog::fillEmptyFromSourceRoot() {
    const int k = modeCombo_->currentIndex();
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        const core::Item& it = items_[static_cast<std::size_t>(i)];
        if (table_->item(i, 2)->text().trimmed().isEmpty() && core::organizeBlockedReason(it).isEmpty()) {
            edits_[static_cast<std::size_t>(k)][i] = core::winFileName(it.root);
        }
    }
    populateMode();
}

void OrganizeDialog::selectAllRows(bool checked) {
    table_->blockSignals(true);
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        if (core::organizeBlockedReason(items_[static_cast<std::size_t>(i)]).isEmpty()) {
            table_->item(i, 0)->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
        }
    }
    table_->blockSignals(false);
    recomputePaths();
}

void OrganizeDialog::populateMode() {
    table_->blockSignals(true);
    const int k = modeCombo_->currentIndex();
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        const core::Item& it = items_[static_cast<std::size_t>(i)];
        const auto edIt = edits_[static_cast<std::size_t>(k)].find(i);
        const QString val = (edIt != edits_[static_cast<std::size_t>(k)].end())
                                ? edIt->second
                                : (k == 1 ? it.translator : it.author);
        table_->item(i, 2)->setText(val);
    }
    table_->blockSignals(false);
    recomputePaths();
}

void OrganizeDialog::recomputePaths() {
    table_->blockSignals(true);
    chosen_.clear();
    problemCount_ = 0;

    QHash<QString, int> counts;
    std::vector<QString> relPaths(items_.size());
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        core::OrganizeEntry entry{items_[static_cast<std::size_t>(i)], table_->item(i, 2)->text()};
        QString rel;
        try {
            rel = entry.relativePath();
        } catch (const std::exception&) {
            rel.clear();
        }
        relPaths[static_cast<std::size_t>(i)] = rel;
        if (table_->item(i, 0)->checkState() == Qt::Checked) {
            chosen_.push_back(std::move(entry));
            if (!rel.isEmpty()) {
                counts[core::winPathKey(rel)] += 1;
            }
        }
    }

    qint64 totalBytes = 0;
    for (const auto& e : chosen_) {
        totalBytes += e.item.totalSize();
    }

    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        const QString& rel = relPaths[static_cast<std::size_t>(i)];
        const bool included = (table_->item(i, 0)->checkState() == Qt::Checked);
        QString reason = core::organizeBlockedReason(items_[static_cast<std::size_t>(i)]);
        if (included && rel.isEmpty()) {
            reason = QStringLiteral("Укажите корректное имя");
        } else if (included && counts.value(core::winPathKey(rel), 0) > 1) {
            reason = QStringLiteral("Совпадение путей • уточните имя");
        }
        if (included && !reason.isEmpty()) {
            ++problemCount_;
        }
        QTableWidgetItem* pathCell = table_->item(i, 3);
        pathCell->setText(!reason.isEmpty() ? reason : (!rel.isEmpty() ? rel : QStringLiteral("—")));
        pathCell->setToolTip(!reason.isEmpty() ? reason : rel);
        pathCell->setForeground(QColor(!reason.isEmpty() ? kColorGold : kColorMint));
    }

    table_->blockSignals(false);
    summaryLabel_->setText(
        QStringLiteral("Выбрано • %1 из %2    /    %3    /    Требуют правки • %4")
            .arg(chosen_.size())
            .arg(items_.size())
            .arg(core::humanSize(totalBytes))
            .arg(problemCount_));
    applyBtn_->setEnabled(!chosen_.empty() && problemCount_ == 0 && !targetEdit_->text().trimmed().isEmpty());
}

bool OrganizeDialog::validateAndAccept() {
    validationError_.clear();
    recomputePaths();
    if (chosen_.empty() || problemCount_ > 0) {
        validationError_ = QStringLiteral("Исправьте отмеченные строки перед раскладкой.");
        return false;
    }
    const QString target = targetEdit_->text().trimmed();
    try {
        const core::ValidatedDirs vd = core::validateDirs(sources_, target, appDir_);
        if (vd.output.isEmpty()) {
            throw mma::diag::AppError("Для раскладки нужна папка вне библиотеки", "ValueError");
        }
        for (const QString& r : vd.roots) {
            if (core::isRelativeTo(vd.output, r) || core::isRelativeTo(r, vd.output)) {
                throw mma::diag::AppError("Для раскладки нужна папка вне библиотеки", "ValueError");
            }
        }
        if (store_ != nullptr && !store_->isClosed()) {
            store_->set(QStringLiteral("organize_mode"), core::JsonValue(modeCombo_->currentIndex()));
        }
        outcome_.accepted = true;
        outcome_.entries = chosen_;
        outcome_.targetDir = vd.output;
        outcome_.modeIndex = modeCombo_->currentIndex();
        accept();
        return true;
    } catch (const std::exception& exc) {
        validationError_ = QString::fromUtf8(exc.what());
        return false;
    }
}

}  // namespace mma::ui
