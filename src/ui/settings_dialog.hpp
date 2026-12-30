#pragma once

#include "core/ai_cluster.hpp"
#include "core/json_codec.hpp"
#include "core/mcp_clients.hpp"
#include "core/online.hpp"
#include "core/semantic_search.hpp"
#include "core/smart_vision.hpp"
#include "core/storage.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QPushButton>
#include <QRadioButton>
#include <QString>
#include <QStringList>
#include <QTableWidget>
#include <QTabWidget>
#include <QToolButton>

#include <functional>
#include <vector>

namespace mma::ui {

struct AppConfig {
    QStringList sources;
    QString target;
    QString archive;  ///< "" | ".cbz" | ".zip"
    QString catalogLayout = QStringLiteral("author_folder");
    int pageDigits = 3;
    bool exportComicInfo = false;
    bool offlineOnly = false;
    bool allowCoverSha1 = true;
    bool autoCheckChronology = true;  ///< Quietly verify chronology & release dates via JP stores in background
    std::vector<core::SiteEntry> sites;
    QMap<QString, QString> exhentaiCookies;
    QStringList harvesterRoots;  ///< Empty disables the download monitor.

    core::JsonObject toJson() const;
    static AppConfig fromJson(const core::JsonValue& v);
    bool operator==(const AppConfig& other) const = default;
};

struct SettingsOutcome {
    bool accepted = false;
    bool toggleDemo = false;
    bool detailedLog = false;
    AppConfig config;
    core::JsonObject aiSettings;
    bool hasAiSettings = false;
};

/// Plain-Russian Settings dialog: source folders, target catalog folder, layout, digits,
/// archive format, Sites/ExHentai, AI & Agents (unified cloud_url + access mode), detailed log, and demo switch.
class SettingsDialog : public QDialog {
    Q_OBJECT

public:
    SettingsDialog(const AppConfig& initialConfig,
                   const QString& profileDir,
                   const QString& logFilePath,
                   bool demo,
                   bool preview,
                   std::function<void()> openLogCallback = {},
                   QWidget* parent = nullptr,
                   core::Store* store = nullptr);

    void addSourcePath(const QString& path);
    void setSources(const QStringList& paths);
    void setHarvesterRoots(const QStringList& paths);
    void setTargetPath(const QString& path);
    void setCatalogLayout(const QString& layoutCode);
    void setPageDigits(int digits);
    void setArchiveFormat(const QString& ext);
    void setExportComicInfo(bool enabled);
    void setAiAccessMode(const QString& modeCode);
    void setCloudConsent(bool enabled);
    void setCoverSha1Allowed(bool enabled);
    void setAutoCheckChronology(bool enabled);
    void setAdvancedAiExpanded(bool expanded);
    void setAdvancedSitesExpanded(bool expanded);
    void addSiteRow(const QString& name = QStringLiteral("Новый сайт"),
                    const QString& category = QStringLiteral("order"),
                    const QString& url = QStringLiteral("https://example.com/?q={query}"));
    void removeSelectedSiteRow();
    void resetDefaultSites();
    bool importExhentaiCookiesText(const QString& rawText);
    QPair<bool, QString> probeExhentaiCookies();
    bool migrateLegacyCloudConfig(bool adoptLegacyUrl);
    core::LocalServerProbeResult probeUnslothStudio();
    core::CloudProbeResult probeCloudApi();
    bool connectMcpClientById(const QString& clientId, QString* errorOut = nullptr);
    bool exportUnslothMcpJsonTo(const QString& filePath, QString* errorOut = nullptr);
    void refreshMcpClientStatuses();
    core::SmartVisionStatus refreshSmartVisionStatus();
    core::SmartVisionInstallResult installSmartVisionPackage(const core::SmartVisionPackageSpec& spec);
    bool uninstallSmartVision(QString* errorOut = nullptr);
    void setSmartVisionEnabled(bool enabled);
    core::SemanticIndexInfo refreshSemanticIndexStatus();
    void setSemanticSearchEnabled(bool enabled);
    bool deleteSemanticIndex(QString* errorOut = nullptr);

    /// Validate directories via `core::validateDirs` and accept settings; returns false on validation error.
    bool applyAndAccept();

    const SettingsOutcome& outcome() const noexcept { return outcome_; }
    QString validationError() const { return validationError_; }

