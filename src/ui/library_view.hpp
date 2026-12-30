#pragma once

#include "core/authors.hpp"
#include "core/json_codec.hpp"
#include "core/models.hpp"
#include "core/order_verify.hpp"
#include "core/planner.hpp"
#include "core/reading_state.hpp"
#include "core/search.hpp"
#include "core/storage.hpp"
#include "ui/version_stack.hpp"

#include <QComboBox>
#include <QCompleter>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QMenu>
#include <QPushButton>
#include <QSet>
#include <QSpinBox>
#include <QString>
#include <QStringList>
#include <QStringListModel>
#include <QWidget>

#include <memory>
#include <vector>

namespace mma::ui {

inline constexpr const char* kAuthorKeysMime = "application/x-mma-author-keys";
inline constexpr const char* kItemUidsMime = "application/x-mma-item-uids";

/// Author sidebar supporting Ctrl/Shift multi-select and Drag-and-Drop author merging (D04)
/// plus card-to-author reassignment drops (D15).
class AuthorListWidget : public QListWidget {
    Q_OBJECT

public:
    explicit AuthorListWidget(QWidget* parent = nullptr);

    QStringList selectedAuthorKeys() const;

signals:
    void mergeAuthorsDropped(const QStringList& draggedKeys, const QString& targetKey);
    void itemsDroppedOnAuthor(const QStringList& itemUids, const QString& targetAuthorKey);

protected:
    void startDrag(Qt::DropActions supportedActions) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    QStringList parseDraggedAuthorKeys(const QMimeData* mime) const;
    QString targetKeyAt(const QPoint& pos) const;
};

/// Cover card grid supporting Shift-range & Ctrl-toggle multi-selection and dragging cards
/// onto Authors or the «Сборка» tab encoded in display order under `kItemUidsMime` (D15).
class LibraryCardGrid : public QListWidget {
    Q_OBJECT

public:
    explicit LibraryCardGrid(const std::vector<core::Item>* visibleItems, QWidget* parent = nullptr);

    /// Selected item UIDs strictly ordered by their visual row index (`0..count()-1`).
    QStringList selectedUidsInDisplayOrder() const;

    /// Build `QMimeData` containing `kItemUidsMime` for the current selection (caller owns pointer).
    QMimeData* createDragMimeData() const;

protected:
    QMimeData* mimeData(const QList<QListWidgetItem*>& items) const override;
    void startDrag(Qt::DropActions supportedActions) override;

private:
    const std::vector<core::Item>* visibleItems_ = nullptr;
};

/// Persistent Library tab UI state (saved to Store and restored after restart).
struct LibraryUiState {
    QString authorKey = QStringLiteral("__all__");
    QString query;
    QString sortBy = QStringLiteral("author");
    QString status = QStringLiteral("all");
    QString lang = QStringLiteral("all");
    QString fmt = QStringLiteral("all");
    int minPages = 0;
    int maxPages = 0;
    QStringList includeTags;
    QStringList excludeTags;
    bool stackVersions = false;

    core::JsonObject toJson() const;
    static LibraryUiState fromJson(const core::JsonValue& v);
};

inline constexpr int kCardRoleIndex = Qt::UserRole;
inline constexpr int kCardRoleInReady = Qt::UserRole + 1;
inline constexpr int kCardRoleAuthorDisplay = Qt::UserRole + 2;
inline constexpr int kCardRoleProgress = Qt::UserRole + 3;
inline constexpr int kCardRoleFavorite = Qt::UserRole + 4;
inline constexpr int kCardRoleBookmarkCount = Qt::UserRole + 5;
inline constexpr int kCardRoleStackKey = Qt::UserRole + 6;
inline constexpr int kCardRoleStackCount = Qt::UserRole + 7;
inline constexpr int kCardRoleStackLanguages = Qt::UserRole + 8;
inline constexpr int kCardRoleStackPinned = Qt::UserRole + 9;
inline constexpr int kCardRoleStackReason = Qt::UserRole + 10;
inline constexpr int kCardRoleReleaseDate = Qt::UserRole + 11;
inline constexpr int kCardRoleChronoSource = Qt::UserRole + 12;

/// Compact chapter/volume/marker badge text shown on a library cover card (e.g. "Гл. 1-24", "Том 2").
QString formatCardChapterBadge(const core::Item& item);

/// Full card display title including chapter/volume info when not already present in the title.
QString formatCardDisplayTitle(const core::Item& item);

/// Library tab: Authors sidebar (multi-select, drag-merge, dupes & suggestions badges)
/// + Smart Search & collapsible Filters + Cover Card Grid.
class LibraryView : public QWidget {
    Q_OBJECT

public:
    explicit LibraryView(QWidget* parent = nullptr);

    void setData(const std::vector<core::Item>& items,
                 const QSet<QString>& readyUids = {},
                 const QMap<QString, core::WorkMeta>& workMeta = {},
                 const QMap<QString, QStringList>& authorAltNames = {},
                 const QMap<QString, core::ReadingProgress>& readingStates = {},
                 const core::DecisionsMap& decisions = {});

