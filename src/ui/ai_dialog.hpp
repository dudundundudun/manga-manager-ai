#pragma once

#include "core/agent_cli.hpp"
#include "core/ai_cluster.hpp"
#include "core/models.hpp"
#include "core/order_verify.hpp"
#include "core/storage.hpp"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QString>
#include <QStringList>
#include <QThread>

#include <atomic>
#include <functional>
#include <optional>
#include <vector>

namespace mma::ui {

struct AiDialogOutcome {
    bool applied = false;
    QString title;
    QString author;
    std::vector<core::Item> items;
    QString mcpProposalId;
};

/// Background thread executing AI ordering, conflict resolution, or author clustering.
class AiDialogWorker : public QThread {
    Q_OBJECT

public:
    using WorkFn = std::function<void(const std::atomic_bool&,
                                      const std::function<void(int, int, const QString&)>&)>;

    explicit AiDialogWorker(WorkFn fn, QObject* parent = nullptr);
    void cancel() noexcept { cancelled_.store(true); }
    bool isCancelled() const noexcept { return cancelled_.load(); }

signals:
    void progressChanged(int done, int total, const QString& text);

protected:
    void run() override;

private:
    WorkFn fn_;
    std::atomic_bool cancelled_{false};
};

/// Unified AI Assistant dialog for Builder queue ordering, multi-site conflict resolution,
/// and author works clustering (G07 — mirrors ui/ai_dialog.py with unified cloud_url & offline guard).
class AIDialog : public QDialog {
    Q_OBJECT

public:
    AIDialog(core::Store* store,
             const std::vector<core::Item>& allItems,
             const std::vector<core::Item>& queuedItems,
             const QString& currentAuthor = {},
             const std::optional<core::OrderReport>& siteReport = std::nullopt,
             const QString& autoProvider = {},
             bool autoRun = false,
             QWidget* parent = nullptr);
    ~AIDialog() override;

    /// Build the AIEndpoint for the currently selected provider tab & controls.
    /// Throws core::ModelError on invalid config, unmigrated cloud_base_url, or offline-only block.
    core::AIEndpoint buildEndpoint() const;

    /// Trigger AI analysis asynchronously (or parse pasted reply in `agent` mode).
    void runAi();
    void cancelWorker();
    void waitForWorker(int timeoutMs = 5000);

    /// Probe Unsloth Studio / Cloud API / local server directly (updates status labels).
    core::LocalServerProbeResult probeUnsloth();
    core::CloudProbeResult probeCloud();
    core::LocalServerProbeResult probeOtherServer();

    /// Load pending `builder_proposals` saved via MCP into preview without applying yet.
    bool loadMcpBuilderProposals(bool silent = false);

    /// Populate preview directly (used by worker completion and deterministic UI tests).
    void presentProposals(const std::vector<core::ProposedGroup>& groups,
                          const QString& summary = {},
                          const QStringList& warnings = {},
                          const QString& mcpProposalId = {});

    /// Parse pasted JSON reply in external-agent mode into preview.
    bool parsePastedAgentReply();

    /// Accept the currently selected preview group into `outcome()` (never writes files).
    bool applySelectedGroup();

    /// Migrate legacy `cloud_base_url` -> `cloud_url` (or clear it) in Store and refresh controls.
    bool migrateLegacyCloudConfig(bool adoptLegacyUrl);

    const AiDialogOutcome& outcome() const noexcept { return outcome_; }
    const std::vector<core::ProposedGroup>& proposals() const noexcept { return proposals_; }
    const QStringList& aiWarnings() const noexcept { return aiWarnings_; }
    QString lastError() const { return lastError_; }
    bool isOfflineOnly() const noexcept { return offlineOnly_; }

