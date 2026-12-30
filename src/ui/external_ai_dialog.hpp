#pragma once

#include "core/agent_cli.hpp"
#include "core/ai_cluster.hpp"
#include "core/mcp_clients.hpp"
#include "core/models.hpp"
#include "core/relations.hpp"
#include "core/storage.hpp"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QString>
#include <QTabWidget>
#include <QThread>

#include <atomic>
#include <optional>
#include <vector>

namespace mma::ui {

struct ExternalAiDialogOutcome {
    bool accepted = false;
    core::ExternalProposal proposal;
    QString proposalId;
};

/// Unified Graph AI Bridge dialog (G08 — mirrors ui/external_ai_dialog.py):
/// Tab 1: Direct request to Unsloth (Studio / .gguf), CLI Agents, Local Server, or Cloud API
/// Tab 2: Incoming MCP proposals preview/management (+ MCP config hook for G11)
/// Tab 3: Copy / Paste JSON exchange for any AI chat (zero setup)
class ExternalAIDialog : public QDialog {
    Q_OBJECT

public:
    ExternalAIDialog(core::Store* store,
                     const std::vector<core::Item>& visibleItems,
                     const std::vector<core::Item>& allItems,
                     const std::vector<core::GraphEdge>& existingEdges = {},
                     const QString& authorLabel = {},
                     QWidget* parent = nullptr);
    ~ExternalAIDialog() override;

    /// Build the AIEndpoint for the currently selected direct provider.
    core::AIEndpoint buildDirectEndpoint() const;

    /// Launch direct AI relation mapping in background thread (or cancel/wait).
    void runDirectAi();
    void cancelDirectAi();
    void waitForWorker(int timeoutMs = 5000);

    /// Probe Unsloth Studio or another loopback local server.
    core::LocalServerProbeResult probeUnsloth();
    core::LocalServerProbeResult probeOtherServer();

    /// Complete direct AI result cleanly (also callable from tests).
    void onDirectAiDone(const std::optional<core::ExternalProposal>& proposal, const QString& error);

    /// Parse pasted JSON reply on Tab 3 into `outcome()` and accept dialog for graph preview.
    bool parsePastedReply();

    /// Refresh/preview/delete incoming MCP proposals on Tab 2.
    void refreshProposals();
    bool previewSelectedProposal();
    bool deleteSelectedProposal();

    /// 1-click MCP client registration & Unsloth JSON export on Tab 2 (G11).
    bool connectMcpClientById(const QString& clientId, QString* errorOut = nullptr);
    bool exportUnslothMcpJsonTo(const QString& filePath, QString* errorOut = nullptr);
    void refreshMcpClients();

    const ExternalAiDialogOutcome& outcome() const noexcept { return outcome_; }
    QString promptText() const { return promptText_; }
    const QMap<QString, QString>& shortMap() const noexcept { return shortMap_; }
    QString lastError() const { return lastError_; }
    bool isOfflineOnly() const noexcept { return offlineOnly_; }

    /// Accessors for GUI tests & G11 MCP client integration.
    QTabWidget* tabs() const noexcept { return tabs_; }
    QComboBox* directProviderBox() const noexcept { return directProvider_; }
    QLineEdit* unslothUrlEdit() const noexcept { return unslothUrl_; }
    QLineEdit* unslothKeyEdit() const noexcept { return unslothKey_; }
    QComboBox* unslothModelBox() const noexcept { return unslothModel_; }
    QComboBox* ggufCombo() const noexcept { return ggufCombo_; }
    QComboBox* serverUrlBox() const noexcept { return serverUrl_; }
    QPushButton* directRunButton() const noexcept { return directRunBtn_; }
    QLabel* directErrorLabel() const noexcept { return directError_; }
    QListWidget* proposalsList() const noexcept { return propList_; }
    QPushButton* previewMcpButton() const noexcept { return btnPreviewMcp_; }
    QPushButton* deleteMcpButton() const noexcept { return btnDelMcp_; }
    QLabel* mcpSetupStatusLabel() const noexcept { return mcpSetupStatus_; }
    QPlainTextEdit* replyEdit() const noexcept { return replyEdit_; }
    QLabel* copyStatusLabel() const noexcept { return copyStatus_; }

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildDirectAiTab();
    void buildMcpTab();
    void buildCopyPasteTab();
    void updateDirectUi();
    void saveDirectPrefs();
    QString selectedGgufPath() const;

    core::Store* store_ = nullptr;
    QString dbPath_;
    std::vector<core::Item> visibleItems_;
    std::vector<core::Item> allItems_;
    std::vector<core::Item> scopeItems_;
    std::vector<core::GraphEdge> existingEdges_;
    QString authorLabel_;
    QString promptText_;
    QMap<QString, QString> shortMap_;
    core::JsonObject savedAi_;
    QMap<QString, core::CLIAgentInfo> cliAgents_;
    core::UnslothLocalStatus unslothInfo_;
    bool offlineOnly_ = false;

    QThread* worker_ = nullptr;
    std::atomic_bool cancelFlag_{false};
    std::vector<core::AiProposal> storedProposals_;
    ExternalAiDialogOutcome outcome_;
    QString lastError_;

    QTabWidget* tabs_ = nullptr;

    // Tab 1: Direct AI
    QLabel* directError_ = nullptr;
    QComboBox* directProvider_ = nullptr;
    QStackedWidget* directStack_ = nullptr;
    QLineEdit* unslothUrl_ = nullptr;
    QComboBox* unslothModel_ = nullptr;
    QLineEdit* unslothKey_ = nullptr;
    QLabel* unslothStatus_ = nullptr;
    QComboBox* ggufCombo_ = nullptr;
    QLabel* cliNote_ = nullptr;
    QCheckBox* cliWebCheck_ = nullptr;
    QComboBox* serverUrl_ = nullptr;
    QLabel* srvStatus_ = nullptr;
    QFrame* busyRow_ = nullptr;
    QLabel* busyLabel_ = nullptr;
    QProgressBar* busyBar_ = nullptr;
    QPushButton* directRunBtn_ = nullptr;

    // Tab 2: MCP Proposals & 1-click client setup (G11)
    QListWidget* propList_ = nullptr;
    QPushButton* btnPreviewMcp_ = nullptr;
    QPushButton* btnDelMcp_ = nullptr;
    QMap<QString, QPushButton*> mcpClientBtns_;
    QMap<QString, QLabel*> mcpClientBadges_;
    QLabel* mcpSetupStatus_ = nullptr;

    // Tab 3: Copy / Paste JSON
    QLabel* copyStatus_ = nullptr;
    QPlainTextEdit* replyEdit_ = nullptr;
};

}  // namespace mma::ui
