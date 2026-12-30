#include "ui/dialogs.hpp"

#include "core/parser.hpp"
#include "core/search.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QSet>
#include <QStringListModel>
#include <QUrl>
#include <QVBoxLayout>

namespace mma::ui {

EditItemDialog::EditItemDialog(const core::Item& item,
                               core::Store* store,
                               QWidget* parent,
                               const QStringList& knownAuthors,
                               const QStringList& knownTags)
    : QDialog(parent), item_(item), store_(store) {
    setWindowTitle(QStringLiteral("Изменить данные"));
    setMinimumWidth(500);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(12);

    layout->addWidget(makeLabel(QStringLiteral("Изменить данные"), QStringLiteral("headline"), false, this));
    auto* pathLbl = makeLabel(core::winFileName(item_.path), QStringLiteral("muted"), true, this);
    pathLbl->setToolTip(item_.path);
    layout->addWidget(pathLbl);

    core::WorkMeta meta;
    if (store_ != nullptr && !store_->isClosed()) {
        if (const auto m = store_->getWorkMeta(item_.uid); m.has_value()) {
            meta = *m;
        }
    }

    auto* form = new QFormLayout();
    form->setSpacing(10);

    titleEdit_ = new QLineEdit(item_.title, this);
    authorEdit_ = new QLineEdit(item_.author, this);
    titleJpEdit_ = new QLineEdit(meta.titleJp, this);
    titleJpEdit_->setPlaceholderText(QStringLiteral("Оригинальное японское название (необязательно)"));
    numberEdit_ = new QLineEdit(item_.number, this);
    langEdit_ = new QLineEdit(item_.lang, this);
    tagsEdit_ = new QLineEdit(meta.tags, this);
    tagsEdit_->setPlaceholderText(QStringLiteral("Через запятую, например: full color, романтика, фэнтези"));

    // --- Author & comma-aware tag autocomplete (D11) ---
    QStringList authorSuggestions = knownAuthors;
    QStringList tagSuggestions = knownTags;
    if (store_ != nullptr && !store_->isClosed()) {
        if (authorSuggestions.isEmpty()) {
            QSet<QString> seen;
            for (const auto& it : store_->items()) {
                if (!it.author.isEmpty() && !seen.contains(it.author)) {
                    seen.insert(it.author);
                    authorSuggestions.append(it.author);
                }
            }
        }
        if (tagSuggestions.isEmpty()) {
            QSet<QString> seen;
            const auto allMeta = store_->allWorkMeta();
            for (auto it = allMeta.constBegin(); it != allMeta.constEnd(); ++it) {
                for (const QString& t : core::normalizeTags(it.value().tags)) {
                    if (!seen.contains(t)) {
                        seen.insert(t);
                        tagSuggestions.append(t);
                    }
                }
            }
        }
    }
    authorSuggestions.removeDuplicates();
    authorSuggestions.sort(Qt::CaseInsensitive);
    tagSuggestions.removeDuplicates();
    tagSuggestions.sort(Qt::CaseInsensitive);

    authorCompleter_ = new QCompleter(authorSuggestions, this);
    authorCompleter_->setCaseSensitivity(Qt::CaseInsensitive);
    authorCompleter_->setFilterMode(Qt::MatchContains);
    authorCompleter_->setCompletionMode(QCompleter::PopupCompletion);
    authorEdit_->setCompleter(authorCompleter_);

    tagsCompleter_ = new QCompleter(tagSuggestions, this);
    tagsCompleter_->setCaseSensitivity(Qt::CaseInsensitive);
    tagsCompleter_->setFilterMode(Qt::MatchContains);
    tagsCompleter_->setCompletionMode(QCompleter::PopupCompletion);
    tagsCompleter_->setWidget(tagsEdit_);
    connect(tagsEdit_, &QLineEdit::textEdited, this, [this](const QString& text) {
        if (tagsCompleter_ == nullptr) return;
        const qsizetype comma = text.lastIndexOf(QLatin1Char(','));
        const QString prefix = (comma >= 0 ? text.mid(comma + 1) : text).trimmed();
        tagsCompleter_->setCompletionPrefix(prefix);
        if (!prefix.isEmpty() && tagsCompleter_->completionCount() > 0) {
            tagsCompleter_->complete();
        }
    });
    connect(tagsCompleter_, QOverload<const QString&>::of(&QCompleter::activated), this,
            [this](const QString& chosen) { applyTagCompletion(chosen); });
    releaseDateEdit_ = new QLineEdit(meta.releaseDate, this);
    releaseDateEdit_->setPlaceholderText(QStringLiteral("Например: 2025-06-30"));
    sourceUrlEdit_ = new QLineEdit(meta.sourceUrl, this);
    sourceUrlEdit_->setPlaceholderText(QStringLiteral("Ссылка на DLsite / E-Hentai / Kobo"));
    noteEdit_ = new QLineEdit(meta.note, this);
    noteEdit_->setPlaceholderText(QStringLiteral("Ваша заметка по этой манге"));

    form->addRow(QStringLiteral("Название"), titleEdit_);
    form->addRow(QStringLiteral("Автор"), authorEdit_);
    form->addRow(QStringLiteral("Японское название"), titleJpEdit_);
    form->addRow(QStringLiteral("Номер главы"), numberEdit_);
    form->addRow(QStringLiteral("Язык (RU, EN, JA)"), langEdit_);
    form->addRow(QStringLiteral("Теги"), tagsEdit_);
    form->addRow(QStringLiteral("Дата выхода"), releaseDateEdit_);
    form->addRow(QStringLiteral("Источник (ссылка)"), sourceUrlEdit_);
    form->addRow(QStringLiteral("Заметка"), noteEdit_);
    layout->addLayout(form);

    auto* btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    cancelBtn_ = makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, {}, {}, this);
    saveBtn_ = makeButton(
        QStringLiteral("Сохранить"),
        [this]() {
            if (saveToStore()) {
                accept();
            }
        },
        QStringLiteral("check"),
        QStringLiteral("primary"),
        {},
        this);
    btnRow->addWidget(cancelBtn_);
    btnRow->addWidget(saveBtn_);
    layout->addLayout(btnRow);
}