    QTabWidget* tabs() const noexcept { return tabs_; }
    QListWidget* sourcesList() const noexcept { return sourcesList_; }
    QLineEdit* targetEdit() const noexcept { return targetEdit_; }
    QComboBox* layoutCombo() const noexcept { return layoutCombo_; }
    QComboBox* digitsCombo() const noexcept { return digitsCombo_; }
    QComboBox* archiveCombo() const noexcept { return archiveCombo_; }
    QCheckBox* exportComicInfoCheck() const noexcept { return exportComicInfoCheck_; }
    QCheckBox* autoChronologyCheck() const noexcept { return autoChronologyCheck_; }
    QTableWidget* sitesTable() const noexcept { return sitesTable_; }
    QPushButton* addSiteButton() const noexcept { return addSiteBtn_; }
    QPushButton* removeSiteButton() const noexcept { return removeSiteBtn_; }
    QPushButton* resetSitesButton() const noexcept { return resetSitesBtn_; }
    QLineEdit* exMemberEdit() const noexcept { return exMemberEdit_; }
    QLineEdit* exPassEdit() const noexcept { return exPassEdit_; }
    QLineEdit* exIgneousEdit() const noexcept { return exIgneousEdit_; }
    QLabel* exStatusLabel() const noexcept { return exStatusLabel_; }
    QComboBox* aiAccessModeCombo() const noexcept { return aiAccessModeCombo_; }
    QRadioButton* modeAutoRadio() const noexcept { return modeAutoRadio_; }
    QRadioButton* modeOfflineRadio() const noexcept { return modeOfflineRadio_; }
    QRadioButton* modeCloudRadio() const noexcept { return modeCloudRadio_; }
    QCheckBox* cloudConsentCheck() const noexcept { return cloudConsentCheck_; }
    QCheckBox* coverSha1Check() const noexcept { return coverSha1Check_; }
    QToolButton* advancedAiToggle() const noexcept { return advancedAiToggle_; }
    QWidget* advancedAiContainer() const noexcept { return advancedAiContainer_; }
    QToolButton* advancedSitesToggle() const noexcept { return advancedSitesToggle_; }
    QWidget* advancedSitesContainer() const noexcept { return advancedSitesContainer_; }
    QLineEdit* unslothUrlEdit() const noexcept { return unslothUrlEdit_; }
    QLineEdit* unslothKeyEdit() const noexcept { return unslothKeyEdit_; }
    QComboBox* unslothModelCombo() const noexcept { return unslothModelCombo_; }
    QComboBox* ggufPathCombo() const noexcept { return ggufPathCombo_; }
    QComboBox* cloudPresetCombo() const noexcept { return cloudPresetCombo_; }
    QLineEdit* cloudUrlEdit() const noexcept { return cloudUrlEdit_; }
    QLineEdit* cloudModelEdit() const noexcept { return cloudModelEdit_; }
    QLineEdit* cloudKeyEdit() const noexcept { return cloudKeyEdit_; }
    QLabel* cloudStatusLabel() const noexcept { return cloudStatusLabel_; }
    QFrame* cloudMigrationBanner() const noexcept { return cloudMigrationBanner_; }
    QComboBox* localServerUrlCombo() const noexcept { return localServerUrlCombo_; }
    QLabel* mcpStatusLabel() const noexcept { return mcpStatusLabel_; }
    QPushButton* mcpConnectButton(const QString& clientId) const { return mcpConnectBtns_.value(clientId, nullptr); }
    QLabel* mcpClientBadge(const QString& clientId) const { return mcpClientBadges_.value(clientId, nullptr); }
    QPushButton* unslothMcpExportButton() const noexcept { return unslothMcpExportBtn_; }
    QCheckBox* smartVisionEnabledCheck() const noexcept { return smartVisionEnabledCheck_; }
    QComboBox* smartVisionProviderCombo() const noexcept { return smartVisionProviderCombo_; }
    QLabel* smartVisionStatusLabel() const noexcept { return smartVisionStatusLabel_; }
    QPushButton* smartVisionInstallButton() const noexcept { return smartVisionInstallBtn_; }
    QPushButton* smartVisionUninstallButton() const noexcept { return smartVisionUninstallBtn_; }
    QCheckBox* semanticSearchEnabledCheck() const noexcept { return semanticSearchEnabledCheck_; }
    QLabel* semanticIndexStatusLabel() const noexcept { return semanticIndexStatusLabel_; }
    QPushButton* deleteSemanticIndexButton() const noexcept { return deleteSemanticIndexBtn_; }
    QCheckBox* detailedLogCheck() const noexcept { return detailedLogCheck_; }
    QPushButton* openLogButton() const noexcept { return openLogBtn_; }
    QPushButton* demoButton() const noexcept { return demoBtn_; }
    QPushButton* saveButton() const noexcept { return saveBtn_; }
    QPushButton* cancelButton() const noexcept { return cancelBtn_; }

private:
    QString startBrowseDir(bool forTarget) const;
    void loadSitesTable(const std::vector<core::SiteEntry>& entries);
    void buildAiTab();
    void syncAccessModeUi(const QString& modeCode, bool fromCombo);
    QString selectedGgufPath() const;

