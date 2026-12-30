#pragma once

#include "core/models.hpp"
#include "core/online.hpp"
#include "core/order_verify.hpp"
#include "core/storage.hpp"
#include "ui/settings_dialog.hpp"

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
#include <QString>
#include <QStringList>
#include <QTabWidget>
#include <QTableWidget>
#include <QThread>

#include <atomic>
#include <functional>
#include <optional>
#include <vector>

namespace mma::ui {

struct OrderDialogOutcome {
    enum class Action {
        None,
        ApplyOrder,
        AiVerify,
        LoadBuilder,
        AiMatch,
    };
    Action action = Action::None;
    std::vector<core::Item> items;
    QString title;
    QString author;
    std::optional<core::OrderReport> report;
    QString provider;  ///< "agy_cli" | "codex_cli" | "unsloth" | ""
    bool autoRun = false;
    QStringList titles;
    QString source;
};

/// Background worker thread running multi-site order verification or manual URL fetch.
class OrderNetThread : public QThread {
    Q_OBJECT

public:
    explicit OrderNetThread(std::function<void(const std::atomic_bool&)> fn, QObject* parent = nullptr);
    void cancel() noexcept { cancelled_.store(true); }
    bool isCancelled() const noexcept { return cancelled_.load(); }

protected:
    void run() override;

private:
    std::function<void(const std::atomic_bool&)> fn_;
    std::atomic_bool cancelled_{false};
};

/// Automatic multi-site series order verification & conflict inspection dialog («Найти порядок на сайтах», F07).
/// Shows per-source orderings, Russian discrepancy warnings, and NEVER modifies the Builder queue
/// unless the user explicitly clicks «Применить порядок в Сборку» (or manual match).
class OrderVerifyDialog : public QDialog {
    Q_OBJECT

public:
    OrderVerifyDialog(core::Store* store,
                      const AppConfig& config,
                      const std::vector<core::Item>& queuedItems,
                      const std::vector<core::Item>& libraryItems,
                      const QString& seriesTitle = {},
                      const QString& author = {},
                      bool autoStart = true,
                      QWidget* parent = nullptr);
    ~OrderVerifyDialog() override;

    void setHttpTransport(core::HttpTransport transport) { transport_ = std::move(transport); }
    void setCandidateVerifier(core::CandidateVerifier verifier) { verifier_ = std::move(verifier); }
    void setOpenUrlHook(std::function<bool(const QString&)> hook) { openUrlHook_ = std::move(hook); }
    void setDelayMs(int delayMs) { delayMs_ = delayMs; }

    void startAutoSearch();
    void stopVerify();
    void populateReport(const core::OrderReport& report);
    void applyCurrentOrder();
    void fetchUrl();
    void waitForNetwork(int timeoutMs = 5000);

    const OrderDialogOutcome& outcome() const noexcept { return outcome_; }
    const std::optional<core::OrderReport>& report() const noexcept { return report_; }
    bool isOfflineOnly() const noexcept { return offlineOnly_; }

    /// Accessors for GUI tests and inspection.
    QTabWidget* tabs() const noexcept { return tabs_; }
    QLabel* summaryLabel() const noexcept { return summaryLabel_; }
    QLabel* errorBanner() const noexcept { return errorBanner_; }
    QFrame* warnCard() const noexcept { return warnCard_; }
    QLabel* warnHeading() const noexcept { return warnHeading_; }
    QListWidget* warnList() const noexcept { return warnList_; }
    QComboBox* sourceCombo() const noexcept { return sourceCombo_; }
    QTableWidget* table() const noexcept { return table_; }
    QPushButton* recheckButton() const noexcept { return btnRecheck_; }
    QPushButton* applyButton() const noexcept { return btnApply_; }
    QPushButton* aiAgyButton() const noexcept { return btnAiAgy_; }
    QPushButton* aiCodexButton() const noexcept { return btnAiCodex_; }
    QPushButton* aiUnslothButton() const noexcept { return btnAiUnsloth_; }
    QPushButton* aiLocalButton() const noexcept { return btnAiLocal_; }
    QLineEdit* siteQueryEdit() const noexcept { return siteQuery_; }
    QLineEdit* urlEdit() const noexcept { return urlEdit_; }
    QLineEdit* manualTitleEdit() const noexcept { return manualTitle_; }
    QLineEdit* manualAuthorEdit() const noexcept { return manualAuthor_; }
    QPlainTextEdit* tocEdit() const noexcept { return tocEdit_; }
    QLabel* manualStatusLabel() const noexcept { return manualStatus_; }

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildAutoTab();
    void buildSitesTab();
    void buildManualTab();
    void refreshTable();
    void highlightWarningRows(int rowIdx);
    void handoffToAi(const QString& provider, bool autoRun);
    void manualLocalMatch();
    void manualAiMatch();

    core::Store* store_ = nullptr;
    QString dbPath_;
    AppConfig config_;
    std::vector<core::Item> queuedItems_;
    std::vector<core::Item> libraryItems_;
    QString initialTitle_;
    QString initialAuthor_;
    int delayMs_ = 250;
    bool offlineOnly_ = false;

    core::HttpTransport transport_;
    core::CandidateVerifier verifier_;
    std::function<bool(const QString&)> openUrlHook_;

    OrderNetThread* verifyThread_ = nullptr;
    OrderNetThread* urlThread_ = nullptr;
    std::optional<core::OrderReport> report_;
    OrderDialogOutcome outcome_;

    QLabel* errorBanner_ = nullptr;
    QTabWidget* tabs_ = nullptr;

    // Tab 1
    QLabel* summaryLabel_ = nullptr;
    QFrame* busyRow_ = nullptr;
    QLabel* busyLabel_ = nullptr;
    QProgressBar* busyBar_ = nullptr;
    QPushButton* busyStop_ = nullptr;
    QFrame* warnCard_ = nullptr;
    QLabel* warnHeading_ = nullptr;
    QListWidget* warnList_ = nullptr;
    QComboBox* sourceCombo_ = nullptr;
    QPushButton* btnRecheck_ = nullptr;
    QTableWidget* table_ = nullptr;
    QPushButton* btnAiAgy_ = nullptr;
    QPushButton* btnAiCodex_ = nullptr;
    QPushButton* btnAiUnsloth_ = nullptr;
    QPushButton* btnAiLocal_ = nullptr;
    QPushButton* btnApply_ = nullptr;

    // Tab 2
    QLineEdit* siteQuery_ = nullptr;

    // Tab 3
    QLineEdit* urlEdit_ = nullptr;
    QPushButton* btnFetchUrl_ = nullptr;
    QLineEdit* manualTitle_ = nullptr;
    QLineEdit* manualAuthor_ = nullptr;
    QPlainTextEdit* tocEdit_ = nullptr;
    QLabel* manualStatus_ = nullptr;
};

}  // namespace mma::ui
