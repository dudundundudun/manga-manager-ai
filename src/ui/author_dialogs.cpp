#include "ui/author_dialogs.hpp"

#include "ui/style.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QVBoxLayout>

namespace mma::ui {

MergeAuthorsDialog::MergeAuthorsDialog(const QStringList& sourceNames,
                                       const QString& suggestedTarget,
                                       const QStringList& existingTargets,
                                       QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("Объединить авторов"));
    setMinimumWidth(480);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(12);

    layout->addWidget(makeLabel(QStringLiteral("Объединить авторов"), QStringLiteral("headline"), false, this));
    layout->addWidget(makeLabel(
        QStringLiteral("Объединяемые записи: %1").arg(sourceNames.join(QStringLiteral(", "))),
        QStringLiteral("muted"), true, this));
    layout->addWidget(makeLabel(QStringLiteral("Итоговое имя автора:"), QStringLiteral("section"), false, this));

    targetCombo_ = new QComboBox(this);
    targetCombo_->setEditable(true);
    QStringList choices;
    auto pushUnique = [&](const QString& s) {
        if (!s.trimmed().isEmpty() && !choices.contains(s.trimmed())) {
            choices.append(s.trimmed());
        }
    };
    pushUnique(suggestedTarget);
    for (const QString& s : sourceNames) pushUnique(s);
    for (const QString& s : existingTargets) pushUnique(s);
    targetCombo_->addItems(choices);
    if (!suggestedTarget.isEmpty()) {
        targetCombo_->setCurrentText(suggestedTarget);
    }
    layout->addWidget(targetCombo_);

    auto* btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    cancelBtn_ = makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, {}, {}, this);
    mergeBtn_ = makeButton(
        QStringLiteral("Объединить"),
        [this]() {
            if (!targetName().isEmpty()) {
                accept();
            }
        },
        QStringLiteral("merge"),
        QStringLiteral("primary"),
        {},
        this);
    btnRow->addWidget(cancelBtn_);
    btnRow->addWidget(mergeBtn_);
    layout->addLayout(btnRow);
}

QString MergeAuthorsDialog::targetName() const {
    return targetCombo_ ? targetCombo_->currentText().trimmed() : QString();
}

void MergeAuthorsDialog::setTargetName(const QString& name) {
    if (targetCombo_) {
        targetCombo_->setCurrentText(name);
    }
}

DuplicateAuthorsDialog::DuplicateAuthorsDialog(const std::vector<core::DuplicateAuthorPair>& pairs,
                                               QWidget* parent)
    : QDialog(parent), pairs_(pairs) {
    setWindowTitle(QStringLiteral("Похожие авторы (дубли)"));
    resize(620, 440);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(12);

    layout->addWidget(makeLabel(QStringLiteral("Похожие авторы"), QStringLiteral("headline"), false, this));
    layout->addWidget(makeLabel(
        QStringLiteral("Отметьте пары, которые нужно объединить. Объединение можно отменить в любой момент."),
        QStringLiteral("muted"), true, this));

    list_ = new QListWidget(this);
    for (int i = 0; i < static_cast<int>(pairs_.size()); ++i) {
        const auto& p = pairs_[static_cast<std::size_t>(i)];
        const QString text = QStringLiteral("%1 (%2)  +  %3 (%4)  →  %5  [%6]")
                                 .arg(p.nameA)
                                 .arg(p.countA)
                                 .arg(p.nameB)
                                 .arg(p.countB)
                                 .arg(p.suggestedName, p.reason);
        auto* li = new QListWidgetItem(text, list_);
        li->setFlags(li->flags() | Qt::ItemIsUserCheckable);
        li->setCheckState(p.confidence == QLatin1String("high") ? Qt::Checked : Qt::Unchecked);
        li->setData(Qt::UserRole, i);
    }
    layout->addWidget(list_, 1);

    auto* btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    btnRow->addWidget(makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, {}, {}, this));
    applyBtn_ = makeButton(
        QStringLiteral("Объединить выбранные"),
        [this]() { accept(); },
        QStringLiteral("merge"),
        QStringLiteral("primary"),
        {},
        this);
    btnRow->addWidget(applyBtn_);
    layout->addLayout(btnRow);
}

std::vector<core::DuplicateAuthorPair> DuplicateAuthorsDialog::selectedPairs() const {
    std::vector<core::DuplicateAuthorPair> out;
    for (int i = 0; i < list_->count(); ++i) {
        QListWidgetItem* li = list_->item(i);
        if (li->checkState() == Qt::Checked) {
            const int idx = li->data(Qt::UserRole).toInt();
            if (idx >= 0 && static_cast<std::size_t>(idx) < pairs_.size()) {
                out.push_back(pairs_[static_cast<std::size_t>(idx)]);
            }
        }
    }
    return out;
}

