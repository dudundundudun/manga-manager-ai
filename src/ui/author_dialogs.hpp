#pragma once

#include "core/authors.hpp"
#include "core/models.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QString>
#include <QStringList>

#include <vector>

namespace mma::ui {

/// Dialog for merging 1+ source author groups into a chosen canonical author name.
class MergeAuthorsDialog : public QDialog {
    Q_OBJECT

public:
    MergeAuthorsDialog(const QStringList& sourceNames,
                       const QString& suggestedTarget,
                       const QStringList& existingTargets = {},
                       QWidget* parent = nullptr);

    QString targetName() const;
    void setTargetName(const QString& name);
    QComboBox* targetCombo() const noexcept { return targetCombo_; }
    QPushButton* mergeButton() const noexcept { return mergeBtn_; }
    QPushButton* cancelButton() const noexcept { return cancelBtn_; }

private:
    QComboBox* targetCombo_ = nullptr;
    QPushButton* mergeBtn_ = nullptr;
    QPushButton* cancelBtn_ = nullptr;
};

/// Dialog showing likely duplicate author pairs with checkboxes to merge selected pairs.
class DuplicateAuthorsDialog : public QDialog {
    Q_OBJECT

public:
    explicit DuplicateAuthorsDialog(const std::vector<core::DuplicateAuthorPair>& pairs,
                                    QWidget* parent = nullptr);

    std::vector<core::DuplicateAuthorPair> selectedPairs() const;
    QListWidget* listWidget() const noexcept { return list_; }
    QPushButton* applyButton() const noexcept { return applyBtn_; }

private:
    std::vector<core::DuplicateAuthorPair> pairs_;
    QListWidget* list_ = nullptr;
    QPushButton* applyBtn_ = nullptr;
};

/// Dialog listing merged aliases of an author so the user can unmerge/split selected ones cleanly.
class UnmergeAuthorDialog : public QDialog {
    Q_OBJECT

public:
    UnmergeAuthorDialog(const QString& authorDisplayName,
                        const std::vector<core::AuthorAliasEntry>& aliases,
                        QWidget* parent = nullptr);

    QStringList selectedSubjects() const;
    QListWidget* listWidget() const noexcept { return list_; }
    QPushButton* unmergeButton() const noexcept { return unmergeBtn_; }

private:
    std::vector<core::AuthorAliasEntry> aliases_;
    QListWidget* list_ = nullptr;
    QPushButton* unmergeBtn_ = nullptr;
};

/// Dialog presenting library-based author suggestions for unassigned works.
class LibraryAuthorSuggestionsDialog : public QDialog {
    Q_OBJECT

public:
    explicit LibraryAuthorSuggestionsDialog(const std::vector<core::TitleAuthorSuggestion>& suggestions,
                                            QWidget* parent = nullptr);

    std::vector<core::TitleAuthorSuggestion> selectedSuggestions() const;
    QListWidget* listWidget() const noexcept { return list_; }
    QPushButton* applyButton() const noexcept { return applyBtn_; }

private:
    std::vector<core::TitleAuthorSuggestion> suggestions_;
    QListWidget* list_ = nullptr;
    QPushButton* applyBtn_ = nullptr;
};

/// Dialog for reassigning one or more selected works to an existing or newly typed author.
class ReassignAuthorDialog : public QDialog {
    Q_OBJECT

public:
    ReassignAuthorDialog(int itemCount,
                         const QStringList& existingAuthors,
                         const QString& initialAuthor = {},
                         QWidget* parent = nullptr);

    QString chosenAuthor() const;
    void setChosenAuthor(const QString& author);
    QComboBox* authorCombo() const noexcept { return authorCombo_; }
    QPushButton* applyButton() const noexcept { return applyBtn_; }

private:
    QComboBox* authorCombo_ = nullptr;
    QPushButton* applyBtn_ = nullptr;
};

}  // namespace mma::ui
