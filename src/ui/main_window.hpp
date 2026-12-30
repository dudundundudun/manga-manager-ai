#pragma once

#include "core/authors.hpp"
#include "core/fileops.hpp"
#include "core/harvester.hpp"
#include "core/json_codec.hpp"
#include "core/models.hpp"
#include "core/planner.hpp"
#include "core/reading_state.hpp"
#include "core/relations.hpp"
#include "core/scanner.hpp"
#include "core/semantic_search.hpp"
#include "core/storage.hpp"
#include "core/style_search.hpp"
#include "core/wd_tagger.hpp"
#include "ui/ai_dialog.hpp"
#include "ui/ai_identify_dialog.hpp"
#include "ui/author_dialogs.hpp"
#include "ui/builder_view.hpp"
#include "ui/dialogs.hpp"
#include "ui/external_ai_dialog.hpp"
#include "ui/graph_view.hpp"
#include "ui/library_view.hpp"
#include "ui/online_dialog.hpp"
#include "ui/order_center_dialog.hpp"
#include "ui/order_dialog.hpp"
#include "ui/organize_dialog.hpp"
#include "ui/phone_dialog.hpp"
#include "ui/ready_view.hpp"
#include "ui/research_dialog.hpp"
#include "ui/settings_dialog.hpp"
#include "ui/smart_assistant_dialog.hpp"
#include "ui/task_runner.hpp"
#include "ui/toast_bar.hpp"
#include "ui/version_stack.hpp"
#include "ui/viewer.hpp"

#include <QDialog>
#include <QFileSystemWatcher>
#include <QFrame>
#include <QLabel>
#include <QMainWindow>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace mma::ui {

/// Navigation tab button that optionally accepts dropped library cards (`kItemUidsMime`, D15).
class DropNavButton : public QPushButton {
    Q_OBJECT

public:
    explicit DropNavButton(const QString& text, bool acceptCardDrops, QWidget* parent = nullptr);

signals:
    void itemUidsDropped(const QStringList& uids);

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    static QStringList parseItemUids(const QMimeData* mime);
    bool acceptCardDrops_ = false;
};

