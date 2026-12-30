#include "ui/research_dialog.hpp"

#include "core/diagnostics.hpp"
#include "core/parser.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QRegularExpression>
#include <QSet>
#include <QVBoxLayout>

#include <algorithm>

namespace mma::ui {

namespace {

QString editionLabel(const core::ResearchCandidate& cand) {
    const QString lang = cand.item.lang.isEmpty() ? QStringLiteral("—") : cand.item.lang;
    return QStringLiteral("%1  ·  %2 стр.  ·  %3")
        .arg(lang)
        .arg(cand.item.pages.size())
        .arg(core::winFileName(cand.item.path));
}

}  // namespace

ManualTocDialog::ManualTocDialog(const std::vector<core::Item>& allItems,
                                 core::Store* store,
                                 const QString& initialTitle,
                                 const QString& initialAuthor,
                                 QWidget* parent)
    : QDialog(parent), allItems_(allItems), store_(store) {
    setWindowTitle(QStringLiteral("Ручное оглавление и порядок глав"));
    setMinimumSize(780, 620);
    resize(920, 680);

    catalogs_ = core::builtinCatalogs();

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(10);

    layout->addWidget(makeLabel(QStringLiteral("Оглавление и сверка с библиотекой"), QStringLiteral("headline"), false, this));
    layout->addWidget(makeLabel(
        QStringLiteral("Вставьте список глав или выберите готовый каталог. Программа локально сопоставит "
                       "позиции с папками и архивами без выхода в сеть и без изменения файлов."),
        QStringLiteral("muted"), true, this));

    // --- Catalog preset selector ---
    auto* topRow = new QHBoxLayout();
    topRow->setSpacing(8);
    catalogCombo_ = new QComboBox(this);
    catalogCombo_->addItem(QStringLiteral("Своё оглавление (ввести вручную)…"), -1);
    for (std::size_t i = 0; i < catalogs_.size(); ++i) {
        const auto& c = catalogs_[i];
        catalogCombo_->addItem(
            QStringLiteral("%1  ·  %2 поз.  ·  %3").arg(c.title).arg(c.titles.size()).arg(c.checked),
            static_cast<int>(i));
    }
    topRow->addWidget(catalogCombo_, 1);
    layout->addLayout(topRow);

    // --- Title, Unit, Author fields ---
    auto* metaRow = new QHBoxLayout();
    metaRow->setSpacing(8);
    titleEdit_ = new QLineEdit(initialTitle, this);
    titleEdit_->setPlaceholderText(QStringLiteral("Название серии (для итоговой сборки)"));
    unitCombo_ = new QComboBox(this);
    unitCombo_->addItems({QStringLiteral("Глава"), QStringLiteral("Том"), QStringLiteral("Выпуск")});
    authorEdit_ = new QLineEdit(initialAuthor, this);
    authorEdit_->setPlaceholderText(QStringLiteral("Автор или псевдонимы через | (пусто — все авторы)"));
    metaRow->addWidget(titleEdit_, 2);
    metaRow->addWidget(unitCombo_, 0);
    metaRow->addWidget(authorEdit_, 2);
    layout->addLayout(metaRow);

    // --- TOC text input ---
    tocEdit_ = new QPlainTextEdit(this);
    tocEdit_->setPlaceholderText(QStringLiteral(
        "Вставьте названия глав по одному на строку, например:\n"
        "1. Первая встреча\n"
        "2. Поездка к морю\n"
        "3. Финал"));
    tocEdit_->setFixedHeight(110);
    layout->addWidget(tocEdit_);

    // --- Local GGUF model picker (G01/G07 parity with ui/research.py: default Qwen 27B + restart persistence) ---
    modelPaths_ = core::discoverModelPaths();
    QString savedSelected = QString::fromLatin1(core::kDefaultModelProfileKey);
    if (store_) {
        if (const auto legacy = store_->get(QStringLiteral("qwen_file"));
            legacy.has_value() && legacy->isString() && !legacy->toString().trimmed().isEmpty()) {
            modelPaths_.insert(QStringLiteral("ollama7"), legacy->toString().trimmed());
            if (!modelPaths_.contains(QStringLiteral("qwen7"))) {
                modelPaths_.insert(QStringLiteral("qwen7"), legacy->toString().trimmed());
            }
        }
        if (const auto lm = store_->get(QStringLiteral("local_models")); lm.has_value() && lm->isObject()) {
            const core::JsonObject& obj = lm->asObject();
            const QString sel = obj.value(QStringLiteral("selected")).toString().trimmed();
            if (core::findModelProfile(sel) != nullptr) {
                savedSelected = sel;
            }
            if (const auto* pv = obj.find(QStringLiteral("paths")); pv && pv->isObject()) {
                for (const auto& [k, v] : pv->asObject().entries()) {
                    if (v.isString()) {
                        modelPaths_.insert(k, v.toString());
                    }
                }
            }
        }
    }

    auto* modelRow = new QHBoxLayout();
    modelRow->setSpacing(8);
    modelPicker_ = new QComboBox(this);
    modelPicker_->setObjectName(QStringLiteral("modelPicker"));
    modelPicker_->setAccessibleName(QStringLiteral("Локальная модель"));
    for (const auto& prof : core::modelProfiles()) {
        modelPicker_->addItem(
            QStringLiteral("%1   ·   %2   ·   %3").arg(prof.name, prof.engine(), prof.purpose),
            prof.key);
    }
    const int selIdx = modelPicker_->findData(savedSelected);
    modelPicker_->setCurrentIndex(selIdx >= 0 ? selIdx : 0);

    modelPathEdit_ = new QLineEdit(this);
    modelPathEdit_->setPlaceholderText(QStringLiteral("Выберите файл локальной модели GGUF"));
    modelPathEdit_->setAccessibleName(QStringLiteral("Файл локальной модели"));
    auto* browseModelBtn = makeButton(
        QStringLiteral("Файл модели"),
        [this]() {
            const QString picked = QFileDialog::getOpenFileName(
                this, QStringLiteral("Локальная модель"), modelPathEdit_->text(),
                QStringLiteral("GGUF (*.gguf)"));
            if (picked.isEmpty()) return;
            try {
                const QStringList parts = core::weightFiles(picked);
                modelPathEdit_->setText(parts.front());
            } catch (const core::ModelError& exc) {
                lastError_ = QString::fromUtf8(exc.what());
                statusLabel_->setText(lastError_);
            }
        },
        QStringLiteral("folder"), QStringLiteral("flat"), {}, this);
    modelRow->addWidget(makeLabel(QStringLiteral("Локальная модель"), QStringLiteral("section"), false, this));
    modelRow->addWidget(modelPicker_, 1);
    modelRow->addWidget(modelPathEdit_, 1);
    modelRow->addWidget(browseModelBtn);
    layout->addLayout(modelRow);

    partInfoLabel_ = makeLabel({}, QStringLiteral("tiny"), true, this);
    partInfoLabel_->hide();
    layout->addWidget(partInfoLabel_);

    auto* matchRow = new QHBoxLayout();
    matchRow->setSpacing(8);
    matchBtn_ = makeButton(QStringLiteral("Сопоставить без ИИ"), [this]() { runMatch(); },
                           QStringLiteral("search"), {}, {}, this);
    matchAiBtn_ = makeButton(QStringLiteral("Начать с 27B"), [this]() { runMatchWithAi(); },
                             QStringLiteral("sparkle"), QStringLiteral("primary"), {}, this);
    statusLabel_ = makeLabel(QStringLiteral("Введите оглавление и нажмите «Сопоставить»."),
                             QStringLiteral("tiny"), true, this);
    matchRow->addWidget(matchBtn_);
    matchRow->addWidget(matchAiBtn_);
    matchRow->addWidget(statusLabel_, 1);
    layout->addLayout(matchRow);

    // --- Review table ---
    table_ = new QTableWidget(0, 4, this);
    table_->setHorizontalHeaderLabels({
        QStringLiteral("Поз."),
        QStringLiteral("По оглавлению"),
        QStringLiteral("Папка / издание"),
        QStringLiteral("Основание"),
    });
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setDefaultSectionSize(38);
    table_->setColumnWidth(0, 56);
    table_->setColumnWidth(1, 220);
    table_->setColumnWidth(3, 170);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    layout->addWidget(table_, 1);

    // --- Bottom summary & buttons ---
    auto* bottomRow = new QHBoxLayout();
    bottomRow->setSpacing(10);
    summaryLabel_ = makeLabel(QStringLiteral("Совпадений пока нет"), QStringLiteral("section"), false, this);
    cancelBtn_ = makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, QStringLiteral("flat"), {}, this);
    applyBtn_ = makeButton(QStringLiteral("Применить порядок"), [this]() { applySelectedOrder(); },
                           QStringLiteral("check"), QStringLiteral("primary"), {}, this);
    applyBtn_->setEnabled(false);
    bottomRow->addWidget(summaryLabel_, 1);
    bottomRow->addWidget(cancelBtn_);
    bottomRow->addWidget(applyBtn_);
    layout->addLayout(bottomRow);

