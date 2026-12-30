#pragma once

#include "core/builder.hpp"
#include "core/json_codec.hpp"
#include "core/models.hpp"
#include "core/planner.hpp"
#include "core/storage.hpp"
#include "ui/settings_dialog.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFrame>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QString>
#include <QStringList>
#include <QVBoxLayout>
#include <QWidget>

#include <optional>
#include <vector>

namespace mma::ui {

struct BuildRequestPayload {
    QString title;
    QString author;
    std::vector<core::Item> items;
    QString archive;  ///< "" | ".cbz" | ".zip"
    bool exportComicInfo = false;
    QString activeSid;
    std::optional<core::JsonObject> activePlan;
};

/// Drag-and-drop chapter queue widget supporting both internal reordering and Windows Explorer file/folder drops.
class ChapterListWidget : public QListWidget {
    Q_OBJECT

public:
    explicit ChapterListWidget(QWidget* parent = nullptr);

    void setItemLookup(const QHash<QString, core::Item>* lookup) { itemLookup_ = lookup; }
    const QHash<QString, core::Item>* itemLookup() const noexcept { return itemLookup_; }

signals:
    void reordered();
    void externalPathsDropped(const QStringList& paths);

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    const QHash<QString, core::Item>* itemLookup_ = nullptr;
};

/// Searchable multi-select picker to add chapters from the scanned library into the builder queue.
class PickItemsDialog : public QDialog {
    Q_OBJECT

public:
    PickItemsDialog(const std::vector<core::Item>& allItems,
                    const QSet<QString>& alreadyQueuedUids,
                    QWidget* parent = nullptr);

    std::vector<core::Item> selectedItems() const;
    QLineEdit* searchEdit() const noexcept { return searchEdit_; }
    QListWidget* listWidget() const noexcept { return list_; }
    QPushButton* addButton() const noexcept { return addBtn_; }

private:
    std::vector<core::Item> available_;
    QLineEdit* searchEdit_ = nullptr;
    QListWidget* list_ = nullptr;
    QPushButton* addBtn_ = nullptr;
};

/// Edition/version switcher dialog for a queued chapter when alternative versions exist in its series slot.
class VersionPickerDialog : public QDialog {
    Q_OBJECT

public:
    VersionPickerDialog(const QString& slotLabel,
                        const std::vector<core::Item>& options,
                        const QString& currentUid,
                        QWidget* parent = nullptr);

    std::optional<core::Item> chosenItem() const;
    QListWidget* listWidget() const noexcept { return list_; }
    QPushButton* selectButton() const noexcept { return selectBtn_; }

private:
    std::vector<core::Item> options_;
    QListWidget* list_ = nullptr;
    QPushButton* selectBtn_ = nullptr;
};

/// Dry-run build confirmation preview dialog (D07 — never writes or publishes any files to disk!).
class BuildConfirmDialog : public QDialog {
    Q_OBJECT

public:
    BuildConfirmDialog(const core::JsonObject& plan,
                       const std::optional<core::JsonObject>& oldActive,
                       bool dryRunOnly,
                       QWidget* parent = nullptr);

    bool wasConfirmed() const noexcept { return confirmed_; }
    QString destinationText() const { return destLabel_ ? destLabel_->text() : QString(); }
    QString previewDetails() const { return detailsEdit_ ? detailsEdit_->toPlainText() : QString(); }
    QPushButton* confirmButton() const noexcept { return confirmBtn_; }
    QPushButton* cancelButton() const noexcept { return cancelBtn_; }

private:
    bool confirmed_ = false;
    QLabel* destLabel_ = nullptr;
    QPlainTextEdit* detailsEdit_ = nullptr;
    QPushButton* confirmBtn_ = nullptr;
    QPushButton* cancelBtn_ = nullptr;
};

struct AutoAssembleOption {
    QString sid;
    QString title;
    QString author;
    int chapterCount = 0;
    int totalPages = 0;
    bool partial = false;
    QString coverageNote;
    std::vector<core::Item> resolvedItems;
    QPushButton* assembleButton = nullptr;
};

/// Resolve ordered queue items for a detected Series respecting excluded/skipped slots,
/// explicit `choice` selections, manual `order`/`story` ordering, and C10 `rankBestVersion` for unpicked multi-edition slots.
std::vector<core::Item> resolveSeriesQueueItems(const core::Series& series,
                                                const core::DecisionsMap& decisions = {},
                                                const QMap<QString, core::WorkMeta>* workMeta = nullptr);

/// Visual drag-and-drop chapter queue & dry-run assembly tab («Сборка», D07 & D16).
class BuilderView : public QWidget {
    Q_OBJECT

public:
    explicit BuilderView(QWidget* parent = nullptr);

    void setContext(const std::vector<core::Item>& allItems,
                    const std::vector<core::Series>& detectedSeries,
                    const AppConfig& config,
                    core::Store* store = nullptr,
                    const core::DecisionsMap& decisions = {},
                    const QMap<QString, core::WorkMeta>* workMeta = nullptr);

    void loadItems(const std::vector<core::Item>& items,
                   const QString& title = {},
                   const QString& author = {},
                   bool replaceQueue = false,
                   const QString& activeSid = {},
                   const std::optional<core::JsonObject>& activePlan = std::nullopt);