/// Main Qt 6 Widgets shell for Manga Manager AI (4 tabs, LibraryView, SettingsDialog,
/// EditItemDialog, LogViewerDialog, isolated normal & demo profiles, non-blocking tasks, undo toast).
class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(const QString& homeDir = QString(),
                        bool preview = false,
                        QWidget* parent = nullptr);
    ~MainWindow() override;

    QString homeDir() const { return homeDir_; }
    QString activeDbPath() const;
    QString logFilePath() const;
    bool isPreview() const noexcept { return preview_; }
    bool isDemo() const noexcept { return demo_; }
    bool isClosing() const noexcept { return closing_; }
    bool hasOpenProfile() const noexcept { return store_ != nullptr && !store_->isClosed(); }
    int activeTab() const noexcept { return activeTab_; }
    int currentStackIndex() const noexcept;
    const AppConfig& config() const noexcept { return config_; }
    const core::DownloadReport& downloadReport() const noexcept { return downloadReport_; }
    core::Store* store() const noexcept { return store_.get(); }

    const std::vector<core::Item>& items() const noexcept { return items_; }
    const std::vector<core::Series>& series() const noexcept { return series_; }
    const core::DecisionsMap& decisions() const noexcept { return decisions_; }
    const QMap<QString, core::WorkMeta>& workMeta() const noexcept { return workMeta_; }
    const core::ChronologyState& chronologyState() const noexcept { return chronologyState_; }
    const QMap<QString, core::ReadingProgress>& readingStates() const noexcept { return readingStates_; }
    QString lastWorkerError() const { return lastWorkerError_; }

    void openProfile(bool demo);
    void switchDemo();
    void switchTab(int tabIndex);

    /// Apply new configuration (sources, target, layout, digits, archive), persist in Store, and rescan if sources changed.
    void applyConfig(const AppConfig& newConfig, bool rescanIfSourcesChanged = true);

    void refreshFromStore();
    void refreshReadingStates();

    bool startScan(const std::function<void(const CheckCancelFn&)>& testHook = {});
    void cancelScan();
    bool isScanRunning() const noexcept { return scanWorker_ != nullptr; }

    bool runBackgroundTask(const QString& title,
                           TaskWorkFn work,
                           const std::function<void(const std::any&)>& onSuccess = {},
                           const QString& doneLabel = {});
    void cancelBackgroundTask();
    bool isBackgroundTaskRunning() const noexcept { return bgWorker_ != nullptr; }

    bool waitForTasks(int timeoutMs = 15000);

    void showUndoToast(const QString& message, std::function<void()> undoCallback, int autoHideMs = 6000);
    ToastBar* toastBar() const noexcept { return toastBar_; }

    /// Factory & modal launchers for Settings, Edit Metadata, and Log Viewer dialogs.
    std::unique_ptr<SettingsDialog> createSettingsDialog(QWidget* parent = nullptr);
    void openSettingsDialog();
    std::unique_ptr<EditItemDialog> createEditItemDialog(const core::Item& item, QWidget* parent = nullptr);
    bool editItem(const core::Item& item);
    std::unique_ptr<LogViewerDialog> createLogViewerDialog(QWidget* parent = nullptr);
    void openLogViewerDialog();
    std::unique_ptr<PageViewer> createPageViewer(const core::Item& item, int startIndex = -1, QWidget* parent = nullptr);
    void openReader(const core::Item& item, int startIndex = -1);
    bool toggleFavorite(const QString& uid);

    /// Version stack actions (D12): pin edition, split group, and comparison dialog.
    void pinVersionInStack(const QString& groupKey, const QString& editionUid);
    void splitVersionStack(const QString& groupKey);
    std::unique_ptr<VersionStackDialog> createVersionStackDialog(const QString& groupKey,
                                                                 QWidget* parent = nullptr);
    void openVersionStackDialog(const QString& groupKey);

    /// Order Center (D13) & verified exact-copy cleanup to Recycle Bin (E10).
    const OrderCenterSummary& orderCenterSummary() const noexcept { return orderCenterSummary_; }
    std::unique_ptr<OrderCenterDialog> createOrderCenterDialog(QWidget* parent = nullptr);
    bool openOrderCenterDialog();
    bool openWdTaggerDialog(const std::vector<core::Item>& items, core::WdInferPageFn inferFn = {});
    bool openSimilarStyleDialog(const core::Item& queryItem, core::SiglipEmbedPageFn embedFn = {});
    core::SemanticIndexStats buildSemanticIndex(bool forceRebuild = false, core::TextEmbedFn embedFn = {});
    bool deleteSemanticIndex(QString* errorOut = nullptr);
    void setSemanticEmbedFnForTests(core::TextEmbedFn embedFn) { semanticEmbedHook_ = std::move(embedFn); }
    int applyOrderCenterPlan(const OrderCenterPlan& plan);
    std::optional<core::DuplicateCleanupOutcome> trashVerifiedExactCopies(
        const core::DuplicateCleanupRequest& request,
        QString* errorOut = nullptr);

    /// Author management actions (D04): merge, dupes, unmerge, reassign, and library suggestions.
    core::MergeAuthorsResult mergeAuthors(const QStringList& sourceKeys, const QString& targetName);
    int unmergeAuthorAliases(const QStringList& subjects);
    int assignAuthorToItems(const std::vector<core::Item>& items, const QString& authorName);
    int applyAuthorSuggestions(const std::vector<core::TitleAuthorSuggestion>& suggestions);

    std::unique_ptr<MergeAuthorsDialog> createMergeAuthorsDialog(const QStringList& sourceKeys,
                                                                 const QString& preferredTargetKey = {},
                                                                 QWidget* parent = nullptr);
    std::unique_ptr<DuplicateAuthorsDialog> createDuplicateAuthorsDialog(QWidget* parent = nullptr);
    std::unique_ptr<UnmergeAuthorDialog> createUnmergeAuthorDialog(const QString& authorKey,
                                                                   const QString& displayName,
                                                                   QWidget* parent = nullptr);
    std::unique_ptr<LibraryAuthorSuggestionsDialog> createAuthorSuggestionsDialog(QWidget* parent = nullptr);
    std::unique_ptr<ReassignAuthorDialog> createReassignAuthorDialog(int itemCount,
                                                                     const QString& initialAuthor = {},
                                                                     QWidget* parent = nullptr);

    bool canPublish() const noexcept { return !preview_ && !isScanRunning(); }
    bool requestPublish(const QString& seriesTitle, QString* blockedReason = nullptr);

    /// Builder tab actions (D07 & D15): send chapters to queue, card drop onto «Сборка» tab, Explorer drop, manual TOC, dry-run preview.
    void sendToBuilder(const std::vector<core::Item>& items,
                       const QString& title = {},
                       const QString& author = {},
                       bool replaceQueue = false);
    int addDroppedUidsToBuilder(const QStringList& uids);
    bool onExternalDrop(const QStringList& paths);
    std::unique_ptr<ManualTocDialog> createManualTocDialog(QWidget* parent = nullptr);
    bool openManualTocDialog();
    std::unique_ptr<BuildConfirmDialog> createBuildConfirmDialog(const BuildRequestPayload& payload,
                                                                 QString* errorOut = nullptr,
                                                                 QWidget* parent = nullptr,
                                                                 bool dryRunOnly = true);
    bool previewBuild(const BuildRequestPayload& payload, QString* errorOut = nullptr);

    /// Publication, Ready catalog, rollback, forget, and separate backup cleanup (E06).
    QString defaultBrowseDir(bool forTarget) const;
    bool startBuildFromPayload(const BuildRequestPayload& payload, QString* errorOut = nullptr);
    bool editReadyPlan(const core::JsonObject& plan);
    bool openReadyPlanFolder(const core::JsonObject& plan);
    bool exportReadyPdf(const core::JsonObject& plan, const QString& target);
    std::unique_ptr<PageViewer> createReadyPlanViewer(const core::JsonObject& plan,
                                                      int startIndex = -1,
                                                      bool preferArchive = false,
                                                      QString* errorOut = nullptr,
                                                      QWidget* parent = nullptr);
    bool openReadyPlanReader(const core::JsonObject& plan,
                             bool preferArchive = false,
                             QString* errorOut = nullptr);
    std::unique_ptr<PhoneDialog> createPhoneDialog(const core::JsonObject& plan,
                                                   QWidget* parent = nullptr);
    bool openPhoneDialog(const core::JsonObject& plan);
    void setPhoneTransportFactory(PhoneDialog::TransportFactory factory) {
        phoneTransportFactory_ = std::move(factory);
    }
    void setPhoneClock(core::PhoneSession::Clock clock) { phoneClock_ = std::move(clock); }
    bool rollbackReadyPlan(const core::JsonObject& plan, QString* errorOut = nullptr);
    bool forgetReadyPlan(const core::JsonObject& plan);
    core::BackupCleanupResult cleanupReadyBackups();
    QStringList lastRecoveryMessages() const { return lastRecoveryMessages_; }

    /// Organize by author or translator group (E07).
    std::unique_ptr<OrganizeDialog> createOrganizeDialog(QWidget* parent = nullptr);
    bool runOrganize(const std::vector<core::OrganizeEntry>& entries,
                     const QString& targetDir,
                     QString* errorOut = nullptr);

    /// Safe Windows file operations (E08): Explorer reveal, B03-safe rename, Recycle Bin delete.
    QStringList allowedManagedRoots() const;
    bool revealPathInExplorer(const QString& path);
    std::optional<core::Item> renameLibraryItem(const core::Item& item,
                                                const QString& newName,
                                                QString* errorOut = nullptr);
    bool deleteLibraryItems(const std::vector<core::Item>& items, QString* errorOut = nullptr);
    bool deleteReadyPlan(const core::JsonObject& plan, QString* errorOut = nullptr);

    void setExplorerHook(core::ExplorerBackend hook) { explorerHook_ = std::move(hook); }
    void setRecycleHook(core::RecycleBackend hook) { recycleHook_ = std::move(hook); }
    void setDeleteConfirmHook(std::function<bool(const QString&, const QString&)> hook) {
        deleteConfirmHook_ = std::move(hook);
    }

    /// Testable seams for modal folder pickers, external Explorer launch, and confirmation dialogs.
    void setTargetPickerHook(std::function<QString(const QString&)> hook) { targetPickerHook_ = std::move(hook); }
    void setOpenFolderHook(std::function<bool(const QString&)> hook) { openFolderHook_ = std::move(hook); }
    void setBuildConfirmHook(std::function<bool(const core::JsonObject&, const std::optional<core::JsonObject>&)> hook) {
        buildConfirmHook_ = std::move(hook);
    }

    /// Relation graph navigation & editing (F02).
    void openItemInGraph(const core::Item& item);
    void openAuthorInGraph(const QString& authorKey);
    void openPlanInGraph(const core::JsonObject& plan);

    /// Online lookup & library metadata enrichment (F06).
    std::unique_ptr<OnlineDialog> createOnlineDialog(const std::optional<core::Item>& seedItem = std::nullopt,
                                                     int initialTab = 0,
                                                     QWidget* parent = nullptr);
    bool applyOnlineOutcome(const OnlineDialogOutcome& outcome,
                            const std::optional<core::Item>& seedItem = std::nullopt);
    bool openOnlineLookup(const std::optional<core::Item>& seedItem = std::nullopt,
                          int initialTab = 0);

    /// Multi-site Builder queue order verification & conflict inspection (F07).
    std::unique_ptr<OrderVerifyDialog> createOrderVerifyDialog(bool autoStart = true,
                                                               QWidget* parent = nullptr);
    bool applyOrderVerifyOutcome(const OrderDialogOutcome& outcome);
    bool openOrderVerifyDialog(bool autoStart = true);

    /// Direct Library / Author chronology check & gentle background Japanese-store sweep (no Builder needed).
    bool isChronologyCheckRunning() const noexcept { return chronoWorker_ != nullptr; }
    void cancelChronologyCheck();
    bool verifyLibraryChronology(const std::vector<core::Item>& targets,
                                 const QString& label = {},
                                 bool switchToChronoSort = true);
    bool startBackgroundChronologySweep(bool allowInHeadlessTest = false);
    bool openChronologyCompareDialog(const std::vector<core::Item>& targets,
                                     const QString& label = {});
    void setChronologyTransportForTests(core::HttpTransport transport, int delayMs = 0) {
        chronoTransportHook_ = std::move(transport);
        chronoDelayMs_ = delayMs;
    }

    /// AI Assistant & Author Identification dialogs (G07).
    std::unique_ptr<AIDialog> createAiDialog(const std::optional<core::OrderReport>& siteReport = std::nullopt,
                                             const QString& autoProvider = {},
                                             bool autoRun = false,
                                             QWidget* parent = nullptr);
    bool applyAiDialogOutcome(const AiDialogOutcome& outcome);
    bool openAiDialog(const std::optional<core::OrderReport>& siteReport = std::nullopt,
                      const QString& autoProvider = {},
                      bool autoRun = false);

    std::unique_ptr<AIIdentifyDialog> createAiIdentifyDialog(const std::vector<core::Item>& targets,
                                                             QWidget* parent = nullptr);
    int applyAiIdentifyUpdates(const std::vector<AiIdentifyUpdate>& updates);
    int openAiIdentifyDialog(const std::vector<core::Item>& targets);

    /// External AI Graph Proposals (G08): direct AI, MCP proposals, and manual JSON exchange.
    std::unique_ptr<ExternalAIDialog> createExternalAiDialog(const std::vector<core::Item>& visibleItems,
                                                             const std::vector<core::GraphEdge>& edges,
                                                             const QString& authorLabel = {},
                                                             QWidget* parent = nullptr);
    void previewExternalProposal(const core::ExternalProposal& proposal, const QString& proposalId = {});
    bool openExternalAiDialog(const std::vector<core::Item>& visibleItems,
                              const std::vector<core::GraphEdge>& edges,
                              const QString& authorLabel = {});

    /// Unified «Умный помощник» (G13) — single context-aware entry point across all 4 tabs.
    SmartAssistantContext currentAssistantContext() const noexcept;
    std::unique_ptr<SmartAssistantDialog> createSmartAssistantDialog(
        std::optional<SmartAssistantContext> contextOverride = std::nullopt,
        QWidget* parent = nullptr);
    bool applySmartAssistantOutcome(const SmartAssistantOutcome& outcome);
    bool openSmartAssistant(std::optional<SmartAssistantContext> contextOverride = std::nullopt);

    LibraryView* libraryView() const noexcept { return libraryView_; }
    GraphView* graphView() const noexcept { return graphView_; }
    BuilderView* builderView() const noexcept { return builderView_; }
    ReadyView* readyView() const noexcept { return readyView_; }
    QFrame* topBar() const noexcept { return topBar_; }
    QStackedWidget* contentStack() const noexcept { return stack_; }
    QFrame* scanBar() const noexcept { return scanBar_; }
    QLabel* scanStatusLabel() const noexcept { return scanStatusLabel_; }
    QPushButton* scanCancelButton() const noexcept { return scanCancelBtn_; }
    QFrame* backgroundBar() const noexcept { return bgBar_; }
    QLabel* backgroundStatusLabel() const noexcept { return bgStatusLabel_; }
    QPushButton* backgroundStopButton() const noexcept { return bgStopBtn_; }
    QFrame* chronologyBar() const noexcept { return chronoBar_; }
    QLabel* chronologyStatusLabel() const noexcept { return chronoStatusLabel_; }
    QPushButton* chronologyStopButton() const noexcept { return chronoStopBtn_; }

    QPushButton* navButton(int tabIndex) const;
    QPushButton* smartAssistantButton() const noexcept { return smartAssistantBtn_; }
    QPushButton* settingsButton() const noexcept { return settingsBtn_; }
    QPushButton* scanButton() const noexcept { return scanBtn_; }
    QLabel* demoBadge() const noexcept { return demoBadge_; }
    QLabel* previewBadge() const noexcept { return previewBadge_; }