    connect(catalogCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int idx) { loadCatalogPreset(idx); });
    connect(modelPicker_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { switchModelProfile(); });
    connect(modelPathEdit_, &QLineEdit::textChanged, this,
            [this](const QString&) { rememberModelPath(); });
    switchModelProfile();
}

void ManualTocDialog::loadCatalogPreset(int index) {
    const int catIdx = catalogCombo_->itemData(index).toInt();
    if (catIdx < 0 || static_cast<std::size_t>(catIdx) >= catalogs_.size()) {
        return;
    }
    const core::Catalog& cat = catalogs_[static_cast<std::size_t>(catIdx)];
    titleEdit_->setText(cat.title);
    authorEdit_->setText(cat.authors.join(QStringLiteral(" | ")));
    const int uIdx = unitCombo_->findText(cat.unit);
    if (uIdx >= 0) {
        unitCombo_->setCurrentIndex(uIdx);
    }
    tocEdit_->setPlainText(cat.numbered());
}

void ManualTocDialog::switchModelProfile() {
    if (!modelPicker_ || !modelPathEdit_) return;
    const QString key = modelPicker_->currentData().toString();
    modelPathEdit_->setText(modelPaths_.value(key));
    modelPathEdit_->setCursorPosition(0);
    rememberModelPath();
    if (const auto* prof = core::findModelProfile(key); prof && matchAiBtn_) {
        matchAiBtn_->setText(QStringLiteral("Начать с ") + prof->size.toUpper());
    }
}