    std::vector<core::Item> queuedItems() const;
    void clearQueue();
    void removeUids(const QSet<QString>& uids);

    /// Reorder currently selected row (or explicit row) by delta (-1 up, +1 down).
    bool shiftRow(int delta);
    bool shiftRowAt(int rowIndex, int delta);
    bool removeRowAt(int rowIndex);

    /// Alternative versions sharing the same detected series slot as the queued item at `rowIndex`.
    std::vector<core::Item> alternativeVersionsForRow(int rowIndex) const;
    /// Replace queued item at `rowIndex` with an alternative edition, preserving queue position.
    bool replaceRowItem(int rowIndex, const core::Item& replacement);

    /// One-click «Автособрать серию» helpers (D16 — populates queue only, NEVER publishes files!).
    bool autoAssembleSeriesBySid(const QString& sid);
    QFrame* autoAssemblePanel() const noexcept { return autoAssemblePanel_; }
    const std::vector<AutoAssembleOption>& autoAssembleOptions() const noexcept { return autoAssembleOptions_; }

    /// Build a strictly dry-run sealed plan (`core::makePlan`) without writing any files on disk.
    std::optional<core::JsonObject> buildDryRunPlan(const QString& appDir, QString* errorOut = nullptr) const;

    /// Accessors for UI inspection and GUI tests.
    QLineEdit* titleEdit() const noexcept { return titleEdit_; }
    QLineEdit* authorEdit() const noexcept { return authorEdit_; }
    QLabel* destPreviewLabel() const noexcept { return destPreview_; }
    QComboBox* seriesCombo() const noexcept { return seriesCombo_; }
    ChapterListWidget* chaptersList() const noexcept { return chapters_; }
    QLabel* emptyHintLabel() const noexcept { return emptyHint_; }
    QLabel* statsLabel() const noexcept { return statsLabel_; }
    QComboBox* archiveCombo() const noexcept { return archiveCombo_; }
    QCheckBox* exportComicInfoCheck() const noexcept { return exportComicInfoCheck_; }
    QPushButton* addButton() const noexcept { return btnAdd_; }
    QPushButton* verifyOrderButton() const noexcept { return btnVerifyOrder_; }
    QPushButton* manualTocButton() const noexcept { return btnManualToc_; }
    QPushButton* clearButton() const noexcept { return btnClear_; }
    QPushButton* upButton() const noexcept { return btnUp_; }
    QPushButton* downButton() const noexcept { return btnDown_; }
    QPushButton* viewButton() const noexcept { return btnView_; }
    QPushButton* seamButton() const noexcept { return btnSeam_; }
    QPushButton* versionButton() const noexcept { return btnVersion_; }
    QPushButton* removeButton() const noexcept { return btnRemove_; }
    QPushButton* buildButton() const noexcept { return buildBtn_; }
    QString pageRangeForRow(int rowIndex) const;

signals:
    void buildRequested(const BuildRequestPayload& payload);
    void queueChanged(int count);
    void verifyOrderRequested();
    void manualTocRequested();
    void externalPathsDropped(const QStringList& paths);
    void chooseTargetRequested();
    void showItemInGraphRequested(const core::Item& item);
    void showAuthorInGraphRequested(const QString& authorKey);

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void rebuildAutoAssemblePanel();
    void renumberRows();
    void updateRowActions();
    void refreshSummary();
    void onAddFromLibrary();
    void onLoadDetectedSeries(int index);
    void onViewCurrent();
    void onCheckSeam();
    void onPickVersionForCurrent();
    void onShowChapterMenu(const QPoint& pos);
    void onTriggerBuild();

    std::vector<core::Item> allItems_;
    std::vector<core::Series> detectedSeries_;
    core::DecisionsMap decisions_;
    QMap<QString, core::WorkMeta> workMeta_;
    std::vector<AutoAssembleOption> autoAssembleOptions_;
    QHash<QString, core::Item> queuedItemByUid_;
    AppConfig config_;
    core::Store* store_ = nullptr;
    QString activeSid_;
    std::optional<core::JsonObject> activePlan_;

    QLineEdit* titleEdit_ = nullptr;
    QLineEdit* authorEdit_ = nullptr;
    QLabel* destPreview_ = nullptr;
    QPushButton* pickDestBtn_ = nullptr;

    QComboBox* seriesCombo_ = nullptr;
    QPushButton* btnAdd_ = nullptr;
    QPushButton* btnVerifyOrder_ = nullptr;
    QPushButton* btnManualToc_ = nullptr;
    QPushButton* btnClear_ = nullptr;

    QFrame* autoAssemblePanel_ = nullptr;
    QVBoxLayout* autoAssembleListLayout_ = nullptr;
    QLabel* emptyHint_ = nullptr;
    ChapterListWidget* chapters_ = nullptr;

    QPushButton* btnUp_ = nullptr;
    QPushButton* btnDown_ = nullptr;
    QPushButton* btnView_ = nullptr;
    QPushButton* btnSeam_ = nullptr;
    QPushButton* btnVersion_ = nullptr;
    QPushButton* btnRemove_ = nullptr;

    QLabel* statsLabel_ = nullptr;
    QComboBox* archiveCombo_ = nullptr;
    QCheckBox* exportComicInfoCheck_ = nullptr;
    QPushButton* buildBtn_ = nullptr;
};

}  // namespace mma::ui