UnmergeAuthorDialog::UnmergeAuthorDialog(const QString& authorDisplayName,
                                         const std::vector<core::AuthorAliasEntry>& aliases,
                                         QWidget* parent)
    : QDialog(parent), aliases_(aliases) {
    setWindowTitle(QStringLiteral("Разделить авторов"));
    resize(540, 380);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(12);

    layout->addWidget(makeLabel(
        QStringLiteral("Разделить объединённых авторов · %1").arg(authorDisplayName),
        QStringLiteral("headline"), true, this));
    layout->addWidget(makeLabel(
        QStringLiteral("Отметьте псевдонимы, которые нужно вернуть как отдельных авторов:"),
        QStringLiteral("muted"), true, this));

    list_ = new QListWidget(this);
    for (int i = 0; i < static_cast<int>(aliases_.size()); ++i) {
        const auto& a = aliases_[static_cast<std::size_t>(i)];
        const QString display = !a.label.isEmpty() ? a.label : a.subject;
        auto* li = new QListWidgetItem(
            QStringLiteral("%1  (→ %2)").arg(display, a.target), list_);
        li->setFlags(li->flags() | Qt::ItemIsUserCheckable);
        li->setCheckState(Qt::Checked);
        li->setData(Qt::UserRole, i);
    }
    layout->addWidget(list_, 1);

    auto* btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    btnRow->addWidget(makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, {}, {}, this));
    unmergeBtn_ = makeButton(
        QStringLiteral("Разделить"),
        [this]() { accept(); },
        QStringLiteral("unlink"),
        QStringLiteral("primary"),
        {},
        this);
    btnRow->addWidget(unmergeBtn_);
    layout->addLayout(btnRow);
}

QStringList UnmergeAuthorDialog::selectedSubjects() const {
    QStringList out;
    for (int i = 0; i < list_->count(); ++i) {
        QListWidgetItem* li = list_->item(i);
        if (li->checkState() == Qt::Checked) {
            const int idx = li->data(Qt::UserRole).toInt();
            if (idx >= 0 && static_cast<std::size_t>(idx) < aliases_.size()) {
                out.append(aliases_[static_cast<std::size_t>(idx)].subject);
            }
        }
    }
    return out;
}

LibraryAuthorSuggestionsDialog::LibraryAuthorSuggestionsDialog(
    const std::vector<core::TitleAuthorSuggestion>& suggestions,
    QWidget* parent)
    : QDialog(parent), suggestions_(suggestions) {
    setWindowTitle(QStringLiteral("Подсказки авторов из библиотеки"));
    resize(640, 440);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(12);

    layout->addWidget(makeLabel(QStringLiteral("Подсказки авторов по названиям"), QStringLiteral("headline"), false, this));
    layout->addWidget(makeLabel(
        QStringLiteral("Найдены работы без автора, совпадающие по серии с уже разобранными работами."),
        QStringLiteral("muted"), true, this));

    list_ = new QListWidget(this);
    for (int i = 0; i < static_cast<int>(suggestions_.size()); ++i) {
        const auto& s = suggestions_[static_cast<std::size_t>(i)];
        const QString badge = (s.confidence == QLatin1String("exact"))
                                  ? QStringLiteral("точное")
                                  : QStringLiteral("вероятное");
        auto* li = new QListWidgetItem(
            QStringLiteral("«%1»  →  %2  (%3 · %4)").arg(s.item.title, s.authorName, badge, s.reason),
            list_);
        li->setFlags(li->flags() | Qt::ItemIsUserCheckable);
        li->setCheckState(Qt::Checked);
        li->setData(Qt::UserRole, i);
    }
    layout->addWidget(list_, 1);

    auto* btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    btnRow->addWidget(makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, {}, {}, this));
    applyBtn_ = makeButton(
        QStringLiteral("Назначить выбранным"),
        [this]() { accept(); },
        QStringLiteral("check"),
        QStringLiteral("primary"),
        {},
        this);
    btnRow->addWidget(applyBtn_);
    layout->addLayout(btnRow);
}

std::vector<core::TitleAuthorSuggestion> LibraryAuthorSuggestionsDialog::selectedSuggestions() const {
    std::vector<core::TitleAuthorSuggestion> out;
    for (int i = 0; i < list_->count(); ++i) {
        QListWidgetItem* li = list_->item(i);
        if (li->checkState() == Qt::Checked) {
            const int idx = li->data(Qt::UserRole).toInt();
            if (idx >= 0 && static_cast<std::size_t>(idx) < suggestions_.size()) {
                out.push_back(suggestions_[static_cast<std::size_t>(idx)]);
            }
        }
    }
    return out;
}

ReassignAuthorDialog::ReassignAuthorDialog(int itemCount,
                                           const QStringList& existingAuthors,
                                           const QString& initialAuthor,
                                           QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("Назначить автора"));
    setMinimumWidth(440);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(12);

    layout->addWidget(makeLabel(
        QStringLiteral("Назначить автора (%1)").arg(itemCount), QStringLiteral("headline"), false, this));
    authorCombo_ = new QComboBox(this);
    authorCombo_->setEditable(true);
    authorCombo_->addItems(existingAuthors);
    if (!initialAuthor.isEmpty()) {
        authorCombo_->setCurrentText(initialAuthor);
    }
    layout->addWidget(authorCombo_);

    auto* btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    btnRow->addWidget(makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, {}, {}, this));
    applyBtn_ = makeButton(
        QStringLiteral("Назначить"),
        [this]() { accept(); },
        QStringLiteral("check"),
        QStringLiteral("primary"),
        {},
        this);
    btnRow->addWidget(applyBtn_);
    layout->addLayout(btnRow);
}

QString ReassignAuthorDialog::chosenAuthor() const {
    return authorCombo_ ? authorCombo_->currentText().trimmed() : QString();
}

void ReassignAuthorDialog::setChosenAuthor(const QString& author) {
    if (authorCombo_) {
        authorCombo_->setCurrentText(author);
    }
}

}  // namespace mma::ui