void ManualTocDialog::rememberModelPath() {
    if (!modelPicker_ || !modelPathEdit_) return;
    const QString key = modelPicker_->currentData().toString();
    const QString val = modelPathEdit_->text().trimmed();
    modelPaths_.insert(key, val);
    modelPathEdit_->setToolTip(val);
    int count = 0;
    if (!val.isEmpty()) {
        try {
            count = static_cast<int>(core::weightFiles(val).size());
        } catch (const core::ModelError&) {
            count = 0;
        }
    }
    if (partInfoLabel_) {
        partInfoLabel_->setText(
            count > 1
                ? QStringLiteral("Частей GGUF • %1. Сервер откроет их вместе из одной папки.").arg(count)
                : QStringLiteral("Выберите первую часть GGUF. Остальные должны лежать рядом."));
        partInfoLabel_->setVisible(count > 1 || (val.isEmpty() && key == QStringLiteral("qwen35")));
    }
}

void ManualTocDialog::persistLocalModelPrefs() {
    if (!store_ || !modelPicker_) return;
    core::JsonObject pathsObj;
    for (auto it = modelPaths_.constBegin(); it != modelPaths_.constEnd(); ++it) {
        pathsObj.insert(it.key(), it.value());
    }
    core::JsonObject lm;
    lm.insert(QStringLiteral("selected"), modelPicker_->currentData().toString());
    lm.insert(QStringLiteral("paths"), core::JsonValue(std::move(pathsObj)));
    store_->set(QStringLiteral("local_models"), core::JsonValue(std::move(lm)));
}

core::LocalModel ManualTocDialog::selectedLocalModel() const {
    const QString key = modelPicker_ ? modelPicker_->currentData().toString()
                                     : QString::fromLatin1(core::kDefaultModelProfileKey);
    const QString path = modelPathEdit_ ? modelPathEdit_->text().trimmed() : QString{};
    return core::LocalModel{key, path};
}

