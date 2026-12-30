#include "ui/wd_tagger_dialog.hpp"

#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace mma::ui {

WdTaggerDialog::WdTaggerDialog(core::Store& store,
                               const QString& moduleDir,
                               const std::vector<core::Item>& items,
                               core::WdInferPageFn inferFn,
                               QWidget* parent)
    : QDialog(parent),
      store_(store),
      moduleDir_(moduleDir),
      items_(items),
      inferFn_(std::move(inferFn)) {
    setWindowTitle(QStringLiteral("Локальные теги · WD-Tagger v3"));
    resize(860, 620);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);

    layout->addWidget(makeLabel(
        QStringLiteral("Предложения локальных тегов WD-Tagger v3 (%1 работ)")
            .arg(items_.size()),
        QStringLiteral("title"), false, this));

    statusLabel_ = makeLabel(
        QStringLiteral("Работает полностью локально без сети. Ручные теги и запреты сохраняются."),
        QStringLiteral("muted"), true, this);
    statusLabel_->setTextFormat(Qt::PlainText);
    layout->addWidget(statusLabel_);

    // Threshold & category controls
    auto* filterRow = new QHBoxLayout();
    filterRow->setSpacing(10);
    filterRow->addWidget(makeLabel(QStringLiteral("Порог уверенности:"), QStringLiteral("muted"), false, this));

    thresholdSpin_ = new QDoubleSpinBox(this);
    thresholdSpin_->setRange(10.0, 95.0);
    thresholdSpin_->setSingleStep(5.0);
    thresholdSpin_->setDecimals(0);
    thresholdSpin_->setSuffix(QStringLiteral(" %"));
    thresholdSpin_->setValue(std::round(options_.generalThreshold * 100.0));
    filterRow->addWidget(thresholdSpin_);

    includeCharsCheck_ = new QCheckBox(QStringLiteral("Включать теги персонажей"), this);
    includeCharsCheck_->setChecked(options_.includeCharacters);
    filterRow->addWidget(includeCharsCheck_);
    filterRow->addStretch(1);

    selectAllBtn_ = makeButton(
        QStringLiteral("Выбрать все"), [this]() { setAllRowsChecked(true); }, {}, QStringLiteral("flat"), {}, this);
    selectNoneBtn_ = makeButton(
        QStringLiteral("Снять выбор"), [this]() { setAllRowsChecked(false); }, {}, QStringLiteral("flat"), {}, this);
    filterRow->addWidget(selectAllBtn_);
    filterRow->addWidget(selectNoneBtn_);
    layout->addLayout(filterRow);

    // Suggestions table with visible confidence, threshold, and provenance source
    table_ = new QTableWidget(0, 5, this);
    table_->setHorizontalHeaderLabels({
        QStringLiteral("Работа"),
        QStringLiteral("Тег"),
        QStringLiteral("Уверенность и порог"),
        QStringLiteral("Источник"),
        QStringLiteral("Тип"),
    });
    table_->horizontalHeader()->setStretchLastSection(false);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    layout->addWidget(table_, 2);

    // Batch actions row
    auto* batchRow = new QHBoxLayout();
    batchRow->setSpacing(8);
    acceptBtn_ = makeButton(
        QStringLiteral("Подтвердить выбранные"),
        [this]() { (void)acceptChecked(); },
        QStringLiteral("check"), QStringLiteral("primary"),
        QStringLiteral("Добавить отмеченные теги в карточки, сохранив все ручные теги"), this);
    rejectBtn_ = makeButton(
        QStringLiteral("Отклонить и запретить"),
        [this]() { (void)rejectChecked(); },
        QStringLiteral("trash"), QStringLiteral("flat"),
        QStringLiteral("Отклонить отмеченные теги и запомнить запрет, чтобы модель больше их не предлагала"), this);
    undoBtn_ = makeButton(
        QStringLiteral("Отменить последнее действие"),
        [this]() { (void)undoLastBatch(); },
        {}, QStringLiteral("flat"),
        QStringLiteral("Вернуть теги и запреты к состоянию до последнего подтверждения или отклонения"), this);
    batchRow->addWidget(acceptBtn_);
    batchRow->addWidget(rejectBtn_);
    batchRow->addWidget(undoBtn_);
    batchRow->addStretch(1);
    batchRow->addWidget(makeButton(
        QStringLiteral("Закрыть"), [this]() { accept(); }, {}, QStringLiteral("flat"), {}, this));
    layout->addLayout(batchRow);

    // Preserved manual tags, accepted sources & saved bans
    layout->addWidget(makeLabel(
        QStringLiteral("Сохранённые теги (с источником) и запреты по работам"),
        QStringLiteral("section"), false, this));
    provenanceView_ = new QPlainTextEdit(this);
    provenanceView_->setReadOnly(true);
    provenanceView_->setFixedHeight(130);
    layout->addWidget(provenanceView_, 1);

    connect(thresholdSpin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double pct) {
        options_.generalThreshold = std::clamp(pct / 100.0, 0.05, 0.99);
        rebuildVisibleTable();
    });
    connect(includeCharsCheck_, &QCheckBox::toggled, this, [this](bool on) {
        options_.includeCharacters = on;
        rebuildVisibleTable();
    });
    connect(table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (item && item->column() == 0) {
            updateActionButtons();
        }
    });

    refreshProvenanceView();
    updateActionButtons();
}