    /// Persisted chronology ranks / sources / checked timestamps for chronological sorting & status.
    void setChronologyState(const core::ChronologyState& state);
    /// Smoothly refresh WorkMeta and ChronologyState without losing selected cards or scroll position.
    void updateChronologyMetadata(const QMap<QString, core::WorkMeta>& workMeta,
                                  const core::ChronologyState& state);
    const core::ChronologyState& chronologyState() const noexcept { return chronologyState_; }
    void setSortBy(const QString& sortCode);

    /// Smart shelves above Authors sidebar (D14): 6 live-updating shelves.
    void setSmartShelfContext(const std::vector<core::Series>& series,
                              const QSet<QString>& exactCopyUids = {});
    void selectSmartShelf(const QString& shelfKey);
    QString activeSmartShelf() const { return activeShelfKey_; }
    int smartShelfCount(const QString& shelfKey) const;
    QSet<QString> smartShelfUids(const QString& shelfKey) const;
    QListWidget* smartShelvesList() const noexcept { return shelvesList_; }

    void toggleFilterPanel();
    void resetFilters();
    void addIncludeTagFilter(const QString& tag);
    void addExcludeTagFilter(const QString& tag);

    /// Version stacking controls (D12).
    bool isStackVersionsEnabled() const noexcept { return stackVersions_; }
    void setStackVersionsEnabled(bool enabled);
    void expandVersionStack(const QString& groupKey);
    void collapseAllVersionStacks();
    const std::vector<VersionStackGroup>& allVersionStacks() const noexcept { return allVersionStacks_; }
    const std::vector<VersionStackGroup>& visibleVersionStacks() const noexcept { return visibleVersionStacks_; }
    std::optional<VersionStackGroup> findVersionStack(const QString& groupKey) const;
    QPushButton* stackVersionsButton() const noexcept { return stackVersionsBtn_; }
    void setOrderCenterCount(int count);
    QPushButton* orderCenterButton() const noexcept { return orderCenterBtn_; }

    /// Optional semantic search hook (J08, Qwen3-Embedding-0.6B). Off by default; regular search works independently.
    using SemanticSearchHook = std::function<std::optional<std::vector<core::Item>>(
        const core::SearchFilter& filter,
        const QMap<QString, core::WorkMeta>& workMeta,
        const QSet<QString>& readyUids,
        const QMap<QString, QString>& authorDisplayMap,
        const QMap<QString, QStringList>& authorAltNames)>;
    void setSemanticSearchHook(SemanticSearchHook hook);
    void setSemanticSearchEnabled(bool enabled);
    bool isSemanticSearchEnabled() const noexcept {
        return semanticToggleBtn_ != nullptr && semanticToggleBtn_->isChecked();
    }
    QPushButton* semanticToggleButton() const noexcept { return semanticToggleBtn_; }

    /// Build the compact 7-8 item right-click card context menu (with «Найти автора и теги» & «Ещё» submenu).
    std::unique_ptr<QMenu> buildCardContextMenu(const std::vector<core::Item>& selection,
                                                QWidget* parent = nullptr);

    LibraryUiState uiState() const;
    void restoreUiState(const LibraryUiState& state);

    QString selectedAuthorKey() const;
    QStringList selectedAuthorKeys() const;
    void selectAuthorKey(const QString& authorKey);

    const std::vector<core::Item>& visibleItems() const noexcept { return visibleItems_; }
    std::vector<core::Item> selectedItems() const;
    const QMap<QString, QString>& authorDisplayMap() const noexcept { return authorDisplayMap_; }
    const std::vector<core::DuplicateAuthorPair>& duplicatePairs() const noexcept { return duplicatePairs_; }
    const std::vector<core::TitleAuthorSuggestion>& authorSuggestions() const noexcept { return authorSuggestions_; }
    const QStringList& knownAuthors() const noexcept { return knownAuthors_; }
    const QStringList& knownTags() const noexcept { return knownTags_; }
    QCompleter* searchCompleter() const noexcept { return searchCompleter_; }
    QWidget* filterChipsBar() const noexcept { return chipsBar_; }
    const std::vector<QPushButton*>& activeFilterChips() const noexcept { return activeFilterChips_; }

