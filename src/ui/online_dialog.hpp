#pragma once

#include "core/models.hpp"
#include "core/online.hpp"
#include "ui/settings_dialog.hpp"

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
#include <QThread>

#include <any>
#include <functional>
#include <optional>
#include <vector>

namespace mma::ui {

struct OnlineDialogOutcome {
    enum class Action {
        None,
        ApplyMeta,
        LoadBuilder,
        AiMatch,
    };

    Action action = Action::None;
    QString author;
    QString title;
    QString titleJp;
    QString series;
    QString releaseDate;
    QString rjCode;
    QString sourceUrl;
    QStringList tags;
    std::vector<core::Item> items;
    QStringList titles;
    QString source;
};

/// Unified plain-Russian dialog for online metadata lookup, 1-click site directory,
/// and series order import by URL or pasted list (F06).
class OnlineDialog : public QDialog {
    Q_OBJECT

public:
    OnlineDialog(const AppConfig& config,
                 const std::vector<core::Item>& libraryItems,
                 const std::optional<core::Item>& seedItem = std::nullopt,
                 int initialTab = 0,
                 QWidget* parent = nullptr);
    ~OnlineDialog() override;

    void setCandidateVerifier(core::CandidateVerifier verifier) { verifier_ = std::move(verifier); }
    void setOpenUrlHook(std::function<void(const QString&)> hook) { openUrlHook_ = std::move(hook); }
    void setOpenFolderHook(std::function<void(const QString&)> hook) { openFolderHook_ = std::move(hook); }

    /// Programmatic triggers & wait helper for GUI tests.
    void runAutoSearch();
    void fetchFromUrl();
    void applyCurrentHit();
    void showHits(const std::vector<core::OnlineHit>& hits);
    void applyLocalMatch();
    void requestAiMatch();
    void cancelNetwork();
    bool waitForNetwork(int timeoutMs = 10000);

    const OnlineDialogOutcome& outcome() const noexcept { return outcome_; }
    const std::vector<core::OnlineHit>& hits() const noexcept { return hits_; }

    QTabWidget* tabs() const noexcept { return tabs_; }
    QLabel* errorBanner() const noexcept { return errorBanner_; }
    QLineEdit* queryEdit() const noexcept { return queryEdit_; }
    QComboBox* sourceCombo() const noexcept { return sourceBox_; }
    QPushButton* searchButton() const noexcept { return searchBtn_; }
    QListWidget* resultsList() const noexcept { return resultsList_; }
    QLabel* hitInfoLabel() const noexcept { return hitInfo_; }
    QPushButton* applyAuthorButton() const noexcept { return btnApplyAuthor_; }
    QPushButton* toSitesButton() const noexcept { return btnToSites_; }
    QPushButton* loadDlsiteSeriesButton() const noexcept { return btnLoadDlsiteSeries_; }
    QPushButton* openHitButton() const noexcept { return btnOpenHit_; }

    QLineEdit* siteQueryEdit() const noexcept { return siteQuery_; }
    QLineEdit* urlEdit() const noexcept { return urlEdit_; }
    QPushButton* fetchUrlButton() const noexcept { return btnFetchUrl_; }
    QLineEdit* seriesTitleEdit() const noexcept { return seriesTitleEdit_; }
    QLineEdit* seriesAuthorEdit() const noexcept { return seriesAuthorEdit_; }
    QPlainTextEdit* tocEdit() const noexcept { return tocEdit_; }
    QLabel* matchSummaryLabel() const noexcept { return matchSummary_; }
    QPushButton* matchLocalButton() const noexcept { return btnMatchLocal_; }
    QPushButton* matchAiButton() const noexcept { return btnMatchAi_; }

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildSearchTab();
    void buildSitesTab();
    void buildOrderTab();

    void startNetworkTask(const QString& labelText,
                          std::function<std::any(const core::OnlineCancelCheck&)> fn,
                          std::function<void(const std::any&)> onDone);
    void updateHitDetails(int rowIdx);
    void sendHitToSites();
    void loadHitDlsiteSeries();
    void openHitUrl();
    void openSiteTemplate(const QString& urlTemplate);
    void openSeedDir();
    void populateSeriesList(const core::SeriesListResult& res);
    const core::OnlineHit* currentHit() const;

    AppConfig config_;
    std::vector<core::Item> libraryItems_;
    std::optional<core::Item> seedItem_;
    std::vector<core::OnlineHit> hits_;
    QString foundJpTitle_;
    QString foundAuthor_;
    OnlineDialogOutcome outcome_;

    core::CandidateVerifier verifier_;
    std::function<void(const QString&)> openUrlHook_;
    std::function<void(const QString&)> openFolderHook_;

    QThread* worker_ = nullptr;
    bool networkFinished_ = true;

    QLabel* errorBanner_ = nullptr;
    QTabWidget* tabs_ = nullptr;
    QFrame* busyRow_ = nullptr;
    QLabel* busyLabel_ = nullptr;
    QProgressBar* busyBar_ = nullptr;
    QPushButton* busyCancelBtn_ = nullptr;

    // Tab 1
    QLineEdit* queryEdit_ = nullptr;
    QComboBox* sourceBox_ = nullptr;
    QPushButton* searchBtn_ = nullptr;
    QListWidget* resultsList_ = nullptr;
    QLabel* hitInfo_ = nullptr;
    QPushButton* btnApplyAuthor_ = nullptr;
    QPushButton* btnToSites_ = nullptr;
    QPushButton* btnLoadDlsiteSeries_ = nullptr;
    QPushButton* btnOpenHit_ = nullptr;

    // Tab 2
    QLineEdit* siteQuery_ = nullptr;
    QPushButton* btnFillJp_ = nullptr;
    QPushButton* btnFillAuthor_ = nullptr;

    // Tab 3
    QLineEdit* urlEdit_ = nullptr;
    QPushButton* btnFetchUrl_ = nullptr;
    QLineEdit* seriesTitleEdit_ = nullptr;
    QLineEdit* seriesAuthorEdit_ = nullptr;
    QPlainTextEdit* tocEdit_ = nullptr;
    QLabel* matchSummary_ = nullptr;
    QPushButton* btnMatchLocal_ = nullptr;
    QPushButton* btnMatchAi_ = nullptr;
};

}  // namespace mma::ui