bool WdTaggerDialog::runSuggestions() {
    const auto res = core::suggestWdTagsForItems(store_, moduleDir_, items_, options_, {}, inferFn_);
    if (!res.ok) {
        allScored_.clear();
        visible_.clear();
        rebuildVisibleTable();
        statusLabel_->setText(QStringLiteral("WD-Tagger v3 недоступен: %1").arg(res.error));
        return false;
    }
    allScored_ = res.allScored;
    rebuildVisibleTable();
    statusLabel_->setText(
        QStringLiteral("Локальный WD-Tagger v3 (%1) · сеть не используется · предложений при пороге %2%: %3")
            .arg(res.activeProvider.isEmpty() ? QStringLiteral("локально") : res.activeProvider)
            .arg(static_cast<int>(std::round(options_.generalThreshold * 100.0)))
            .arg(visible_.size()));
    return true;
}

void WdTaggerDialog::setGeneralThreshold(double threshold) {
    const double clamped = std::clamp(threshold, 0.05, 0.99);
    options_.generalThreshold = clamped;
    if (thresholdSpin_) {
        const QSignalBlocker b(thresholdSpin_);
        thresholdSpin_->setValue(std::round(clamped * 100.0));
    }
    rebuildVisibleTable();
}

void WdTaggerDialog::setAllRowsChecked(bool checked) {
    if (!table_) return;
    const QSignalBlocker b(table_);
    for (int r = 0; r < table_->rowCount(); ++r) {
        if (auto* item = table_->item(r, 0)) {
            item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
        }
    }
    updateActionButtons();
}

std::vector<core::WdTagBatchDecision> WdTaggerDialog::collectCheckedDecisions() const {
    std::vector<core::WdTagBatchDecision> out;
    if (!table_) return out;
    for (int r = 0; r < table_->rowCount() && static_cast<std::size_t>(r) < visible_.size(); ++r) {
        const QTableWidgetItem* first = table_->item(r, 0);
        if (!first || first->checkState() != Qt::Checked) continue;
        const auto& s = visible_[static_cast<std::size_t>(r)];
        out.push_back(core::WdTagBatchDecision{s.uid, s.tag, s.confidence, s.thresholdUsed, s.source});
    }
    return out;
}

core::WdTagBatchResult WdTaggerDialog::acceptChecked() {
    const auto chosen = collectCheckedDecisions();
    if (chosen.empty()) return {};
    const auto res = core::applyWdTagBatch(store_, chosen, {});
    if (!res.undo.empty()) {
        undoStack_.push_back(res.undo);
        hadChanges_ = true;
    }
    // Remove accepted pairs from active proposals so the user sees what remains.
    allScored_.erase(
        std::remove_if(allScored_.begin(), allScored_.end(), [&](const core::WdTagSuggestion& s) {
            return std::any_of(chosen.begin(), chosen.end(), [&](const core::WdTagBatchDecision& d) {
                return d.uid == s.uid && d.tag.compare(s.tag, Qt::CaseInsensitive) == 0;
            });
        }),
        allScored_.end());
    rebuildVisibleTable();
    refreshProvenanceView();
    statusLabel_->setText(
        QStringLiteral("Подтверждено тегов: %1 (ручные теги сохранены). Можно отменить кнопкой «Отменить последнее действие».")
            .arg(res.acceptedCount));
    return res;
}

