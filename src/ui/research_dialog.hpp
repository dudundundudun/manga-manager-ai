#pragma once

#include "core/ai_models.hpp"
#include "core/catalog.hpp"
#include "core/models.hpp"
#include "core/research.hpp"
#include "core/storage.hpp"

#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QString>
#include <QTableWidget>

#include <vector>

namespace mma::ui {

struct ManualTocOutcome {
    bool applied = false;
    QString title;
    QString author;
    std::vector<core::Item> orderedItems;
};

/// Offline manual TOC / catalog ordering dialog (D07, mirrors ui/research.py without AI/network).
/// Allows selecting a built-in/saved catalog or pasting a custom numbered/flexible chapter list,
/// matches against local library items, lets the user pick editions per position, and applies or cancels cleanly.
class ManualTocDialog : public QDialog {
    Q_OBJECT

public:
    ManualTocDialog(const std::vector<core::Item>& allItems,
                    core::Store* store,
                    const QString& initialTitle = {},
                    const QString& initialAuthor = {},
                    QWidget* parent = nullptr);

    /// Match the currently entered TOC text against library items without AI and populate the review table.
    bool runMatch();

    /// Match using the currently selected local GGUF model (`core::investigateWithModel`), persisting selection.
    bool runMatchWithAi();

    /// Currently chosen local model profile + path from `modelPicker`.
    core::LocalModel selectedLocalModel() const;

    /// Validate current row selections (no duplicate UID/digest, >= 1 item) and accept.
    bool applySelectedOrder();

    const ManualTocOutcome& outcome() const noexcept { return outcome_; }
    QString lastError() const { return lastError_; }

    QComboBox* catalogSelector() const noexcept { return catalogCombo_; }
    QLineEdit* titleEdit() const noexcept { return titleEdit_; }
    QLineEdit* authorEdit() const noexcept { return authorEdit_; }
    QComboBox* unitCombo() const noexcept { return unitCombo_; }
    QPlainTextEdit* tocEdit() const noexcept { return tocEdit_; }
    QComboBox* modelPicker() const noexcept { return modelPicker_; }
    QLineEdit* modelPathEdit() const noexcept { return modelPathEdit_; }
    QPushButton* matchAiButton() const noexcept { return matchAiBtn_; }
    QLabel* partInfoLabel() const noexcept { return partInfoLabel_; }
    QTableWidget* reviewTable() const noexcept { return table_; }
    QPushButton* matchButton() const noexcept { return matchBtn_; }
    QPushButton* applyButton() const noexcept { return applyBtn_; }
    QPushButton* cancelButton() const noexcept { return cancelBtn_; }
    QLabel* summaryLabel() const noexcept { return summaryLabel_; }

    /// Programmatic helper for tests and UI: choose edition index (0 = skip, 1..N = candidate) for row.
    void setRowChoice(int row, int comboIndex);
    int rowCount() const;
    int matchedRowCount() const;

private:
    void loadCatalogPreset(int index);
    void switchModelProfile();
    void rememberModelPath();
    void persistLocalModelPrefs();
    bool executeMatchInternal(const std::optional<core::LocalModel>& model);
    void populateTable(const QStringList& tocTitles,
                       const std::vector<std::vector<core::ResearchCandidate>>& rows,
                       const QString& unit);
    void refreshSelectionSummary();
    std::vector<core::Item> collectSelectedItems(bool* hasDuplicateOut = nullptr) const;

    std::vector<core::Item> allItems_;
    core::Store* store_ = nullptr;
    std::vector<core::Catalog> catalogs_;
    QMap<QString, QString> modelPaths_;
    std::vector<std::vector<core::ResearchCandidate>> currentRows_;
    std::vector<QComboBox*> rowCombos_;
    QStringList currentTitles_;
    ManualTocOutcome outcome_;
    QString lastError_;

    QComboBox* catalogCombo_ = nullptr;
    QLineEdit* titleEdit_ = nullptr;
    QComboBox* unitCombo_ = nullptr;
    QLineEdit* authorEdit_ = nullptr;
    QPlainTextEdit* tocEdit_ = nullptr;
    QComboBox* modelPicker_ = nullptr;
    QLineEdit* modelPathEdit_ = nullptr;
    QLabel* partInfoLabel_ = nullptr;
    QPushButton* matchBtn_ = nullptr;
    QPushButton* matchAiBtn_ = nullptr;
    QTableWidget* table_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    QLabel* summaryLabel_ = nullptr;
    QPushButton* applyBtn_ = nullptr;
    QPushButton* cancelBtn_ = nullptr;
};

}  // namespace mma::ui
