#pragma once

#include "core/models.hpp"
#include "core/organize.hpp"
#include "core/storage.hpp"

#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QString>
#include <QStringList>
#include <QTableWidget>

#include <array>
#include <functional>
#include <map>
#include <vector>

namespace mma::ui {

struct OrganizeDialogOutcome {
    bool accepted = false;
    std::vector<core::OrganizeEntry> entries;
    QString targetDir;
    int modeIndex = 0;  ///< 0 = По автору, 1 = По группе перевода
};

/// Plain-Russian dialog for laying out library editions into `<target>/<owner>/<title>/<edition>` (E07).
class OrganizeDialog : public QDialog {
    Q_OBJECT

public:
    OrganizeDialog(const std::vector<core::Item>& items,
                   const QStringList& sources,
                   const QString& initialTarget,
                   const QString& appDir,
                   core::Store* store,
                   QWidget* parent = nullptr);

    void setTargetDir(const QString& dir);
    void setModeIndex(int modeIndex);
    void fillEmptyWithFallback(const QString& text);
    void fillEmptyFromSourceRoot();
    void selectAllRows(bool checked);
    bool validateAndAccept();

    const OrganizeDialogOutcome& outcome() const noexcept { return outcome_; }
    QString validationError() const { return validationError_; }
    int problemCount() const noexcept { return problemCount_; }

    void setBrowseHook(std::function<QString()> hook) { browseHook_ = std::move(hook); }

    QComboBox* modeCombo() const noexcept { return modeCombo_; }
    QLineEdit* fallbackEdit() const noexcept { return fallbackEdit_; }
    QTableWidget* tableWidget() const noexcept { return table_; }
    QLineEdit* targetEdit() const noexcept { return targetEdit_; }
    QLabel* summaryLabel() const noexcept { return summaryLabel_; }
    QPushButton* applyButton() const noexcept { return applyBtn_; }
    QPushButton* cancelButton() const noexcept { return cancelBtn_; }

private:
    void populateMode();
    void recomputePaths();

    std::vector<core::Item> items_;
    QStringList sources_;
    QString appDir_;
    core::Store* store_ = nullptr;
    std::array<std::map<int, QString>, 2> edits_;
    std::vector<core::OrganizeEntry> chosen_;
    int problemCount_ = 0;
    QString validationError_;
    OrganizeDialogOutcome outcome_;
    std::function<QString()> browseHook_;

    QComboBox* modeCombo_ = nullptr;
    QLineEdit* fallbackEdit_ = nullptr;
    QTableWidget* table_ = nullptr;
    QLineEdit* targetEdit_ = nullptr;
    QLabel* summaryLabel_ = nullptr;
    QPushButton* applyBtn_ = nullptr;
    QPushButton* cancelBtn_ = nullptr;
};

}  // namespace mma::ui
