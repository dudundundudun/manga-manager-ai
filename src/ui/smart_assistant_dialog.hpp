#pragma once

#include "core/ai_cluster.hpp"
#include "core/models.hpp"
#include "core/online.hpp"
#include "core/order_verify.hpp"
#include "core/relations.hpp"
#include "core/storage.hpp"
#include "ui/ai_identify_dialog.hpp"
#include "ui/settings_dialog.hpp"

#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QFrame>
#include <QLabel>
#include <QListWidget>
#include <QMap>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QString>
#include <QStringList>
#include <QTabWidget>
#include <QThread>

#include <atomic>
#include <functional>
#include <optional>
#include <vector>

namespace mma::ui {

enum class SmartAssistantContext {
    Library = 0,
    Graph = 1,
    Builder = 2,
    Ready = 3,
};

struct CascadeTraceEntry {
    QString stage;   ///< "catalog" | "local_evidence" | "ai" | "manual" | "mcp"
    QString source;  ///< e.g. "DLsite", "E-Hentai", "ИИ (Unsloth Studio)", "Ручной обмен"
    QString status;  ///< "ok" | "gap" | "conflict" | "skipped" | "error"
    QString detail;

    bool operator==(const CascadeTraceEntry& other) const = default;
};

struct SmartMetaSuggestion {
    AiIdentifyUpdate update;
    QStringList tags;
    QString series;
    QString rjCode;
    QString sourceLabel;
    bool fromAi = false;
    bool uncertain = false;
};

struct SmartAssistantOutcome {
    enum class Kind {
        None,
        ApplyMeta,
        ApplyOrder,
        PreviewGraphProposal,
    };

    bool applied = false;
    SmartAssistantContext context = SmartAssistantContext::Library;
    Kind kind = Kind::None;

    std::vector<SmartMetaSuggestion> metaSuggestions;
    std::vector<core::Item> orderedItems;
    QString seriesTitle;
    QString seriesAuthor;
    std::optional<core::ExternalProposal> graphProposal;
    QString proposalId;

    QStringList sourcesUsed;
    bool aiEscalated = false;
    QString escalationReason;
};

/// Unified context-aware «Умный помощник» (G13) combining the 6 workflows
/// (OnlineDialog, OrderVerifyDialog, AIDialog, ExternalAIDialog, AIIdentifyDialog, ManualTocDialog)
/// under shared access-mode settings with a catalog-first, gap/conflict-AI-escalation cascade,
/// source attribution, visual preview, manual JSON/TOC exchange, MCP inbox, and safe cancellation.
class SmartAssistantDialog : public QDialog {
    Q_OBJECT

public:
    SmartAssistantDialog(core::Store* store,
                         const AppConfig& config,
                         SmartAssistantContext context,
                         const std::vector<core::Item>& allItems,
                         const std::vector<core::Item>& focusItems,
                         const std::vector<core::GraphEdge>& existingEdges = {},
                         const QString& seriesTitle = {},
                         const QString& author = {},
                         QWidget* parent = nullptr);
    ~SmartAssistantDialog() override;

    static QString contextTitle(SmartAssistantContext ctx);
    static QString contextCode(SmartAssistantContext ctx);

    /// Optional hooks for deterministic testing & opening classic specialized dialogs.
    void setHttpTransport(core::HttpTransport transport) { transport_ = std::move(transport); }
    void setCandidateVerifier(core::CandidateVerifier verifier) { verifier_ = std::move(verifier); }
    void setOrderVerifyDelayMs(int delayMs) { orderDelayMs_ = delayMs; }
    void setOpenSettingsHook(std::function<void()> hook) { openSettingsHook_ = std::move(hook); }
    void setOpenClassicDialogHook(std::function<void(const QString&)> hook) {
        openClassicDialogHook_ = std::move(hook);
    }

    /// Resolve the best currently permitted AI endpoint obeying G12 access_mode & explicit cloud consent.
    /// Returns std::nullopt if no permitted AI provider is configured/allowed.
    std::optional<core::AIEndpoint> resolveAllowedAiEndpoint(QString* labelOut = nullptr) const;

    /// Run the smart cascade (allowed catalogs first -> permitted AI only on gap or conflict).
    void runSmartCascade();
    void cancelCascade();
    void waitForCascade(int timeoutMs = 10000);

    /// Parse pasted JSON or chapter TOC lines on Tab 1 into visual preview (never auto-applies).
    bool parseManualInput();

    /// Load a pending MCP proposal (Graph or Builder) on Tab 2 into visual preview.
    void refreshMcpInbox();
    bool previewMcpProposal(int index);

    /// Explicitly accept current visual preview into `outcome()` (cancel/reject leaves applied=false).
    bool applyPreview();

    SmartAssistantContext context() const noexcept { return context_; }
    const SmartAssistantOutcome& outcome() const noexcept { return outcome_; }
    const std::vector<CascadeTraceEntry>& cascadeTrace() const noexcept { return trace_; }
    const std::vector<SmartMetaSuggestion>& previewMeta() const noexcept { return previewMeta_; }
    const std::vector<core::Item>& previewOrder() const noexcept { return previewOrder_; }
    const std::optional<core::ExternalProposal>& previewGraphProposal() const noexcept {
        return previewGraph_;
    }
    bool isOfflineOnly() const noexcept { return offlineOnly_; }
    bool isCloudAllowed() const noexcept { return cloudAllowed_; }
    bool didEscalateToAi() const noexcept { return aiEscalated_; }
    QString escalationReason() const { return escalationReason_; }
    QString lastError() const { return lastError_; }
    QString manualPromptText() const { return manualPromptText_; }

