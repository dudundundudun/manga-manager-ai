#pragma once

#include "core/agent_cli.hpp"
#include "core/ai_cluster.hpp"
#include "core/models.hpp"
#include "core/storage.hpp"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QString>
#include <QThread>
#include <QVBoxLayout>

#include <atomic>
#include <vector>

namespace mma::ui {

struct AiIdentifyUpdate {
    core::Item item;
    QString author;
    QString title;
    QString titleJp;
    QString releaseDate;
    QString sourceUrl;

    bool operator==(const AiIdentifyUpdate& other) const = default;
};

/// Focused dialog for identifying missing/wrong manga authors via AI (G07).
/// Uses unified `cloud_url` (never silently substituting a different server when only legacy
/// `cloud_base_url` exists) and strictly enforces `AiAccessMode::OfflineOnly`.
class AIIdentifyDialog : public QDialog {
    Q_OBJECT

public:
    AIIdentifyDialog(core::Store* store,
                     const std::vector<core::Item>& items,
                     const QMap<QString, QString>& existingAuthorMap,
                     QWidget* parent = nullptr);
    ~AIIdentifyDialog() override;

    /// Build the AIEndpoint for the currently selected provider (enforcing cloud_url & offline-only).
    core::AIEndpoint buildEndpoint() const;

    void startSearch();
    void cancelWorker();
    void waitForWorker(int timeoutMs = 5000);

    /// Populate results directly (for worker completion and deterministic GUI tests).
    void presentResults(const std::vector<core::AIIdentifiedWork>& results);

    /// Accept checked updates (rejecting/closing dialog leaves `acceptedUpdates()` empty).
    bool acceptResults();

    /// Migrate legacy `cloud_base_url` -> `cloud_url` (or clear it) in Store and rebuild provider list.
    bool migrateLegacyCloudConfig(bool adoptLegacyUrl);

    const std::vector<AiIdentifyUpdate>& acceptedUpdates() const noexcept { return acceptedUpdates_; }
    const std::vector<core::AIIdentifiedWork>& results() const noexcept { return results_; }
    QString lastError() const { return lastError_; }
    bool isOfflineOnly() const noexcept { return offlineOnly_; }
    bool needsCloudMigration() const noexcept { return legacyCloudNeedsMigration_; }

    /// Accessors for UI tests.
    QComboBox* providerBox() const noexcept { return providerBox_; }
    QLabel* providerNote() const noexcept { return providerNote_; }
    QLabel* offlineBanner() const noexcept { return offlineBanner_; }
    QLabel* errorBanner() const noexcept { return errorBanner_; }
    QFrame* migrationBanner() const noexcept { return migrationBanner_; }
    QCheckBox* autoApplyCheck() const noexcept { return autoApplyChk_; }
    QPushButton* runButton() const noexcept { return runBtn_; }
    QPushButton* applyButton() const noexcept { return applyBtn_; }
    QPushButton* closeButton() const noexcept { return closeBtn_; }

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    struct ResultRow {
        QCheckBox* check = nullptr;
        core::AIIdentifiedWork work;
        QLineEdit* authorEdit = nullptr;
    };

    void populateProviders();
    void updateProviderNote();
    void clearContent();
    void renderInitialItems();
    void renderResults();
    void updateApplyButton();
    void finishWorker(const std::vector<core::AIIdentifiedWork>& results, const QString& error);

    core::Store* store_ = nullptr;
    std::vector<core::Item> items_;
    QMap<QString, QString> existingAuthorMap_;
    core::JsonObject savedAi_;
    QMap<QString, core::CLIAgentInfo> cliAgents_;
    core::UnslothLocalStatus unslothInfo_;
    bool offlineOnly_ = false;
    bool legacyCloudNeedsMigration_ = false;

    QThread* worker_ = nullptr;
    std::atomic_bool cancelFlag_{false};
    std::vector<core::AIIdentifiedWork> results_;
    std::vector<ResultRow> rows_;
    std::vector<AiIdentifyUpdate> acceptedUpdates_;
    QString lastError_;

    QComboBox* providerBox_ = nullptr;
    QPushButton* runBtn_ = nullptr;
    QLabel* providerNote_ = nullptr;
    QCheckBox* autoApplyChk_ = nullptr;
    QLabel* offlineBanner_ = nullptr;
    QLabel* errorBanner_ = nullptr;
    QFrame* migrationBanner_ = nullptr;
    QLabel* migrationLabel_ = nullptr;

    QFrame* busyRow_ = nullptr;
    QLabel* busyLabel_ = nullptr;
    QProgressBar* busyBar_ = nullptr;
    QPushButton* busyCancel_ = nullptr;

    QScrollArea* scroll_ = nullptr;
    QWidget* content_ = nullptr;
    QVBoxLayout* contentLayout_ = nullptr;

    QPushButton* applyBtn_ = nullptr;
    QPushButton* closeBtn_ = nullptr;
};

}  // namespace mma::ui
