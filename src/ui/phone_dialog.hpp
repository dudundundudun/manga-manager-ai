#pragma once

#include "core/json_codec.hpp"
#include "core/phone_session.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace mma::ui {

class MainWindow;

/// Explicit opt-in dialog for local Wi-Fi + QR browser reading & optional OPDS 1.2/PSE catalog (L01–L02).
/// Always starts inactive (off by default); defaults to a single selected ready collection;
/// publishing the entire collection and enabling OPDS each require explicit user opt-in.
/// Revokes access on stop, expiry, close, profile switch, collection removal, or G12 offline mode.
class PhoneDialog final : public QDialog {
    Q_OBJECT

public:
    using TransportFactory = std::function<std::unique_ptr<core::PhoneTransport>()>;

    PhoneDialog(MainWindow& window,
                const core::JsonObject& initialPlan,
                TransportFactory transportFactory = {},
                core::PhoneSession::Clock clock = {},
                QWidget* parent = nullptr);
    ~PhoneDialog() override;

    void refreshNetworks();
    bool startSharing();
    void revokeSharing();

    core::PhoneSession& session() noexcept { return session_; }
    const core::PhoneSession& session() const noexcept { return session_; }
    bool isOfflineBlocked() const;

    QComboBox* scopeCombo() const noexcept { return scopeCombo_; }
    QComboBox* bookCombo() const noexcept { return bookCombo_; }
    QListWidget* worksList() const noexcept { return worksList_; }
    QCheckBox* publishAllConfirmCheck() const noexcept { return publishAllConfirmCheck_; }
    QCheckBox* opdsCheck() const noexcept { return opdsCheck_; }
    QComboBox* networkCombo() const noexcept { return networkCombo_; }
    QComboBox* minutesCombo() const noexcept { return minutesCombo_; }
    QPushButton* refreshNetworksButton() const noexcept { return refreshNetworksBtn_; }
    QPushButton* startButton() const noexcept { return startBtn_; }
    QPushButton* stopButton() const noexcept { return stopBtn_; }
    QPushButton* copyOpdsUrlButton() const noexcept { return copyOpdsUrlBtn_; }
    QLabel* statusLabel() const noexcept { return statusLabel_; }
    QLabel* addressLabel() const noexcept { return addressLabel_; }
    QLabel* opdsInfoLabel() const noexcept { return opdsInfoLabel_; }
    QLabel* syncStatusLabel() const noexcept { return syncStatusLabel_; }
    QLabel* qrLabel() const noexcept { return qrLabel_; }
    QLabel* errorLabel() const noexcept { return errorLabel_; }

protected:
    void done(int result) override;
    void closeEvent(QCloseEvent* event) override;

private:
    bool isPlanActiveInStore(const core::JsonObject& plan) const;
    bool areActivePlansStillValid() const;
    void reloadActivePlans(const QString& preferredSeries);
    std::vector<core::JsonObject> selectedPlans() const;
    std::optional<core::PhoneNetwork> selectedNetwork() const;
    QString currentScope() const;
    void onPolicyChanged();
    void updateUi();

    MainWindow& window_;
    QString dbPath_;
    core::PhoneSession session_;
    std::vector<core::JsonObject> plans_;
    QList<core::PhoneNetwork> networks_;
    std::vector<core::JsonObject> activePlans_;

    QComboBox* scopeCombo_ = nullptr;
    QComboBox* bookCombo_ = nullptr;
    QListWidget* worksList_ = nullptr;
    QCheckBox* publishAllConfirmCheck_ = nullptr;
    QCheckBox* opdsCheck_ = nullptr;
    QComboBox* networkCombo_ = nullptr;
    QComboBox* minutesCombo_ = nullptr;
    QPushButton* refreshNetworksBtn_ = nullptr;
    QPushButton* startBtn_ = nullptr;
    QPushButton* stopBtn_ = nullptr;
    QPushButton* copyOpdsUrlBtn_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    QLabel* addressLabel_ = nullptr;
    QLabel* opdsInfoLabel_ = nullptr;
    QLabel* syncStatusLabel_ = nullptr;
    QLabel* qrLabel_ = nullptr;
    QLabel* errorLabel_ = nullptr;
    QTimer uiTimer_;
};

}  // namespace mma::ui
