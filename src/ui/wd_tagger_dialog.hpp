#pragma once

#include "core/models.hpp"
#include "core/storage.hpp"
#include "core/wd_tagger.hpp"

#include <QCheckBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>

#include <vector>

namespace mma::ui {

/// Offline WD-Tagger v3 review dialog (J06): shows confidence, active threshold, and source
/// of every suggested tag; supports batch confirm, batch reject (ban), atomic undo, and
/// displays preserved manual tags and saved bans. Never uses network.
class WdTaggerDialog : public QDialog {
    Q_OBJECT

public:
    WdTaggerDialog(core::Store& store,
                   const QString& moduleDir,
                   const std::vector<core::Item>& items,
                   core::WdInferPageFn inferFn = {},
                   QWidget* parent = nullptr);

    /// Run local offline WD-Tagger v3 suggestion over the configured items.
    bool runSuggestions();

    /// Update general tag confidence threshold (0.05..0.99) and refresh visible rows immediately.
    void setGeneralThreshold(double threshold);

    /// Select or deselect all visible suggestion rows.
    void setAllRowsChecked(bool checked);

    /// Batch-confirm all checked suggestions (persists tags + provenance; pushes undo snapshot).
    core::WdTagBatchResult acceptChecked();

    /// Batch-reject (ban) all checked suggestions (persists bans, protects manual tags; pushes undo snapshot).
    core::WdTagBatchResult rejectChecked();

    /// Atomically undo the most recent batch confirm or reject.
    bool undoLastBatch();

    bool hadChanges() const noexcept { return hadChanges_; }
    bool canUndo() const noexcept { return !undoStack_.empty(); }
    const std::vector<core::WdTagSuggestion>& visibleSuggestions() const noexcept { return visible_; }

    QLabel* statusLabel() const noexcept { return statusLabel_; }
    QDoubleSpinBox* thresholdSpin() const noexcept { return thresholdSpin_; }
    QCheckBox* includeCharactersCheck() const noexcept { return includeCharsCheck_; }
    QTableWidget* table() const noexcept { return table_; }
    QPlainTextEdit* provenanceView() const noexcept { return provenanceView_; }
    QPushButton* acceptButton() const noexcept { return acceptBtn_; }
    QPushButton* rejectButton() const noexcept { return rejectBtn_; }
    QPushButton* undoButton() const noexcept { return undoBtn_; }

private:
    void rebuildVisibleTable();
    void refreshProvenanceView();
    void updateActionButtons();
    std::vector<core::WdTagBatchDecision> collectCheckedDecisions() const;

    core::Store& store_;
    QString moduleDir_;
    std::vector<core::Item> items_;
    core::WdInferPageFn inferFn_;

    core::WdTaggerOptions options_;
    std::vector<core::WdTagSuggestion> allScored_;
    std::vector<core::WdTagSuggestion> visible_;
    std::vector<core::WdTagUndoSnapshot> undoStack_;
    bool hadChanges_ = false;

    QLabel* statusLabel_ = nullptr;
    QDoubleSpinBox* thresholdSpin_ = nullptr;
    QCheckBox* includeCharsCheck_ = nullptr;
    QTableWidget* table_ = nullptr;
    QPlainTextEdit* provenanceView_ = nullptr;
    QPushButton* selectAllBtn_ = nullptr;
    QPushButton* selectNoneBtn_ = nullptr;
    QPushButton* acceptBtn_ = nullptr;
    QPushButton* rejectBtn_ = nullptr;
    QPushButton* undoBtn_ = nullptr;
};

}  // namespace mma::ui
