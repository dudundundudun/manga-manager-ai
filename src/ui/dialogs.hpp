#pragma once

#include "core/models.hpp"
#include "core/storage.hpp"

#include <QCompleter>
#include <QDialog>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QString>
#include <QStringList>

#include <functional>

namespace mma::ui {

struct ItemEditOutcome {
    bool saved = false;
    QString title;
    QString author;
    QString titleJp;
    QString number;
    QString lang;
    QString tags;
    QString releaseDate;
    QString sourceUrl;
    QString note;
};

/// Plain-Russian metadata editor for a single folder or archive (matches Python `_simple_edit_dialog`).
class EditItemDialog : public QDialog {
    Q_OBJECT

public:
    EditItemDialog(const core::Item& item,
                   core::Store* store,
                   QWidget* parent = nullptr,
                   const QStringList& knownAuthors = {},
                   const QStringList& knownTags = {});

    QLineEdit* titleEdit() const noexcept { return titleEdit_; }
    QLineEdit* authorEdit() const noexcept { return authorEdit_; }
    QCompleter* authorCompleter() const noexcept { return authorCompleter_; }
    QCompleter* tagsCompleter() const noexcept { return tagsCompleter_; }
    /// Insert a tag completion into `tagsEdit_` replacing only the segment after the last comma.
    void applyTagCompletion(const QString& tag);
    QLineEdit* titleJpEdit() const noexcept { return titleJpEdit_; }
    QLineEdit* numberEdit() const noexcept { return numberEdit_; }
    QLineEdit* langEdit() const noexcept { return langEdit_; }
    QLineEdit* tagsEdit() const noexcept { return tagsEdit_; }
    QLineEdit* releaseDateEdit() const noexcept { return releaseDateEdit_; }
    QLineEdit* sourceUrlEdit() const noexcept { return sourceUrlEdit_; }
    QLineEdit* noteEdit() const noexcept { return noteEdit_; }
    QPushButton* saveButton() const noexcept { return saveBtn_; }
    QPushButton* cancelButton() const noexcept { return cancelBtn_; }
    QString validationError() const { return validationError_; }

    /// Validate and persist fields to Store (called by «Сохранить» button; returns true on success).
    bool saveToStore();
    const ItemEditOutcome& outcome() const noexcept { return outcome_; }

private:
    core::Item item_;
    core::Store* store_ = nullptr;
    ItemEditOutcome outcome_;
    QString validationError_;

    QLineEdit* titleEdit_ = nullptr;
    QLineEdit* authorEdit_ = nullptr;
    QCompleter* authorCompleter_ = nullptr;
    QCompleter* tagsCompleter_ = nullptr;
    QLineEdit* titleJpEdit_ = nullptr;
    QLineEdit* numberEdit_ = nullptr;
    QLineEdit* langEdit_ = nullptr;
    QLineEdit* tagsEdit_ = nullptr;
    QLineEdit* releaseDateEdit_ = nullptr;
    QLineEdit* sourceUrlEdit_ = nullptr;
    QLineEdit* noteEdit_ = nullptr;
    QPushButton* saveBtn_ = nullptr;
    QPushButton* cancelBtn_ = nullptr;
};

/// Read-only diagnostics log viewer («Журнал работы») allowing users to inspect & refresh `manager.log`.
class LogViewerDialog : public QDialog {
    Q_OBJECT

public:
    explicit LogViewerDialog(const QString& logFilePath,
                             std::function<void(const QString&)> openFolderHook = {},
                             QWidget* parent = nullptr);

    void reload();
    QString logFilePath() const { return logFilePath_; }
    QString logText() const;
    QPlainTextEdit* editor() const noexcept { return editor_; }
    QPushButton* refreshButton() const noexcept { return refreshBtn_; }
    QPushButton* openFolderButton() const noexcept { return openFolderBtn_; }
    QPushButton* closeButton() const noexcept { return closeBtn_; }

private:
    QString logFilePath_;
    std::function<void(const QString&)> openFolderHook_;
    QPlainTextEdit* editor_ = nullptr;
    QPushButton* refreshBtn_ = nullptr;
    QPushButton* openFolderBtn_ = nullptr;
    QPushButton* closeBtn_ = nullptr;
};

}  // namespace mma::ui