bool ManualTocDialog::runMatch() {
    return executeMatchInternal(std::nullopt);
}

bool ManualTocDialog::runMatchWithAi() {
    const core::LocalModel model = selectedLocalModel();
    if (model.path.isEmpty()) {
        lastError_ = QStringLiteral("Выберите GGUF или запустите поиск без ИИ.");
        statusLabel_->setText(lastError_);
        return false;
    }
    persistLocalModelPrefs();
    return executeMatchInternal(model);
}

bool ManualTocDialog::executeMatchInternal(const std::optional<core::LocalModel>& model) {
    lastError_.clear();
    const QString rawText = tocEdit_->toPlainText().trimmed();
    if (rawText.isEmpty()) {
        lastError_ = QStringLiteral("Вставьте хотя бы одну строку оглавления.");
        statusLabel_->setText(lastError_);
        populateTable({}, {}, unitCombo_->currentText());
        return false;
    }

    const QString titleText = titleEdit_->text().trimmed().isEmpty()
                                  ? QStringLiteral("Серия")
                                  : titleEdit_->text().trimmed();
    const QString authorText = authorEdit_->text().trimmed();
    const QString unitText = unitCombo_->currentText();

    // Try strict numbered catalog first (core::Catalog::read + core::investigateWithModel).
    bool usedStrict = false;
    QStringList tocTitles;
    std::vector<std::vector<core::ResearchCandidate>> rows;
    int considered = 0;
    QString failureNote;

    try {
        const core::Catalog cat = core::Catalog::read(
            titleText, authorText, QStringLiteral("Ручное оглавление"), rawText, unitText);
        const core::ResearchResult res = core::investigateWithModel(allItems_, cat, model, store_);
        tocTitles = cat.titles;
        rows = res.rows;
        considered = res.considered;
        failureNote = res.failure;
        usedStrict = true;
    } catch (const mma::diag::AppError&) {
        usedStrict = false;
    }

    // Fallback or augment with flexible TOC parser & matcher (handles arbitrary/unnumbered chapter lists).
    if (!usedStrict) {
        tocTitles = core::parseFlexibleToc(rawText);
        if (tocTitles.isEmpty()) {
            lastError_ = QStringLiteral("Не удалось распознать строки оглавления.");
            statusLabel_->setText(lastError_);
            populateTable({}, {}, unitText);
            return false;
        }
    }

    // Also run flexible matching for any empty strict rows AND check explicit "Title Number" / folder matches.
    const std::vector<std::vector<core::Item>> flexRows =
        core::matchTocToItems(tocTitles, allItems_, authorText);
    const QString authorKey = authorText.isEmpty() ? QString() : core::canonicalAuthorKey(authorText);
    if (!usedStrict) {
        rows.resize(static_cast<std::size_t>(tocTitles.size()));
        considered = static_cast<int>(allItems_.size());
    }
    for (std::size_t i = 0; i < static_cast<std::size_t>(tocTitles.size()); ++i) {
        if (i >= rows.size()) {
            rows.emplace_back();
        }
        const QString lineTitle = tocTitles[static_cast<qsizetype>(i)];
        const core::Parsed parsedLine = core::parse(lineTitle);
        QString directTitle = parsedLine.title;
        QString directNumber = parsedLine.number;
        if (directNumber.isEmpty()) {
            static const QRegularExpression reTrailingChapter(
                QStringLiteral(R"(\A(.+?)\s+(?:гл\.?|глава|ch\.?|chapter|vol\.?|том|#|[-–—])?\s*(\d+(?:\.\d+)?)\z)"),
                QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
            const auto m = reTrailingChapter.match(lineTitle.trimmed());
            if (m.hasMatch()) {
                directTitle = m.captured(1).trimmed();
                directNumber = core::cleanNumber(m.captured(2).trimmed());
            }
        }

        // If the TOC line itself carries a specific title + chapter number (e.g. "После дождя 3"),
        // prioritize items matching that exact title + number over positional numbering.
        if (!directTitle.isEmpty() && !directNumber.isEmpty()) {
            std::vector<core::ResearchCandidate> direct;
            const QString targetCt = core::canonicalTitle(directTitle);
            for (const core::Item& it : allItems_) {
                if (it.offline) continue;
                if (!authorKey.isEmpty() && !it.author.isEmpty() &&
                    core::canonicalAuthorKey(it.author) != authorKey) {
                    continue;
                }
                if (core::canonicalTitle(it.title) == targetCt && it.number == directNumber) {
                    core::ResearchCandidate cand = core::describeCandidate(it);
                    cand.reason = QStringLiteral("Точное совпадение главы");
                    direct.push_back(std::move(cand));
                }
            }
            if (!direct.empty()) {
                rows[i] = std::move(direct);
                continue;
            }
        }

        if (!rows[i].empty()) {
            continue;
        }
        if (i < flexRows.size()) {
            for (const core::Item& it : flexRows[i]) {
                core::ResearchCandidate cand = core::describeCandidate(it);
                cand.reason = QStringLiteral("Совпадение по списку");
                rows[i].push_back(std::move(cand));
            }
        }
    }

    populateTable(tocTitles, rows, unitText);

    int matched = 0;
    for (const auto& r : rows) {
        if (!r.empty()) ++matched;
    }
    statusLabel_->setText(
        QStringLiteral("Найдено %1 из %2 позиций (проверено папок: %3).%4")
            .arg(matched)
            .arg(tocTitles.size())
            .arg(considered)
            .arg(failureNote.isEmpty() ? QString{} : (QStringLiteral(" ") + failureNote)));
    return matched > 0;
}

void ManualTocDialog::populateTable(const QStringList& tocTitles,
                                    const std::vector<std::vector<core::ResearchCandidate>>& rows,
                                    const QString& unit) {
    currentTitles_ = tocTitles;
    currentRows_ = rows;
    rowCombos_.clear();

    table_->setRowCount(static_cast<int>(tocTitles.size()));
    table_->setHorizontalHeaderItem(0, new QTableWidgetItem(unit));

    QSet<QString> usedUids;
    for (int i = 0; i < tocTitles.size(); ++i) {
        const auto idx = static_cast<std::size_t>(i);
        auto* posItem = new QTableWidgetItem(QString::number(i + 1));
        posItem->setTextAlignment(Qt::AlignCenter);
        table_->setItem(i, 0, posItem);

        auto* titleItem = new QTableWidgetItem(tocTitles[i]);
        titleItem->setToolTip(tocTitles[i]);
        table_->setItem(i, 1, titleItem);

        auto* combo = new QComboBox(table_);
        combo->addItem(QStringLiteral("— Пропустить —"), -1);
        int preferredIndex = 0;
        if (idx < currentRows_.size()) {
            for (int optIdx = 0; optIdx < static_cast<int>(currentRows_[idx].size()); ++optIdx) {
                const auto& cand = currentRows_[idx][static_cast<std::size_t>(optIdx)];
                combo->addItem(editionLabel(cand), optIdx);
                if (preferredIndex == 0 && !usedUids.contains(cand.item.uid)) {
                    preferredIndex = optIdx + 1;
                    usedUids.insert(cand.item.uid);
                }
            }
        }
        combo->setCurrentIndex(preferredIndex);
        table_->setCellWidget(i, 2, combo);
        rowCombos_.push_back(combo);

        auto* reasonItem = new QTableWidgetItem();
        table_->setItem(i, 3, reasonItem);

        connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this](int) { refreshSelectionSummary(); });
    }

    refreshSelectionSummary();
}

