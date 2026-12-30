#pragma once

#include "core/builder.hpp"
#include "core/json_codec.hpp"
#include "core/reading_state.hpp"

#include <QFrame>
#include <QLabel>
#include <QListWidget>
#include <QMap>
#include <QPushButton>
#include <QString>
#include <QWidget>

#include <optional>
#include <vector>

namespace mma::ui {

/// Visual shelf of published collections («Готовые», E06) with separate actions for
/// published collections (open, edit, rollback, forget, delete) and old `.mma-*` backups.
class ReadyView : public QWidget {
    Q_OBJECT

public:
    explicit ReadyView(QWidget* parent = nullptr);

    void setPlans(const std::vector<core::JsonObject>& plans);
    void setReadingStates(const QMap<QString, core::ReadingProgress>& readingStates);
    void setBackupSummary(const std::vector<core::BackupEntry>& backups);

    std::optional<core::JsonObject> currentPlan() const;
    int planCount() const noexcept { return static_cast<int>(plans_.size()); }
    int backupCount() const noexcept { return static_cast<int>(backups_.size()); }
    qint64 backupBytes() const noexcept { return backupBytes_; }

    /// Accessors for UI inspection and GUI tests.
    QListWidget* gridWidget() const noexcept { return grid_; }
    QLabel* countBadge() const noexcept { return countTag_; }
    QLabel* emptyLabel() const noexcept { return emptyLabel_; }
    QLabel* infoLabel() const noexcept { return info_; }
    QPushButton* readButton() const noexcept { return btnRead_; }
    QPushButton* phoneButton() const noexcept { return btnPhone_; }
    QPushButton* pdfButton() const noexcept { return btnPdf_; }
    QPushButton* openButton() const noexcept { return btnOpen_; }
    QPushButton* editButton() const noexcept { return btnEdit_; }
    QPushButton* rollbackButton() const noexcept { return btnRollback_; }
    QPushButton* forgetButton() const noexcept { return btnForget_; }
    QPushButton* cleanupBackupsButton() const noexcept { return btnBackups_; }

signals:
    void readPlanRequested(const core::JsonObject& plan);
    void phoneReadRequested(const core::JsonObject& plan);
    void exportPdfRequested(const core::JsonObject& plan);
    void openPlanRequested(const core::JsonObject& plan);
    void revealPlanRequested(const core::JsonObject& plan);
    void editPlanRequested(const core::JsonObject& plan);
    void rollbackRequested(const core::JsonObject& plan);
    void forgetRequested(const core::JsonObject& plan);
    void deletePlanRequested(const core::JsonObject& plan);
    void openRelationsRequested(const core::JsonObject& plan);
    void cleanupBackupsRequested();

private:
    void updateBar();
    void showContextMenu(const QPoint& pos);

    std::vector<core::JsonObject> plans_;
    QMap<QString, core::ReadingProgress> readingStates_;
    std::vector<core::BackupEntry> backups_;
    qint64 backupBytes_ = 0;

    QLabel* heading_ = nullptr;
    QLabel* countTag_ = nullptr;
    QPushButton* btnPhone_ = nullptr;
    QPushButton* btnPdf_ = nullptr;
    QPushButton* btnBackups_ = nullptr;
    QLabel* emptyLabel_ = nullptr;
    QFrame* gridWrap_ = nullptr;
    QListWidget* grid_ = nullptr;

    QLabel* info_ = nullptr;
    QPushButton* btnRead_ = nullptr;
    QPushButton* btnOpen_ = nullptr;
    QPushButton* btnEdit_ = nullptr;
    QPushButton* btnRollback_ = nullptr;
    QPushButton* btnForget_ = nullptr;
};

}  // namespace mma::ui
