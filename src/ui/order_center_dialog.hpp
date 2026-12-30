#pragma once

#include "core/authors.hpp"
#include "core/duplicate_cleanup.hpp"
#include "core/duplicates.hpp"
#include "core/jp_authors.hpp"
#include "core/models.hpp"
#include "core/storage.hpp"
#include "ui/version_stack.hpp"

#include <QDialog>
#include <QLabel>
#include <QListWidget>
#include <QMap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QString>
#include <QTabWidget>

#include <vector>

namespace mma::ui {

/// Aggregated hygiene / order report across all 5 categories of «Центр порядка» (D13).
struct OrderCenterSummary {
    std::vector<core::DuplicateAuthorPair> duplicateAuthors;
    std::vector<core::JpLatinAuthorPair> jpLatinAuthors;
    std::vector<core::TitleAuthorSuggestion> authorSuggestions;
    std::vector<core::Item> unassignedNoSuggestion;
    core::ExactCopyReport exactCopies;
    std::vector<VersionStackGroup> versionStacks;
    std::vector<core::Item> untaggedItems;

    int similarAuthorsCount() const noexcept {
        return static_cast<int>(duplicateAuthors.size() + jpLatinAuthors.size());
    }
    int unassignedCount() const noexcept {
        return static_cast<int>(authorSuggestions.size() + unassignedNoSuggestion.size());
    }
    int exactCopiesCount() const noexcept { return static_cast<int>(exactCopies.groups.size()); }
    int versionStacksCount() const noexcept { return static_cast<int>(versionStacks.size()); }
    int untaggedCount() const noexcept { return static_cast<int>(untaggedItems.size()); }

    int totalCount() const noexcept {
        return similarAuthorsCount() + unassignedCount() + exactCopiesCount() + versionStacksCount() + untaggedCount();
    }
};

/// Compute the 5-section Order Center summary without modifying any files on disk.
OrderCenterSummary buildOrderCenterSummary(const std::vector<core::Item>& items,
                                           const core::DecisionsMap& decisions,
                                           const QMap<QString, core::WorkMeta>& workMeta,
                                           core::Store* store = nullptr);

/// Confirmed batch of user-checked metadata fixes selected in OrderCenterDialog.
/// File deletion of exact copies is strictly NOT performed here (reserved for E10).
struct OrderCenterPlan {
    std::vector<core::DuplicateAuthorPair> mergesToApply;
    std::vector<core::JpLatinAuthorPair> jpMergesToApply;
    std::vector<core::TitleAuthorSuggestion> suggestionsToApply;

    int actionableCount() const noexcept {
        return static_cast<int>(mergesToApply.size() + jpMergesToApply.size() + suggestionsToApply.size());
    }
    QString previewText() const;
};

/// Confirmation dialog for the separate «В Корзину» command on confirmed exact copies (E10).
/// Shows the kept exemplar path, all target paths to move to Recycle Bin, and any protected reasons.
class DuplicateCleanupConfirmDialog : public QDialog {
    Q_OBJECT

public:
    DuplicateCleanupConfirmDialog(const core::DuplicateCleanupRequest& request,
                                  const core::ExactCopyGroup* groupHint = nullptr,
                                  QWidget* parent = nullptr);

    bool wasConfirmed() const noexcept { return confirmed_; }
    QString keeperText() const { return keeperLabel_ ? keeperLabel_->text() : QString(); }
    QString targetsText() const { return targetsEdit_ ? targetsEdit_->toPlainText() : QString(); }
    QPushButton* trashButton() const noexcept { return trashBtn_; }
    QPushButton* cancelButton() const noexcept { return cancelBtn_; }

private:
    bool confirmed_ = false;
    QLabel* keeperLabel_ = nullptr;
    QPlainTextEdit* targetsEdit_ = nullptr;
    QPushButton* trashBtn_ = nullptr;
    QPushButton* cancelBtn_ = nullptr;
};

/// Unified «Центр порядка» dialog (D13 & E10): 5 sections with reasons, checkable actions,
/// live preview before confirmation, and separate «В Корзину…» command for verified exact copies.
class OrderCenterDialog : public QDialog {
    Q_OBJECT

public:
    explicit OrderCenterDialog(const OrderCenterSummary& summary, QWidget* parent = nullptr);

    OrderCenterPlan currentPlan() const;
    bool wasApplied() const noexcept { return applied_; }
    QString requestedLibraryFilter() const { return requestedFilter_; }
    QString requestedVersionStackKey() const { return requestedStackKey_; }
    bool requestedWdTagger() const noexcept { return requestedWdTagger_; }
    std::optional<core::DuplicateCleanupRequest> selectedCopyCleanupRequest() const;
    std::optional<core::DuplicateCleanupRequest> requestedCopyCleanup() const { return requestedCopyCleanup_; }

    QTabWidget* tabs() const noexcept { return tabs_; }
    QListWidget* authorsList() const noexcept { return authorsList_; }
    QListWidget* unassignedList() const noexcept { return unassignedList_; }
    QListWidget* copiesList() const noexcept { return copiesList_; }
    QPushButton* trashCopiesButton() const noexcept { return trashCopiesBtn_; }
    QListWidget* versionsList() const noexcept { return versionsList_; }
    QListWidget* untaggedList() const noexcept { return untaggedList_; }
    QPushButton* wdTaggerButton() const noexcept { return wdTaggerBtn_; }
    QPlainTextEdit* previewEdit() const noexcept { return previewEdit_; }
    QPushButton* applyButton() const noexcept { return applyBtn_; }
    QPushButton* cancelButton() const noexcept { return cancelBtn_; }

private:
    void refreshPreview();

    OrderCenterSummary summary_;
    bool applied_ = false;
    bool requestedWdTagger_ = false;
    QString requestedFilter_;
    QString requestedStackKey_;
    std::optional<core::DuplicateCleanupRequest> requestedCopyCleanup_;

    QTabWidget* tabs_ = nullptr;
    QListWidget* authorsList_ = nullptr;
    QListWidget* unassignedList_ = nullptr;
    QListWidget* copiesList_ = nullptr;
    QPushButton* trashCopiesBtn_ = nullptr;
    QListWidget* versionsList_ = nullptr;
    QListWidget* untaggedList_ = nullptr;
    QPushButton* wdTaggerBtn_ = nullptr;
    QPlainTextEdit* previewEdit_ = nullptr;
    QPushButton* applyBtn_ = nullptr;
    QPushButton* cancelBtn_ = nullptr;
};

}  // namespace mma::ui