core::WdTagBatchResult WdTaggerDialog::rejectChecked() {
    const auto chosen = collectCheckedDecisions();
    if (chosen.empty()) return {};
    const auto res = core::applyWdTagBatch(store_, {}, chosen);
    if (!res.undo.empty()) {
        undoStack_.push_back(res.undo);
        hadChanges_ = true;
    }
    allScored_.erase(
        std::remove_if(allScored_.begin(), allScored_.end(), [&](const core::WdTagSuggestion& s) {
            return std::any_of(chosen.begin(), chosen.end(), [&](const core::WdTagBatchDecision& d) {
                return d.uid == s.uid && d.tag.compare(s.tag, Qt::CaseInsensitive) == 0;
            });
        }),
        allScored_.end());
    rebuildVisibleTable();
    refreshProvenanceView();
    statusLabel_->setText(
        QStringLiteral("Отклонено и добавлено в запреты: %1 (ручные теги не затронуты).")
            .arg(res.rejectedCount));
    return res;
}

bool WdTaggerDialog::undoLastBatch() {
    if (undoStack_.empty()) return false;
    const core::WdTagUndoSnapshot snap = std::move(undoStack_.back());
    undoStack_.pop_back();
    core::undoWdTagBatch(store_, snap);
    hadChanges_ = true;
    if (inferFn_) {
        (void)runSuggestions();
    } else {
        rebuildVisibleTable();
    }
    refreshProvenanceView();
    statusLabel_->setText(QStringLiteral("Последнее пакетное действие отменено; теги и запреты восстановлены."));
    return true;
}

void WdTaggerDialog::rebuildVisibleTable() {
    visible_ = core::filterWdTagSuggestions(allScored_, options_);
    if (!table_) return;

    const QSignalBlocker b(table_);
    table_->setRowCount(static_cast<int>(visible_.size()));
    for (int r = 0; r < static_cast<int>(visible_.size()); ++r) {
        const auto& s = visible_[static_cast<std::size_t>(r)];
        auto* workItem = new QTableWidgetItem(s.itemTitle);
        workItem->setFlags(workItem->flags() | Qt::ItemIsUserCheckable);
        workItem->setCheckState(Qt::Checked);
        table_->setItem(r, 0, workItem);

        table_->setItem(r, 1, new QTableWidgetItem(s.tag));
        table_->setItem(r, 2, new QTableWidgetItem(
            QStringLiteral("%1% (порог %2%)")
                .arg(static_cast<int>(std::round(s.confidence * 100.0)))
                .arg(static_cast<int>(std::round(s.thresholdUsed * 100.0)))));
        table_->setItem(r, 3, new QTableWidgetItem(s.source));
        table_->setItem(r, 4, new QTableWidgetItem(
            s.category == 4 ? QStringLiteral("Персонаж") : QStringLiteral("Общий")));
    }
    updateActionButtons();
}

void WdTaggerDialog::refreshProvenanceView() {
    if (!provenanceView_) return;
    QStringList lines;
    for (const core::Item& it : items_) {
        const QString title = it.title.isEmpty() ? core::winFileName(it.path) : it.title;
        const auto prov = core::itemTagProvenance(store_, it.uid);
        const auto gov = core::loadWdTagGovernance(store_, it.uid);

        QStringList tagParts;
        for (const auto& p : prov) {
            if (p.isManual) {
                tagParts.append(QStringLiteral("%1 [%2]").arg(p.tag, p.source));
            } else {
                tagParts.append(QStringLiteral("%1 [%2 · %3%, порог %4%]")
                                    .arg(p.tag, p.source)
                                    .arg(static_cast<int>(std::round(p.confidence * 100.0)))
                                    .arg(static_cast<int>(std::round(p.threshold * 100.0))));
            }
        }
        QString line = QStringLiteral("%1 — теги: %2")
                           .arg(title, tagParts.isEmpty() ? QStringLiteral("нет") : tagParts.join(QStringLiteral(", ")));
        if (!gov.bannedTags.isEmpty()) {
            line.append(QStringLiteral(" | запреты: %1").arg(gov.bannedTags.join(QStringLiteral(", "))));
        }
        lines.append(line);
    }
    provenanceView_->setPlainText(lines.join(QLatin1Char('\n')));
}

void WdTaggerDialog::updateActionButtons() {
    const bool anyChecked = !collectCheckedDecisions().empty();
    if (acceptBtn_) acceptBtn_->setEnabled(anyChecked);
    if (rejectBtn_) rejectBtn_->setEnabled(anyChecked);
    if (undoBtn_) undoBtn_->setEnabled(!undoStack_.empty());
    if (selectAllBtn_) selectAllBtn_->setEnabled(!visible_.empty());
    if (selectNoneBtn_) selectNoneBtn_->setEnabled(!visible_.empty());
}

}  // namespace mma::ui