signals:
    void indexUpdated();
    void downloadsChecked();
    void workerErrorOccurred(const QString& message);
    void phoneAccessPolicyChanged();

protected:
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    QWidget* buildWelcomePage();
    QWidget* buildTabPlaceholder(const QString& title, const QString& subtitle);
    void updateNavButtons();
    void updateConflictingCommands();
    void persistLibraryUiState();
    void stopAndDetachWorkers(bool waitForExit);
    void stopDownloadMonitor();
    void startDownloadMonitor();
    void checkDownloads();
    void showDownloads();
    void onScanFinished(BackgroundTask* task);
    void onBackgroundFinished(BackgroundTask* task,
                              const std::function<void(const std::any&)>& onSuccess,
                              const QString& doneLabel);
    bool effectiveOfflineOnly() const;
    void scheduleAutoChronologyCheck();
    void refreshChronologyOnly();
    void retireChronologyWorker();

    QString homeDir_;
    bool preview_ = false;
    bool demo_ = false;
    bool closing_ = false;
    bool restoringState_ = false;
    int activeTab_ = 0;
    quint64 profileGeneration_ = 0;
    AppConfig config_;
    std::unique_ptr<core::Store> store_;

    std::vector<core::Item> items_;
    std::vector<core::Series> series_;
    core::DecisionsMap decisions_;
    QMap<QString, core::WorkMeta> workMeta_;
    core::ChronologyState chronologyState_;
    QMap<QString, core::ReadingProgress> readingStates_;
    OrderCenterSummary orderCenterSummary_;
    QString lastWorkerError_;

    BackgroundTask* scanWorker_ = nullptr;
    BackgroundTask* bgWorker_ = nullptr;
    BackgroundTask* chronoWorker_ = nullptr;
    BackgroundTask* downloadWorker_ = nullptr;
    core::DownloadMonitor downloadState_;
    core::DownloadReport downloadReport_;
    QFileSystemWatcher* downloadWatcher_ = nullptr;
    QTimer* downloadTimer_ = nullptr;
    QPushButton* downloadStatus_ = nullptr;
    std::vector<BackgroundTask*> retiringWorkers_;

    QFrame* topBar_ = nullptr;
    QLabel* demoBadge_ = nullptr;
    QLabel* previewBadge_ = nullptr;
    QPushButton* scanBtn_ = nullptr;
    QPushButton* smartAssistantBtn_ = nullptr;
    QPushButton* settingsBtn_ = nullptr;
    std::array<QPushButton*, 4> navButtons_{};
    QStackedWidget* stack_ = nullptr;
    LibraryView* libraryView_ = nullptr;
    GraphView* graphView_ = nullptr;
    BuilderView* builderView_ = nullptr;
    ReadyView* readyView_ = nullptr;

    QStringList lastRecoveryMessages_;
    QString pendingGraphProposalId_;
    std::function<QString(const QString&)> targetPickerHook_;
    std::function<bool(const QString&)> openFolderHook_;
    std::function<bool(const core::JsonObject&, const std::optional<core::JsonObject>&)> buildConfirmHook_;
    core::ExplorerBackend explorerHook_;
    core::RecycleBackend recycleHook_;
    std::function<bool(const QString&, const QString&)> deleteConfirmHook_;
    core::TextEmbedFn semanticEmbedHook_;
    core::HttpTransport chronoTransportHook_;
    int chronoDelayMs_ = -1;
    PhoneDialog::TransportFactory phoneTransportFactory_;
    core::PhoneSession::Clock phoneClock_;

    ToastBar* toastBar_ = nullptr;

    QFrame* chronoBar_ = nullptr;
    QLabel* chronoStatusLabel_ = nullptr;
    QProgressBar* chronoProgress_ = nullptr;
    QPushButton* chronoStopBtn_ = nullptr;
    QTimer* autoChronoTimer_ = nullptr;
    QTimer* chronoHideTimer_ = nullptr;

    QFrame* bgBar_ = nullptr;
    QLabel* bgStatusLabel_ = nullptr;
    QProgressBar* bgProgress_ = nullptr;
    QPushButton* bgStopBtn_ = nullptr;
    QTimer* bgHideTimer_ = nullptr;

    QFrame* scanBar_ = nullptr;
    QLabel* scanStatusLabel_ = nullptr;
    QProgressBar* scanProgress_ = nullptr;
    QPushButton* scanCancelBtn_ = nullptr;
};

}  // namespace mma::ui