void EditItemDialog::applyTagCompletion(const QString& tag) {
    if (tagsEdit_ == nullptr || tag.trimmed().isEmpty()) {
        return;
    }
    const QString text = tagsEdit_->text();
    const qsizetype comma = text.lastIndexOf(QLatin1Char(','));
    if (comma < 0) {
        tagsEdit_->setText(tag.trimmed());
    } else {
        const QString before = text.left(comma + 1);
        tagsEdit_->setText(before + QLatin1Char(' ') + tag.trimmed());
    }
    tagsEdit_->setCursorPosition(tagsEdit_->text().size());
}

bool EditItemDialog::saveToStore() {
    validationError_.clear();
    const QString title = titleEdit_->text().trimmed();
    const QString numRaw = numberEdit_->text().trimmed();
    const QString num = core::cleanNumber(numRaw);
    if (core::key(title).isEmpty() || (!numRaw.isEmpty() && num.isEmpty())) {
        validationError_ =
            QStringLiteral("Укажите название (и корректный номер, например 1 или 2.5).");
        return false;
    }

    const QString author = authorEdit_->text().trimmed();
    const QString lang = langEdit_->text().trimmed().toUpper();

    outcome_.saved = true;
    outcome_.title = title;
    outcome_.author = author;
    outcome_.titleJp = titleJpEdit_->text().trimmed();
    outcome_.number = num;
    outcome_.lang = lang;
    outcome_.tags = core::formatTags(tagsEdit_->text());
    outcome_.releaseDate = releaseDateEdit_->text().trimmed();
    outcome_.sourceUrl = sourceUrlEdit_->text().trimmed();
    outcome_.note = noteEdit_->text().trimmed();

    if (store_ != nullptr && !store_->isClosed()) {
        core::JsonObject fields;
        fields.insert(QStringLiteral("title"), core::JsonValue(title));
        fields.insert(QStringLiteral("author"), core::JsonValue(author));
        fields.insert(QStringLiteral("number"), core::JsonValue(num));
        fields.insert(QStringLiteral("volume"), core::JsonValue(item_.volume));
        fields.insert(QStringLiteral("lang"), core::JsonValue(lang));
        fields.insert(QStringLiteral("translator"), core::JsonValue(item_.translator));
        fields.insert(QStringLiteral("marker"), core::JsonValue(num.isEmpty() ? item_.marker : QString()));

        core::JsonObject editVal;
        editVal.insert(QStringLiteral("digest"), core::JsonValue(item_.digest));
        editVal.insert(QStringLiteral("fields"), core::JsonValue(std::move(fields)));

        store_->decide(QStringLiteral("edit"), item_.uid, core::JsonValue(std::move(editVal)), item_.path);

        core::WorkMetaPatch patch;
        patch.titleJp = outcome_.titleJp;
        patch.releaseDate = outcome_.releaseDate;
        patch.sourceUrl = outcome_.sourceUrl;
        patch.note = outcome_.note;
        patch.tags = outcome_.tags;
        store_->saveWorkMeta(item_.uid, patch);
    }
    return true;
}