std::vector<core::Item> ManualTocDialog::collectSelectedItems(bool* hasDuplicateOut) const {
    std::vector<core::Item> picked;
    QSet<QString> seenUids;
    QSet<QString> seenDigests;
    bool dup = false;

    for (std::size_t i = 0; i < rowCombos_.size() && i < currentRows_.size(); ++i) {
        const int cIdx = rowCombos_[i]->currentIndex();
        if (cIdx <= 0) {
            continue;
        }
        const int optIdx = rowCombos_[i]->itemData(cIdx).toInt();
        if (optIdx < 0 || static_cast<std::size_t>(optIdx) >= currentRows_[i].size()) {
            continue;
        }
        const core::Item& it = currentRows_[i][static_cast<std::size_t>(optIdx)].item;
        if (seenUids.contains(it.uid) || (!it.digest.isEmpty() && seenDigests.contains(it.digest))) {
            dup = true;
        }
        seenUids.insert(it.uid);
        if (!it.digest.isEmpty()) {
            seenDigests.insert(it.digest);
        }
        picked.push_back(it);
    }

    if (hasDuplicateOut != nullptr) {
        *hasDuplicateOut = dup;
    }
    return picked;
}

void ManualTocDialog::refreshSelectionSummary() {
    for (int i = 0; i < static_cast<int>(rowCombos_.size()); ++i) {
        const auto idx = static_cast<std::size_t>(i);
        const int cIdx = rowCombos_[idx]->currentIndex();
        QTableWidgetItem* info = table_->item(i, 3);
        if (info == nullptr) continue;

        if (cIdx <= 0) {
            info->setText(QStringLiteral("Вне плана"));
            info->setForeground(QColor(QString::fromUtf8(kColorGold)));
        } else {
            const int optIdx = rowCombos_[idx]->itemData(cIdx).toInt();
            if (idx < currentRows_.size() && optIdx >= 0 &&
                static_cast<std::size_t>(optIdx) < currentRows_[idx].size()) {
                const auto& cand = currentRows_[idx][static_cast<std::size_t>(optIdx)];
                info->setText(cand.reason.isEmpty() ? QStringLiteral("Найдено") : cand.reason);
                const bool warn = cand.author.isEmpty() || currentRows_[idx].size() > 1;
                info->setForeground(QColor(QString::fromUtf8(warn ? kColorGold : kColorMint)));
            }
        }
    }

    bool hasDup = false;
    const auto picked = collectSelectedItems(&hasDup);
    int totalPages = 0;
    for (const auto& it : picked) {
        totalPages += static_cast<int>(it.pages.size());
    }

    if (hasDup) {
        summaryLabel_->setText(QStringLiteral("Одни и те же страницы выбраны дважды"));
        applyBtn_->setEnabled(false);
    } else if (picked.empty()) {
        summaryLabel_->setText(QStringLiteral("Выберите хотя бы одну главу"));
        applyBtn_->setEnabled(false);
    } else {
        summaryLabel_->setText(QStringLiteral("В очереди · %1 из %2   /   %3 стр.")
                                   .arg(picked.size())
                                   .arg(currentTitles_.size())
                                   .arg(totalPages));
        applyBtn_->setEnabled(true);
    }
}