    AuthorListWidget* authorsList() const noexcept { return authorsList_; }
    LibraryCardGrid* cardGrid() const noexcept { return grid_; }
    QListWidget* gridWidget() const noexcept { return grid_; }
    QLineEdit* searchEdit() const noexcept { return searchEdit_; }
    QComboBox* sortCombo() const noexcept { return sortCombo_; }
    QPushButton* filterToggleButton() const noexcept { return filterToggleBtn_; }
    QPushButton* dupesButton() const noexcept { return dupesBtn_; }
    QPushButton* suggestAuthorsButton() const noexcept { return suggestBtn_; }
    QPushButton* mergeSelectedButton() const noexcept { return mergeSelBtn_; }
    QFrame* filterPanel() const noexcept { return filterPanel_; }
    QSpinBox* minPagesSpin() const noexcept { return minPagesSpin_; }
    QSpinBox* maxPagesSpin() const noexcept { return maxPagesSpin_; }
    QComboBox* statusCombo() const noexcept { return statusCombo_; }
    QComboBox* langCombo() const noexcept { return langCombo_; }
    QComboBox* formatCombo() const noexcept { return formatCombo_; }
    QLabel* summaryLabel() const noexcept { return summaryLabel_; }
    QLabel* chronologyStatusLabel() const noexcept { return chronoStatusLabel_; }
    QPushButton* chronologySortButton() const noexcept { return chronoSortBtn_; }
    QPushButton* chronologyCompareButton() const noexcept { return chronoCompareBtn_; }

signals:
    void requestEditItem(const core::Item& item);
    void requestOpenReader(const core::Item& item);
    void sendToBuilder(const std::vector<core::Item>& items);
    void requestVerifyLibraryChronology(const std::vector<core::Item>& items, const QString& label);
    void requestOpenChronologyCompare(const std::vector<core::Item>& items, const QString& label);
    void requestMergeAuthors(const QStringList& sourceKeys, const QString& preferredTargetKey);
    void requestFindDuplicateAuthors();
    void requestUnmergeAuthor(const QString& authorKey, const QString& displayName);
    void requestOpenAuthorSuggestions();
    void requestReassignItemsAuthor(const std::vector<core::Item>& items, const QString& targetAuthorKey);
    void requestToggleFavorite(const QString& uid);
    void requestFindAuthorAndTags(const std::vector<core::Item>& items);
    void requestFindSimilarStyle(const core::Item& item);
    void requestShowRelations(const core::Item& item);
    void requestShowAuthorInGraph(const QString& authorKey);
    void requestOpenVersionStack(const QString& groupKey);
    void requestOpenOrderCenter();
    void requestRevealItem(const core::Item& item);
    void requestRenameItem(const core::Item& item);
    void requestDeleteItems(const std::vector<core::Item>& items);
    void uiStateChanged();

private:
    void rebuildSmartShelves();
    void rebuildAuthors();
    void rebuildFacets();
    void rebuildSearchCompleter();
    void rebuildFilterChips();
    void applyFilter();
    void updateFilterBadge();
    void updateAuthorActionButtons();

    QString currentContextLabel() const;

    std::vector<core::Item> allItems_;
    std::vector<core::Item> visibleItems_;
    QSet<QString> readyUids_;
    QMap<QString, core::WorkMeta> workMeta_;
    core::ChronologyState chronologyState_;
    QMap<QString, core::ReadingProgress> readingStates_;
    core::DecisionsMap decisions_;
    std::vector<core::Series> series_;
    QSet<QString> exactCopyUids_;
    QMap<QString, QSet<QString>> smartShelfMap_;
    QString activeShelfKey_;
    std::vector<VersionStackGroup> allVersionStacks_;
    std::vector<VersionStackGroup> visibleVersionStacks_;
    QSet<QString> expandedStackKeys_;
    bool stackVersions_ = false;
    QMap<QString, QString> authorDisplayMap_;
    QMap<QString, QStringList> authorAltNames_;
    std::vector<core::DuplicateAuthorPair> duplicatePairs_;
    std::vector<core::TitleAuthorSuggestion> authorSuggestions_;
    QString currentAuthorKey_ = QStringLiteral("__all__");
    QStringList selectedAuthorKeys_;
    QStringList includeTags_;
    QStringList excludeTags_;
    QStringList knownAuthors_;
    QStringList knownTags_;
    bool updatingControls_ = false;

    QListWidget* shelvesList_ = nullptr;
    AuthorListWidget* authorsList_ = nullptr;
    QPushButton* dupesBtn_ = nullptr;
    QPushButton* suggestBtn_ = nullptr;
    QPushButton* mergeSelBtn_ = nullptr;

    QLineEdit* searchEdit_ = nullptr;
    QPushButton* semanticToggleBtn_ = nullptr;
    SemanticSearchHook semanticSearchHook_;
    QCompleter* searchCompleter_ = nullptr;
    QStringListModel* searchCompleterModel_ = nullptr;
    QWidget* chipsBar_ = nullptr;
    QHBoxLayout* chipsLayout_ = nullptr;
    std::vector<QPushButton*> activeFilterChips_;
    QComboBox* sortCombo_ = nullptr;
    QPushButton* stackVersionsBtn_ = nullptr;
    QPushButton* orderCenterBtn_ = nullptr;
    QPushButton* filterToggleBtn_ = nullptr;
    QPushButton* resetBtn_ = nullptr;
    QFrame* filterPanel_ = nullptr;
    QComboBox* statusCombo_ = nullptr;
    QComboBox* langCombo_ = nullptr;
    QComboBox* formatCombo_ = nullptr;
    QSpinBox* minPagesSpin_ = nullptr;
    QSpinBox* maxPagesSpin_ = nullptr;
    QLabel* summaryLabel_ = nullptr;
    QLabel* chronoStatusLabel_ = nullptr;
    QPushButton* chronoSortBtn_ = nullptr;
    QPushButton* chronoCompareBtn_ = nullptr;
    LibraryCardGrid* grid_ = nullptr;
};

}  // namespace mma::ui