LogViewerDialog::LogViewerDialog(const QString& logFilePath,
                                 std::function<void(const QString&)> openFolderHook,
                                 QWidget* parent)
    : QDialog(parent), logFilePath_(logFilePath), openFolderHook_(std::move(openFolderHook)) {
    setWindowTitle(QStringLiteral("Журнал работы — Manga Manager AI"));
    resize(760, 520);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(10);

    layout->addWidget(makeLabel(QStringLiteral("Журнал диагностики"), QStringLiteral("headline"), false, this));
    layout->addWidget(makeLabel(logFilePath_, QStringLiteral("tiny"), true, this));

    editor_ = new QPlainTextEdit(this);
    editor_->setReadOnly(true);
    layout->addWidget(editor_, 1);

    auto* btnRow = new QHBoxLayout();
    refreshBtn_ = makeButton(
        QStringLiteral("Обновить"), [this]() { reload(); }, QStringLiteral("scan"), QStringLiteral("flat"), {}, this);
    openFolderBtn_ = makeButton(
        QStringLiteral("Открыть папку логов"),
        [this]() {
            const QString folder = QFileInfo(logFilePath_).absolutePath();
            if (openFolderHook_) {
                openFolderHook_(folder);
            } else {
                QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
            }
        },
        QStringLiteral("folder"),
        QStringLiteral("flat"),
        {},
        this);
    closeBtn_ = makeButton(QStringLiteral("Закрыть"), [this]() { accept(); }, QStringLiteral("check"), QStringLiteral("primary"), {}, this);

    btnRow->addWidget(refreshBtn_);
    btnRow->addWidget(openFolderBtn_);
    btnRow->addStretch(1);
    btnRow->addWidget(closeBtn_);
    layout->addLayout(btnRow);

    reload();
}

void LogViewerDialog::reload() {
    QFile f(logFilePath_);
    if (!f.exists()) {
        editor_->setPlainText(QStringLiteral("Файл журнала ещё не создан."));
        return;
    }
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        editor_->setPlainText(QStringLiteral("Не удалось открыть журнал: %1").arg(f.errorString()));
        return;
    }
    editor_->setPlainText(QString::fromUtf8(f.readAll()));
}

QString LogViewerDialog::logText() const {
    return editor_ ? editor_->toPlainText() : QString();
}

}  // namespace mma::ui