void ManualTocDialog::setRowChoice(int row, int comboIndex) {
    if (row < 0 || static_cast<std::size_t>(row) >= rowCombos_.size()) {
        return;
    }
    QComboBox* combo = rowCombos_[static_cast<std::size_t>(row)];
    if (comboIndex >= 0 && comboIndex < combo->count()) {
        combo->setCurrentIndex(comboIndex);
    }
}

int ManualTocDialog::rowCount() const {
    return static_cast<int>(rowCombos_.size());
}

int ManualTocDialog::matchedRowCount() const {
    int n = 0;
    for (const QComboBox* combo : rowCombos_) {
        if (combo != nullptr && combo->currentIndex() > 0) {
            ++n;
        }
    }
    return n;
}

bool ManualTocDialog::applySelectedOrder() {
    bool hasDup = false;
    const auto picked = collectSelectedItems(&hasDup);
    if (hasDup || picked.empty()) {
        lastError_ = hasDup ? QStringLiteral("Одни и те же страницы выбраны дважды.")
                            : QStringLiteral("Выберите хотя бы одну главу.");
        return false;
    }

    outcome_.applied = true;
    outcome_.title = titleEdit_->text().trimmed();
    outcome_.author = authorEdit_->text().trimmed();
    if (outcome_.title.isEmpty() && !picked.empty()) {
        outcome_.title = picked.front().title;
    }
    if (outcome_.author.isEmpty()) {
        for (const auto& it : picked) {
            if (!it.author.isEmpty()) {
                outcome_.author = it.author;
                break;
            }
        }
    }
    outcome_.orderedItems = picked;
    accept();
    return true;
}

}  // namespace mma::ui