    /// Widget accessors for UI inspection & GUI tests.
    QTabWidget* tabs() const noexcept { return tabs_; }
    QLabel* contextHeaderLabel() const noexcept { return contextHeader_; }
    QLabel* modeBadgeLabel() const noexcept { return modeBadge_; }
    QLabel* errorBanner() const noexcept { return errorBanner_; }
    QPushButton* runCascadeButton() const noexcept { return runBtn_; }
    QPushButton* stopButton() const noexcept { return stopBtn_; }
    QListWidget* sourcesList() const noexcept { return sourcesList_; }
    QListWidget* previewList() const noexcept { return previewList_; }
    QLabel* previewSummaryLabel() const noexcept { return previewSummary_; }
    QPlainTextEdit* manualInputEdit() const noexcept { return manualInputEdit_; }
    QLabel* manualStatusLabel() const noexcept { return manualStatus_; }
    QListWidget* mcpInboxList() const noexcept { return mcpInboxList_; }
    QPushButton* applyButton() const noexcept { return applyBtn_; }
    QPushButton* cancelButton() const noexcept { return cancelBtn_; }

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    struct CascadeWorkerOutput {
        std::vector<CascadeTraceEntry> trace;
        std::vector<SmartMetaSuggestion> metaSuggestions;
        std::vector<core::Item> orderedItems;
        QString seriesTitle;
        QString seriesAuthor;
        std::optional<core::ExternalProposal> graphProposal;
        QStringList sourcesUsed;
        bool aiEscalated = false;
        QString escalationReason;
        QString summary;
        QString error;
    };

    void reloadSharedSettings();
    void buildCascadeTab();
    void buildManualTab();
    void buildMcpAndClassicTab();
    void prepareManualPrompt();
    void renderPreview();
    void finishCascade(CascadeWorkerOutput out);
    CascadeWorkerOutput executeCascadeInWorker(const std::atomic_bool& cancelled,
                                               const std::function<void(const QString&)>& onProgress) const;

    core::Store* store_ = nullptr;
    QString dbPath_;
    AppConfig config_;
    SmartAssistantContext context_ = SmartAssistantContext::Library;
    std::vector<core::Item> allItems_;
    std::vector<core::Item> focusItems_;
    std::vector<core::GraphEdge> existingEdges_;
    QString initialTitle_;
    QString initialAuthor_;

    core::JsonObject savedAi_;
    bool offlineOnly_ = false;
    bool cloudAllowed_ = false;
    bool allowCoverSha1_ = true;

    core::HttpTransport transport_;
    core::CandidateVerifier verifier_;
    int orderDelayMs_ = 100;
    std::function<void()> openSettingsHook_;
    std::function<void(const QString&)> openClassicDialogHook_;

    QThread* worker_ = nullptr;
    std::atomic_bool cancelFlag_{false};

    // Preview state (only committed to outcome_ on explicit applyPreview())
    std::vector<CascadeTraceEntry> trace_;
    std::vector<SmartMetaSuggestion> previewMeta_;
    std::vector<core::Item> previewOrder_;
    QString previewTitle_;
    QString previewAuthor_;
    std::optional<core::ExternalProposal> previewGraph_;
    QString previewProposalId_;
    QStringList sourcesUsed_;
    bool aiEscalated_ = false;
    QString escalationReason_;
    QString previewSummaryText_;
    QString lastError_;
    SmartAssistantOutcome outcome_;

    QString manualPromptText_;
    QMap<QString, QString> manualShortMap_;

    // MCP inbox storage
    std::vector<core::AiProposal> mcpGraphProposals_;
    core::JsonArray mcpBuilderProposals_;

    QLabel* contextHeader_ = nullptr;
    QLabel* modeBadge_ = nullptr;
    QLabel* errorBanner_ = nullptr;
    QTabWidget* tabs_ = nullptr;

    // Tab 0: Smart Cascade & Preview
    QPushButton* runBtn_ = nullptr;
    QFrame* busyRow_ = nullptr;
    QLabel* busyLabel_ = nullptr;
    QProgressBar* busyBar_ = nullptr;
    QPushButton* stopBtn_ = nullptr;
    QListWidget* sourcesList_ = nullptr;
    QLabel* previewSummary_ = nullptr;
    QListWidget* previewList_ = nullptr;

    // Tab 1: Manual Exchange
    QLabel* manualCopyStatus_ = nullptr;
    QPlainTextEdit* manualInputEdit_ = nullptr;
    QLabel* manualStatus_ = nullptr;

    // Tab 2: MCP Inbox & Classic Windows
    QListWidget* mcpInboxList_ = nullptr;

    // Footer
    QPushButton* applyBtn_ = nullptr;
    QPushButton* cancelBtn_ = nullptr;
};

}  // namespace mma::ui