    /// Widget accessors for UI inspection and GUI tests.
    QComboBox* modeBox() const noexcept { return modeBox_; }
    QComboBox* providerBox() const noexcept { return providerBox_; }
    QComboBox* authorBox() const noexcept { return authorBox_; }
    QComboBox* cloudPresetBox() const noexcept { return cloudPreset_; }
    QLineEdit* cloudUrlEdit() const noexcept { return cloudUrl_; }
    QLineEdit* cloudModelEdit() const noexcept { return cloudModel_; }
    QLineEdit* cloudKeyEdit() const noexcept { return cloudKey_; }
    QLineEdit* unslothUrlEdit() const noexcept { return unslothUrl_; }
    QLineEdit* unslothKeyEdit() const noexcept { return unslothKey_; }
    QComboBox* unslothModelBox() const noexcept { return unslothModel_; }
    QComboBox* ggufCombo() const noexcept { return ggufCombo_; }
    QComboBox* serverUrlBox() const noexcept { return serverUrl_; }
    QPlainTextEdit* agentReplyEdit() const noexcept { return agentReplyEdit_; }
    QLabel* errorBanner() const noexcept { return errorBanner_; }
    QLabel* offlineBanner() const noexcept { return offlineBanner_; }
    QFrame* migrationBanner() const noexcept { return migrationBanner_; }
    QLabel* aiWarnBanner() const noexcept { return aiWarnBanner_; }
    QListWidget* groupsList() const noexcept { return groupsList_; }
    QListWidget* chaptersPreview() const noexcept { return chaptersPreview_; }
    QLabel* noteLabel() const noexcept { return noteLabel_; }
    QPushButton* startButton() const noexcept { return startBtn_; }
    QPushButton* applyButton() const noexcept { return applyBtn_; }
    QPushButton* closeButton() const noexcept { return closeBtn_; }

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void populateAuthors(const QString& currentAuthor);
    void buildCliPage();
    void buildUnslothStudioPage();
    void buildAgentPage();
    void buildCloudPage();
    void buildLocalServerPage();
    void buildGgufPage();
    void updateModeUi();
    void updateProviderUi();
    void onCloudPresetChanged();
    void showGroupChapters(int row);
    void savePrefs();
    QString selectedGgufPath() const;
    std::vector<core::Item> targetItemsForMode() const;
    void finishWorker(const std::optional<core::AIOrderResolution>& resolution,
                      const std::vector<core::ProposedGroup>& groups,
                      const QString& error);

    core::Store* store_ = nullptr;
    QString dbPath_;
    std::vector<core::Item> allItems_;
    std::vector<core::Item> queuedItems_;
    QString currentAuthor_;
    std::optional<core::OrderReport> siteReport_;
    core::JsonObject savedAi_;
    QMap<QString, core::CLIAgentInfo> cliAgents_;
    core::UnslothLocalStatus unslothInfo_;
    bool offlineOnly_ = false;
    bool legacyCloudNeedsMigration_ = false;
    QString legacyCloudUrl_;

    AiDialogWorker* worker_ = nullptr;
    std::vector<core::ProposedGroup> proposals_;
    QStringList aiWarnings_;
    QString aiSummary_;
    QMap<QString, QString> agentShortMap_;
    QString appliedMcpId_;
    QString lastError_;
    AiDialogOutcome outcome_;

    QLabel* offlineBanner_ = nullptr;
    QLabel* errorBanner_ = nullptr;
    QFrame* migrationBanner_ = nullptr;
    QLabel* migrationLabel_ = nullptr;

    QComboBox* modeBox_ = nullptr;
    QComboBox* providerBox_ = nullptr;
    QWidget* authorRow_ = nullptr;
    QComboBox* authorBox_ = nullptr;
    QCheckBox* includeAnonCheck_ = nullptr;
    QStackedWidget* connStack_ = nullptr;

    // Page 0: CLI
    QLabel* cliStatusLbl_ = nullptr;
    QCheckBox* cliWebCheck_ = nullptr;

    // Page 1: Unsloth Studio
    QLineEdit* unslothUrl_ = nullptr;
    QComboBox* unslothModel_ = nullptr;
    QLineEdit* unslothKey_ = nullptr;
    QLabel* unslothStatus_ = nullptr;

    // Page 2: MCP / Copy-Paste
    QLabel* agentCopyStatus_ = nullptr;
    QPlainTextEdit* agentReplyEdit_ = nullptr;

    // Page 3: Cloud API
    QComboBox* cloudPreset_ = nullptr;
    QLineEdit* cloudModel_ = nullptr;
    QLineEdit* cloudUrl_ = nullptr;
    QLineEdit* cloudKey_ = nullptr;
    QLabel* cloudStatus_ = nullptr;

    // Page 4: Other Local Server
    QComboBox* serverUrl_ = nullptr;
    QLabel* serverStatus_ = nullptr;

    // Page 5: Unsloth GGUF
    QComboBox* ggufCombo_ = nullptr;
    QLabel* ggufStatus_ = nullptr;

    QPushButton* startBtn_ = nullptr;
    QLabel* aiWarnBanner_ = nullptr;
    QListWidget* groupsList_ = nullptr;
    QListWidget* chaptersPreview_ = nullptr;
    QLabel* noteLabel_ = nullptr;

    QFrame* busyRow_ = nullptr;
    QLabel* busyLabel_ = nullptr;
    QProgressBar* busyBar_ = nullptr;
    QPushButton* busyCancel_ = nullptr;

    QPushButton* applyBtn_ = nullptr;
    QPushButton* closeBtn_ = nullptr;
};

}  // namespace mma::ui