    QString profileDir_;
    QString logFilePath_;
    bool demo_ = false;
    bool preview_ = false;
    core::Store* store_ = nullptr;
    core::JsonObject savedAi_;
    std::function<void()> openLogCallback_;
    SettingsOutcome outcome_;
    QString validationError_;

    QTabWidget* tabs_ = nullptr;
    QListWidget* sourcesList_ = nullptr;
    QListWidget* harvesterList_ = nullptr;
    QLineEdit* targetEdit_ = nullptr;
    QComboBox* layoutCombo_ = nullptr;
    QComboBox* digitsCombo_ = nullptr;
    QComboBox* archiveCombo_ = nullptr;
    QCheckBox* exportComicInfoCheck_ = nullptr;
    QTableWidget* sitesTable_ = nullptr;
    QPushButton* addSiteBtn_ = nullptr;
    QPushButton* removeSiteBtn_ = nullptr;
    QPushButton* resetSitesBtn_ = nullptr;
    QLineEdit* exMemberEdit_ = nullptr;
    QLineEdit* exPassEdit_ = nullptr;
    QLineEdit* exIgneousEdit_ = nullptr;
    QLabel* exStatusLabel_ = nullptr;
    QToolButton* advancedSitesToggle_ = nullptr;
    QWidget* advancedSitesContainer_ = nullptr;
    QCheckBox* coverSha1SitesCheck_ = nullptr;
    QCheckBox* autoChronologyCheck_ = nullptr;
    QLabel* sitesModeHintLabel_ = nullptr;

    QComboBox* aiAccessModeCombo_ = nullptr;
    QRadioButton* modeAutoRadio_ = nullptr;
    QRadioButton* modeOfflineRadio_ = nullptr;
    QRadioButton* modeCloudRadio_ = nullptr;
    QCheckBox* cloudConsentCheck_ = nullptr;
    QLabel* accessModeHintLabel_ = nullptr;
    QToolButton* advancedAiToggle_ = nullptr;
    QWidget* advancedAiContainer_ = nullptr;
    QCheckBox* coverSha1Check_ = nullptr;
    QLineEdit* unslothUrlEdit_ = nullptr;
    QLineEdit* unslothKeyEdit_ = nullptr;
    QComboBox* unslothModelCombo_ = nullptr;
    QLabel* unslothStatusLabel_ = nullptr;
    QComboBox* ggufPathCombo_ = nullptr;
    QFrame* cloudMigrationBanner_ = nullptr;
    QComboBox* cloudPresetCombo_ = nullptr;
    QLineEdit* cloudUrlEdit_ = nullptr;
    QLineEdit* cloudModelEdit_ = nullptr;
    QLineEdit* cloudKeyEdit_ = nullptr;
    QLabel* cloudStatusLabel_ = nullptr;
    QComboBox* localServerUrlCombo_ = nullptr;
    QLabel* localServerStatusLabel_ = nullptr;
    QMap<QString, QPushButton*> mcpConnectBtns_;
    QMap<QString, QLabel*> mcpClientBadges_;
    QLabel* mcpStatusLabel_ = nullptr;
    QPushButton* unslothMcpExportBtn_ = nullptr;
    QCheckBox* smartVisionEnabledCheck_ = nullptr;
    QComboBox* smartVisionProviderCombo_ = nullptr;
    QLabel* smartVisionStatusLabel_ = nullptr;
    QPushButton* smartVisionInstallBtn_ = nullptr;
    QPushButton* smartVisionUninstallBtn_ = nullptr;
    QCheckBox* semanticSearchEnabledCheck_ = nullptr;
    QLabel* semanticIndexStatusLabel_ = nullptr;
    QPushButton* deleteSemanticIndexBtn_ = nullptr;

    QCheckBox* detailedLogCheck_ = nullptr;
    QPushButton* openLogBtn_ = nullptr;
    QPushButton* demoBtn_ = nullptr;
    QPushButton* saveBtn_ = nullptr;
    QPushButton* cancelBtn_ = nullptr;
};

}  // namespace mma::ui
