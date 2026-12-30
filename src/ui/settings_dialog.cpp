#include "ui/settings_dialog.hpp"

#include "core/builder.hpp"

#include "core/agent_cli.hpp"
#include "core/ai_models.hpp"
#include "core/diagnostics.hpp"
#include "core/planner.hpp"
#include "core/scanner.hpp"
#include "core/version.hpp"
#include "core/win_paths.hpp"
#include "ui/dialogs.hpp"
#include "ui/style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTableWidgetItem>
#include <QVBoxLayout>

namespace mma::ui {

core::JsonObject AppConfig::toJson() const {
    core::JsonObject obj;
    core::JsonArray srcArr;
    for (const QString& s : sources) {
        srcArr.emplace_back(s);
    }
    obj.insert(QStringLiteral("sources"), core::JsonValue(std::move(srcArr)));
    if (!harvesterRoots.isEmpty()) {
        core::JsonArray roots;
        for (const QString& path : harvesterRoots) roots.emplace_back(path);
        obj.insert(QStringLiteral("harvester_roots"), std::move(roots));
    }
    obj.insert(QStringLiteral("target"), core::JsonValue(target));
    obj.insert(QStringLiteral("archive"), core::JsonValue(archive));
    obj.insert(QStringLiteral("catalog_layout"), core::JsonValue(catalogLayout));
    obj.insert(QStringLiteral("page_digits"), core::JsonValue(static_cast<qint64>(pageDigits)));
    obj.insert(QStringLiteral("export_comic_info"), core::JsonValue(exportComicInfo));
    if (offlineOnly) {
        obj.insert(QStringLiteral("offline_only"), core::JsonValue(true));
    }
    if (!allowCoverSha1) {
        obj.insert(QStringLiteral("allow_cover_sha1"), core::JsonValue(false));
    }
    if (!autoCheckChronology) {
        obj.insert(QStringLiteral("auto_check_chronology"), core::JsonValue(false));
    }
    if (!sites.empty()) {
        core::JsonArray sArr;
        sArr.reserve(sites.size());
        for (const core::SiteEntry& s : sites) {
            sArr.emplace_back(s.toJson());
        }
        obj.insert(QStringLiteral("sites"), core::JsonValue(std::move(sArr)));
    }
    if (!exhentaiCookies.isEmpty()) {
        core::JsonObject cObj;
        for (auto it = exhentaiCookies.constBegin(); it != exhentaiCookies.constEnd(); ++it) {
            if (!it.value().trimmed().isEmpty()) {
                cObj.insert(it.key(), core::JsonValue(it.value().trimmed()));
            }
        }
        if (!cObj.empty()) {
            obj.insert(QStringLiteral("exhentai_cookies"), core::JsonValue(std::move(cObj)));
        }
    }
    return obj;
}

AppConfig AppConfig::fromJson(const core::JsonValue& v) {
    AppConfig cfg;
    if (!v.isObject()) {
        return cfg;
    }
    const core::JsonObject& obj = v.asObject();
    if (const core::JsonValue* s = obj.find(QStringLiteral("sources")); s && s->isArray()) {
        for (const core::JsonValue& el : s->asArray()) {
            const QString str = el.toString().trimmed();
            if (!str.isEmpty()) {
                cfg.sources.append(str);
            }
        }
    }
    if (const auto* roots = obj.find(QStringLiteral("harvester_roots")); roots && roots->isArray()) {
        for (const auto& entry : roots->asArray()) {
            const QString path = entry.toString().trimmed();
            if (core::isAbsoluteWinPath(path)) cfg.harvesterRoots.append(path);
        }
    }
    if (const core::JsonValue* t = obj.find(QStringLiteral("target")); t && t->isString()) {
        cfg.target = t->toString();
    }
    if (const core::JsonValue* a = obj.find(QStringLiteral("archive")); a && a->isString()) {
        cfg.archive = a->toString();
    }
    if (const core::JsonValue* l = obj.find(QStringLiteral("catalog_layout")); l && l->isString()) {
        cfg.catalogLayout = l->toString();
    }
    if (const core::JsonValue* d = obj.find(QStringLiteral("page_digits")); d && d->isInteger()) {
        cfg.pageDigits = static_cast<int>(d->toInt64(3));
    }
    if (const core::JsonValue* eci = obj.find(QStringLiteral("export_comic_info")); eci && eci->isBool()) {
        cfg.exportComicInfo = eci->toBool(false);
    }
    if (const core::JsonValue* off = obj.find(QStringLiteral("offline_only")); off && off->isBool()) {
        cfg.offlineOnly = off->toBool(false);
    }
    if (const core::JsonValue* sha1 = obj.find(QStringLiteral("allow_cover_sha1")); sha1 && sha1->isBool()) {
        cfg.allowCoverSha1 = sha1->toBool(true);
    }
    if (const core::JsonValue* ac = obj.find(QStringLiteral("auto_check_chronology")); ac && ac->isBool()) {
        cfg.autoCheckChronology = ac->toBool(true);
    }
    if (const core::JsonValue* sv = obj.find(QStringLiteral("sites")); sv && sv->isArray()) {
        for (const core::JsonValue& row : sv->asArray()) {
            if (auto s = core::SiteEntry::fromJson(row); s.has_value()) {
                cfg.sites.push_back(std::move(*s));
            }
        }
    }
    if (const core::JsonValue* cv = obj.find(QStringLiteral("exhentai_cookies")); cv && cv->isObject()) {
        for (const auto& [k, val] : cv->asObject().entries()) {
            const QString vStr = val.toString().trimmed();
            if (!vStr.isEmpty()) {
                cfg.exhentaiCookies.insert(k, vStr);
            }
        }
    }
    return cfg;
}

SettingsDialog::SettingsDialog(const AppConfig& initialConfig,
                               const QString& profileDir,
                               const QString& logFilePath,
                               bool demo,
                               bool preview,
                               std::function<void()> openLogCallback,
                               QWidget* parent,
                               core::Store* store)
    : QDialog(parent),
      profileDir_(profileDir),
      logFilePath_(logFilePath),
      demo_(demo),
      preview_(preview),
      store_(store),
      openLogCallback_(std::move(openLogCallback)) {
    if (store_) {
        if (const auto sv = store_->get(QStringLiteral("ai_assistant")); sv.has_value() && sv->isObject()) {
            savedAi_ = sv->asObject();
        }
    }
    outcome_.config = initialConfig;
    outcome_.detailedLog = mma::diag::isDetailed();

    setWindowTitle(QStringLiteral("Настройки"));
    resize(720, 600);
    setMinimumWidth(620);

    auto* rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(20, 18, 20, 18);
    rootLayout->setSpacing(14);
    rootLayout->addWidget(makeLabel(QStringLiteral("Настройки"), QStringLiteral("headline"), false, this));

    tabs_ = new QTabWidget(this);
    rootLayout->addWidget(tabs_, 1);

    // --- Tab 1: Папки и каталог ---
    auto* mainTab = new QWidget(tabs_);
    auto* mainL = new QVBoxLayout(mainTab);
    mainL->setContentsMargins(12, 14, 12, 12);
    mainL->setSpacing(12);

    mainL->addWidget(makeLabel(
        QStringLiteral("Откуда брать мангу (исходники не изменяются)"), QStringLiteral("section"), false, mainTab));

    sourcesList_ = new QListWidget(mainTab);
    sourcesList_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    sourcesList_->setMaximumHeight(120);
    sourcesList_->addItems(initialConfig.sources);
    mainL->addWidget(sourcesList_);

    auto* srcBtns = new QHBoxLayout();
    srcBtns->addWidget(makeButton(
        QStringLiteral("Добавить папку"),
        [this]() {
            const QString path =
                QFileDialog::getExistingDirectory(this, QStringLiteral("Выберите папку с мангой"), startBrowseDir(false));
            if (!path.isEmpty()) {
                addSourcePath(path);
            }
        },
        QStringLiteral("add"),
        {},
        {},
        mainTab));
    srcBtns->addWidget(makeButton(
        QStringLiteral("Убрать"),
        [this]() {
            const auto selected = sourcesList_->selectedItems();
            for (QListWidgetItem* it : selected) {
                delete sourcesList_->takeItem(sourcesList_->row(it));
            }
        },
        {},
        {},
        {},
        mainTab));
    srcBtns->addStretch(1);
    mainL->addLayout(srcBtns);

    mainL->addWidget(makeLabel(QStringLiteral("Куда складывать готовый каталог"), QStringLiteral("section"), false, mainTab));
    auto* targetRow = new QHBoxLayout();
    targetEdit_ = new QLineEdit(initialConfig.target, mainTab);
    targetEdit_->setPlaceholderText(QStringLiteral("Выберите отдельную папку для вашего общего каталога"));
    targetRow->addWidget(targetEdit_, 1);
    targetRow->addWidget(makeButton(
        QStringLiteral("Выбрать…"),
        [this]() {
            const QString path =
                QFileDialog::getExistingDirectory(this, QStringLiteral("Папка общего каталога"), startBrowseDir(true));
            if (!path.isEmpty()) {
                setTargetPath(path);
            }
        },
        QStringLiteral("folder"),
        {},
        {},
        mainTab));
    mainL->addLayout(targetRow);

    auto* form = new QFormLayout();
    form->setSpacing(10);

    layoutCombo_ = new QComboBox(mainTab);
    layoutCombo_->addItem(QStringLiteral("Каталог \\ Автор \\ Название (по папкам авторов)"),
                          QString::fromUtf8(core::kCatalogAuthorFolder));
    layoutCombo_->addItem(QStringLiteral("Каталог \\ [Автор] Название (в одной папке)"),
                          QString::fromUtf8(core::kCatalogBracketFlat));
    layoutCombo_->addItem(QStringLiteral("Каталог \\ Название"),
                          QString::fromUtf8(core::kCatalogTitleFlat));
    setCatalogLayout(initialConfig.catalogLayout);
    form->addRow(QStringLiteral("Структура каталога"), layoutCombo_);

    digitsCombo_ = new QComboBox(mainTab);
    digitsCombo_->addItem(QStringLiteral("001, 002, … (авторасширение до 4 цифр с 1000 стр.)"), 3);
    digitsCombo_->addItem(QStringLiteral("0001, 0002, … (всегда 4 цифры)"), 4);
    setPageDigits(initialConfig.pageDigits);
    form->addRow(QStringLiteral("Нумерация картинок"), digitsCombo_);

    archiveCombo_ = new QComboBox(mainTab);
    archiveCombo_->addItem(QStringLiteral("Только папка с картинками"), QString());
    archiveCombo_->addItem(QStringLiteral("Только CBZ (без папки-дубликата)"),
                           QString::fromLatin1(core::kArchiveModeCbzOnly));
    archiveCombo_->addItem(QStringLiteral("Папка + архив CBZ"), QStringLiteral(".cbz"));
    archiveCombo_->addItem(QStringLiteral("Папка + архив ZIP"), QStringLiteral(".zip"));
    setArchiveFormat(initialConfig.archive);
    form->addRow(QStringLiteral("Формат сборки"), archiveCombo_);

    exportComicInfoCheck_ = new QCheckBox(
        QStringLiteral("Записывать ComicInfo.xml внутрь сборки и архива (серия, автор, язык, номера, PageCount)"),
        mainTab);
    exportComicInfoCheck_->setChecked(initialConfig.exportComicInfo);
    form->addRow(QStringLiteral("Метаданные"), exportComicInfoCheck_);

    mainL->addLayout(form);
    mainL->addStretch(1);
    tabs_->addTab(mainTab, QStringLiteral("Папки и каталог"));

    // --- Tab 2: Сайты (F03 + F04 + G12 collapsible «Для опытных») ---
    auto* sitesTab = new QWidget(tabs_);
    auto* sitesL = new QVBoxLayout(sitesTab);
    sitesL->setContentsMargins(12, 14, 12, 12);
    sitesL->setSpacing(10);

    sitesL->addWidget(makeLabel(
        QStringLiteral("Каталоги для поиска авторов, тегов и порядка глав работают автоматически в режиме «Авто» "
                       "и полностью отключаются в режиме «Только офлайн на этом ПК»."),
        QStringLiteral("muted"), true, sitesTab));

    autoChronologyCheck_ = new QCheckBox(
        QStringLiteral("Автоматически проверять хронологию и даты выхода в фоне (приоритет японских магазинов)"),
        sitesTab);
    autoChronologyCheck_->setChecked(initialConfig.autoCheckChronology);
    autoChronologyCheck_->setToolTip(QStringLiteral(
        "Программа спокойно и без нагрузки на интерфейс сверяет непроверенных авторов по DLsite, "
        "BookWalker JP, Rakuten Kobo JP, DoujinLabo/FANZA и Melonbooks. В режиме «Только офлайн» не запускается."));
    sitesL->addWidget(autoChronologyCheck_);

    sitesModeHintLabel_ = makeLabel(
        QStringLiteral("Тонкие параметры (cookies ExHentai, поиск по SHA-1 хешу обложки и шаблоны URL сайтов) "
                       "скрыты в разделе «Для опытных»."),
        QStringLiteral("tiny"), true, sitesTab);
    sitesL->addWidget(sitesModeHintLabel_);

    advancedSitesToggle_ = new QToolButton(sitesTab);
    advancedSitesToggle_->setText(QStringLiteral("Для опытных: cookies ExHentai, SHA-1 обложки и шаблоны сайтов"));
    advancedSitesToggle_->setCheckable(true);
    advancedSitesToggle_->setChecked(false);
    advancedSitesToggle_->setArrowType(Qt::RightArrow);
    advancedSitesToggle_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    sitesL->addWidget(advancedSitesToggle_);

    advancedSitesContainer_ = new QWidget(sitesTab);
    advancedSitesContainer_->setVisible(false);
    auto* advSitesL = new QVBoxLayout(advancedSitesContainer_);
    advSitesL->setContentsMargins(0, 4, 0, 0);
    advSitesL->setSpacing(8);

    const bool initialAllowSha1 = savedAi_.contains(QStringLiteral("allow_cover_sha1"))
                                      ? savedAi_.value(QStringLiteral("allow_cover_sha1")).toBool(true)
                                      : initialConfig.allowCoverSha1;
    coverSha1SitesCheck_ = new QCheckBox(
        QStringLiteral("Разрешить поиск по SHA-1 хешу обложки (отправляется только хеш, не сама картинка)"),
        advancedSitesContainer_);
    coverSha1SitesCheck_->setChecked(initialAllowSha1);
    advSitesL->addWidget(coverSha1SitesCheck_);

    sitesTable_ = new QTableWidget(0, 3, advancedSitesContainer_);
    sitesTable_->setHorizontalHeaderLabels({
        QStringLiteral("Название"),
        QStringLiteral("Назначение"),
        QStringLiteral("Адрес поиска"),
    });
    sitesTable_->verticalHeader()->hide();
    sitesTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    sitesTable_->setShowGrid(false);
    sitesTable_->setAlternatingRowColors(true);
    sitesTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    sitesTable_->setColumnWidth(0, 145);
    sitesTable_->setColumnWidth(1, 130);
    loadSitesTable(initialConfig.sites.empty() ? core::defaultSites() : initialConfig.sites);
    advSitesL->addWidget(sitesTable_, 1);

    auto* sitesBtns = new QHBoxLayout();
    addSiteBtn_ = makeButton(
        QStringLiteral("Добавить сайт"), [this]() { addSiteRow(); }, QStringLiteral("add"), {}, {}, advancedSitesContainer_);
    removeSiteBtn_ = makeButton(
        QStringLiteral("Удалить"), [this]() { removeSelectedSiteRow(); }, {}, {}, {}, advancedSitesContainer_);
    resetSitesBtn_ = makeButton(
        QStringLiteral("Сбросить по умолчанию"), [this]() { resetDefaultSites(); },
        QStringLiteral("reset"), QStringLiteral("flat"), {}, advancedSitesContainer_);
    sitesBtns->addWidget(addSiteBtn_);
    sitesBtns->addWidget(removeSiteBtn_);
    sitesBtns->addStretch(1);
    sitesBtns->addWidget(resetSitesBtn_);
    advSitesL->addLayout(sitesBtns);

    // ExHentai cookies card (F04: stored locally only, never sent to other hosts)
    auto* exCard = new QFrame(advancedSitesContainer_);
    exCard->setObjectName(QStringLiteral("card"));
    auto* exL = new QVBoxLayout(exCard);
    exL->setContentsMargins(12, 8, 12, 8);
    exL->setSpacing(6);

    auto* exTop = new QHBoxLayout();
    exTop->addWidget(makeLabel(QStringLiteral("ExHentai cookies (необязательно)"), QStringLiteral("section"), false, exCard));
    exTop->addStretch(1);
    exTop->addWidget(makeButton(
        QStringLiteral("Вставить из Cookie-Editor"),
        [this]() {
            const QString clip = QApplication::clipboard() ? QApplication::clipboard()->text() : QString();
            importExhentaiCookiesText(clip);
        },
        QStringLiteral("add"), {}, {}, exCard));
    exTop->addWidget(makeButton(
        QStringLiteral("Проверить"), [this]() { (void)probeExhentaiCookies(); },
        QStringLiteral("globe"), QStringLiteral("flat"), {}, exCard));
    exL->addLayout(exTop);
    exL->addWidget(makeLabel(
        QStringLiteral("В Cookie-Editor нажмите Export → JSON, Header String или Netscape, "
                       "затем «Вставить из Cookie-Editor» (хранятся только на вашем ПК)."),
        QStringLiteral("tiny"), true, exCard));

    exMemberEdit_ = new QLineEdit(initialConfig.exhentaiCookies.value(QStringLiteral("ipb_member_id")), exCard);
    exMemberEdit_->setPlaceholderText(QStringLiteral("ipb_member_id"));
    exPassEdit_ = new QLineEdit(initialConfig.exhentaiCookies.value(QStringLiteral("ipb_pass_hash")), exCard);
    exPassEdit_->setPlaceholderText(QStringLiteral("ipb_pass_hash"));
    exPassEdit_->setEchoMode(QLineEdit::Password);
    exIgneousEdit_ = new QLineEdit(initialConfig.exhentaiCookies.value(QStringLiteral("igneous")), exCard);
    exIgneousEdit_->setPlaceholderText(QStringLiteral("igneous"));

    auto* exFields = new QHBoxLayout();
    exFields->setSpacing(6);
    exFields->addWidget(exMemberEdit_);
    exFields->addWidget(exPassEdit_);
    exFields->addWidget(exIgneousEdit_);
    exL->addLayout(exFields);

    exStatusLabel_ = makeLabel({}, QStringLiteral("tiny"), true, exCard);
    exStatusLabel_->hide();
    exL->addWidget(exStatusLabel_);
    advSitesL->addWidget(exCard);

    connect(advancedSitesToggle_, &QToolButton::toggled, this, [this](bool on) {
        setAdvancedSitesExpanded(on);
    });
    sitesL->addWidget(advancedSitesContainer_, 1);
    sitesL->addStretch(0);
    tabs_->addTab(sitesTab, QStringLiteral("Сайты"));

    // --- Tab 3: ИИ и агенты ---
    buildAiTab();

    // --- Tab 4: Журнал и обслуживание ---
    auto* maintTab = new QWidget(tabs_);
    auto* maintL = new QVBoxLayout(maintTab);
    maintL->setContentsMargins(12, 14, 12, 12);
    maintL->setSpacing(12);

    maintL->addWidget(makeLabel(
        QStringLiteral("Версия %1 · %2%3")
            .arg(appDisplayVersion(preview_),
                 demo_ ? QStringLiteral("Демо-профиль (изолирован)") : QStringLiteral("Основной профиль"),
                 preview_ ? QStringLiteral(" · Предпросмотр") : QString()),
        QStringLiteral("muted"), true, maintTab));

    detailedLogCheck_ = new QCheckBox(QStringLiteral("Подробная запись в журнал диагностики"), maintTab);
    detailedLogCheck_->setChecked(mma::diag::isDetailed());
    maintL->addWidget(detailedLogCheck_);

    auto* logRow = new QHBoxLayout();
    openLogBtn_ = makeButton(
        QStringLiteral("Открыть журнал"),
        [this]() {
            if (openLogCallback_) {
                openLogCallback_();
            } else {
                LogViewerDialog viewer(logFilePath_, {}, this);
                viewer.exec();
            }
        },
        QStringLiteral("open"),
        {},
        {},
        maintTab);
    demoBtn_ = makeButton(
        demo_ ? QStringLiteral("Выйти из демо") : QStringLiteral("Попробовать демо"),
        [this]() {
            outcome_.toggleDemo = true;
            outcome_.accepted = true;
            accept();
        },
        QStringLiteral("book"),
        QStringLiteral("flat"),
        {},
        maintTab);
    logRow->addWidget(openLogBtn_);
    logRow->addWidget(demoBtn_);
    logRow->addStretch(1);
    maintL->addLayout(logRow);
    maintL->addStretch(1);
    tabs_->addTab(maintTab, QStringLiteral("Журнал и профиль"));

    auto* downloadsTab = new QWidget(tabs_);
    auto* downloadsLayout = new QVBoxLayout(downloadsTab);
    downloadsLayout->addWidget(makeLabel(QStringLiteral("Папки загрузок Harvester"),
                                         QStringLiteral("section"), false, downloadsTab));
    downloadsLayout->addWidget(makeLabel(
        QStringLiteral("Добавьте отдельные папки загрузок и сохраните настройки. "
                       "Программа проверит файлы при запуске и будет следить за изменениями. "
                       "Чтобы выключить наблюдение, уберите все папки из списка. Файлы останутся на месте."),
        QStringLiteral("muted"), true, downloadsTab));
    harvesterList_ = new QListWidget(downloadsTab);
    harvesterList_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    setHarvesterRoots(initialConfig.harvesterRoots);
    downloadsLayout->addWidget(harvesterList_);
    auto* downloadButtons = new QHBoxLayout();
    downloadButtons->addWidget(makeButton(QStringLiteral("Добавить папку загрузок"), [this]() {
        const QString path = QFileDialog::getExistingDirectory(
            this, QStringLiteral("Папка загрузок Harvester"), startBrowseDir(false));
        if (!path.isEmpty() && harvesterList_->findItems(path, Qt::MatchFixedString).isEmpty()) {
            harvesterList_->addItem(path);
        }
    }, QStringLiteral("add"), {}, {}, downloadsTab));
    downloadButtons->addWidget(makeButton(QStringLiteral("Убрать"), [this]() {
        const auto selected = harvesterList_->selectedItems();
        for (auto* item : selected) delete harvesterList_->takeItem(harvesterList_->row(item));
    }, {}, {}, {}, downloadsTab));
    downloadButtons->addStretch();
    downloadsLayout->addLayout(downloadButtons);
    tabs_->addTab(downloadsTab, QStringLiteral("Harvester"));

    // --- Footer buttons ---
    auto* footer = new QHBoxLayout();
    auto* validationLabel = makeLabel({}, QStringLiteral("warning"), true, this);
    validationLabel->setTextFormat(Qt::PlainText);
    validationLabel->hide();
    footer->addWidget(validationLabel, 1);
    footer->addStretch(1);
    cancelBtn_ = makeButton(QStringLiteral("Отмена"), [this]() { reject(); }, {}, {}, {}, this);
    saveBtn_ = makeButton(
        QStringLiteral("Сохранить"),
        [this, validationLabel]() {
            if (!applyAndAccept()) {
                validationLabel->setText(validationError_);
                validationLabel->show();
            }
        },
        QStringLiteral("check"),
        QStringLiteral("primary"),
        {},
        this);
    footer->addWidget(cancelBtn_);
    footer->addWidget(saveBtn_);
    rootLayout->addLayout(footer);
}

void SettingsDialog::setHarvesterRoots(const QStringList& paths) {
    harvesterList_->clear();
    harvesterList_->addItems(paths);
}

QString SettingsDialog::startBrowseDir(bool forTarget) const {
    if (forTarget) {
        const QString cur = targetEdit_->text().trimmed();
        if (!cur.isEmpty() && QDir(cur).exists()) {
            return cur;
        }
        if (sourcesList_->count() > 0) {
            const QString parent = core::winParentPath(sourcesList_->item(0)->text());
            if (!parent.isEmpty() && QDir(parent).exists()) {
                return parent;
            }
        }
    } else if (sourcesList_->count() > 0) {
        const QString parent = core::winParentPath(sourcesList_->item(sourcesList_->count() - 1)->text());
        if (!parent.isEmpty() && QDir(parent).exists()) {
            return parent;
        }
    }
    const QString docs = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    return (!docs.isEmpty() && QDir(docs).exists()) ? docs : QDir::homePath();
}

void SettingsDialog::addSourcePath(const QString& path) {
    const QString clean = core::normalizeWinPath(path);
    if (clean.isEmpty()) return;
    if (sourcesList_->findItems(clean, Qt::MatchExactly).isEmpty()) {
        sourcesList_->addItem(clean);
    }
}

void SettingsDialog::setSources(const QStringList& paths) {
    sourcesList_->clear();
    for (const QString& p : paths) {
        addSourcePath(p);
    }
}

void SettingsDialog::setTargetPath(const QString& path) {
    targetEdit_->setText(core::normalizeWinPath(path));
}

void SettingsDialog::setCatalogLayout(const QString& layoutCode) {
    const int idx = layoutCombo_->findData(layoutCode);
    layoutCombo_->setCurrentIndex(idx >= 0 ? idx : 0);
}

void SettingsDialog::setPageDigits(int digits) {
    const int idx = digitsCombo_->findData(digits);
    digitsCombo_->setCurrentIndex(idx >= 0 ? idx : 0);
}

void SettingsDialog::setArchiveFormat(const QString& ext) {
    const int idx = archiveCombo_->findData(ext);
    archiveCombo_->setCurrentIndex(idx >= 0 ? idx : 0);
}

void SettingsDialog::setExportComicInfo(bool enabled) {
    if (exportComicInfoCheck_ != nullptr) {
        exportComicInfoCheck_->setChecked(enabled);
    }
}

void SettingsDialog::setAutoCheckChronology(bool enabled) {
    if (autoChronologyCheck_ != nullptr) {
        autoChronologyCheck_->setChecked(enabled);
    }
}

void SettingsDialog::loadSitesTable(const std::vector<core::SiteEntry>& entries) {
    if (sitesTable_ == nullptr) return;
    sitesTable_->setRowCount(static_cast<int>(entries.size()));
    for (int r = 0; r < static_cast<int>(entries.size()); ++r) {
        const core::SiteEntry& s = entries[static_cast<std::size_t>(r)];
        auto* nameItem = new QTableWidgetItem(s.name);
        nameItem->setData(Qt::UserRole, s.id);
        sitesTable_->setItem(r, 0, nameItem);

        const QString catLabel = (s.category == QLatin1String("author"))
                                     ? QStringLiteral("Автор / перевод")
                                     : QStringLiteral("Порядок серии");
        auto* catItem = new QTableWidgetItem(catLabel);
        sitesTable_->setItem(r, 1, catItem);

        auto* urlItem = new QTableWidgetItem(s.url);
        urlItem->setToolTip(s.note);
        sitesTable_->setItem(r, 2, urlItem);
    }
}

void SettingsDialog::addSiteRow(const QString& name, const QString& category, const QString& url) {
    if (sitesTable_ == nullptr) return;
    const int r = sitesTable_->rowCount();
    sitesTable_->insertRow(r);
    sitesTable_->setItem(r, 0, new QTableWidgetItem(name));
    sitesTable_->setItem(r, 1, new QTableWidgetItem(
        category == QLatin1String("author") ? QStringLiteral("Автор / перевод")
                                            : QStringLiteral("Порядок серии")));
    sitesTable_->setItem(r, 2, new QTableWidgetItem(url));
    sitesTable_->setCurrentCell(r, 0);
}

void SettingsDialog::removeSelectedSiteRow() {
    if (sitesTable_ == nullptr) return;
    const int r = sitesTable_->currentRow();
    if (r >= 0) {
        sitesTable_->removeRow(r);
    }
}

void SettingsDialog::resetDefaultSites() {
    loadSitesTable(core::defaultSites());
}

bool SettingsDialog::importExhentaiCookiesText(const QString& rawText) {
    const auto parsed = core::parseExhentaiCookies(rawText);
    if (!core::hasExhentaiCookies(parsed)) {
        if (exStatusLabel_ != nullptr) {
            exStatusLabel_->setText(QStringLiteral(
                "В буфере не найдены cookie ExHentai. В Cookie-Editor нажмите Export → JSON "
                "(или Header String / Netscape), затем нажмите эту кнопку снова."));
            exStatusLabel_->show();
        }
        return false;
    }
    if (exMemberEdit_ && parsed.contains(QStringLiteral("ipb_member_id"))) {
        exMemberEdit_->setText(parsed.value(QStringLiteral("ipb_member_id")));
    }
    if (exPassEdit_ && parsed.contains(QStringLiteral("ipb_pass_hash"))) {
        exPassEdit_->setText(parsed.value(QStringLiteral("ipb_pass_hash")));
    }
    if (exIgneousEdit_ && parsed.contains(QStringLiteral("igneous"))) {
        exIgneousEdit_->setText(parsed.value(QStringLiteral("igneous")));
    }
    if (exStatusLabel_ != nullptr) {
        exStatusLabel_->setText(QStringLiteral("Cookie ExHentai импортированы (хранятся локально)."));
        exStatusLabel_->show();
    }
    return true;
}

QPair<bool, QString> SettingsDialog::probeExhentaiCookies() {
    if (aiAccessModeCombo_ &&
        aiAccessModeCombo_->currentData().toString() == QStringLiteral("offline_only")) {
        const QPair<bool, QString> blocked{
            false,
            QStringLiteral("Включён режим «Только офлайн на этом ПК» — внешние сетевые проверки отключены."),
        };
        if (exStatusLabel_ != nullptr) {
            exStatusLabel_->setText(blocked.second);
            exStatusLabel_->show();
        }
        return blocked;
    }
    QMap<QString, QString> cur;
    if (exMemberEdit_) cur.insert(QStringLiteral("ipb_member_id"), exMemberEdit_->text().trimmed());
    if (exPassEdit_) cur.insert(QStringLiteral("ipb_pass_hash"), exPassEdit_->text().trimmed());
    if (exIgneousEdit_) cur.insert(QStringLiteral("igneous"), exIgneousEdit_->text().trimmed());
    const auto res = core::testExhentaiCookies(cur);
    if (exStatusLabel_ != nullptr) {
        exStatusLabel_->setText(res.second);
        exStatusLabel_->show();
    }
    return res;
}

bool SettingsDialog::applyAndAccept() {
    validationError_.clear();
    QStringList rawSources;
    for (int i = 0; i < sourcesList_->count(); ++i) {
        rawSources.append(sourcesList_->item(i)->text().trimmed());
    }
    const QString rawTarget = targetEdit_->text().trimmed();

    try {
        if (!rawSources.isEmpty() || !rawTarget.isEmpty()) {
            const core::ValidatedDirs vd = core::validateDirs(rawSources, rawTarget, profileDir_);
            outcome_.config.sources = vd.roots;
            outcome_.config.target = vd.output;
        } else {
            outcome_.config.sources.clear();
            outcome_.config.target.clear();
        }
        QStringList downloads;
        for (int i = 0; i < harvesterList_->count(); ++i) {
            downloads.append(harvesterList_->item(i)->text().trimmed());
        }
        if (!downloads.isEmpty()) {
            downloads = core::validateDirs(downloads, rawTarget, profileDir_).roots;
            QStringList reserved = outcome_.config.sources;
            if (!rawTarget.isEmpty()) reserved.append(outcome_.config.target);
            for (const auto& root : downloads) {
                for (const auto& path : reserved) {
                    if (core::isRelativeTo(root, path) || core::isRelativeTo(path, root)) {
                        validationError_ = QStringLiteral("Для Harvester выберите отдельную папку вне источников и каталога.");
                        return false;
                    }
                }
            }
        }
        outcome_.config.harvesterRoots = downloads;
    } catch (const std::exception& ex) {
        validationError_ = QString::fromUtf8(ex.what());
        return false;
    }

    outcome_.config.catalogLayout = layoutCombo_->currentData().toString();
    outcome_.config.pageDigits = digitsCombo_->currentData().toInt();
    outcome_.config.archive = archiveCombo_->currentData().toString();
    outcome_.config.exportComicInfo = exportComicInfoCheck_ && exportComicInfoCheck_->isChecked();
    outcome_.config.sites.clear();
    if (sitesTable_ != nullptr) {
        for (int r = 0; r < sitesTable_->rowCount(); ++r) {
            const QTableWidgetItem* ni = sitesTable_->item(r, 0);
            const QTableWidgetItem* ci = sitesTable_->item(r, 1);
            const QTableWidgetItem* ui = sitesTable_->item(r, 2);
            const QString name = ni ? ni->text().trimmed() : QString();
            const QString url = ui ? ui->text().trimmed() : QString();
            if (name.isEmpty() || url.isEmpty()) continue;
            core::SiteEntry se;
            se.id = ni ? ni->data(Qt::UserRole).toString() : QString();
            if (se.id.isEmpty()) se.id = core::key(name);
            se.name = name;
            const QString catText = ci ? ci->text() : QString();
            se.category = catText.contains(QStringLiteral("Автор"), Qt::CaseInsensitive)
                              ? QStringLiteral("author")
                              : QStringLiteral("order");
            se.note = ui ? ui->toolTip() : QString();
            se.url = url;
            outcome_.config.sites.push_back(std::move(se));
        }
    }
    outcome_.config.exhentaiCookies.clear();
    if (exMemberEdit_ && !exMemberEdit_->text().trimmed().isEmpty()) {
        outcome_.config.exhentaiCookies.insert(QStringLiteral("ipb_member_id"), exMemberEdit_->text().trimmed());
    }
    if (exPassEdit_ && !exPassEdit_->text().trimmed().isEmpty()) {
        outcome_.config.exhentaiCookies.insert(QStringLiteral("ipb_pass_hash"), exPassEdit_->text().trimmed());
    }
    if (exIgneousEdit_ && !exIgneousEdit_->text().trimmed().isEmpty()) {
        outcome_.config.exhentaiCookies.insert(QStringLiteral("igneous"), exIgneousEdit_->text().trimmed());
    }

    // Collect AI & Agents settings (using unified cloud_url + explicit consent & offline guard!)
    core::JsonObject aiObj = savedAi_;
    const QString modeStr = aiAccessModeCombo_
                                ? aiAccessModeCombo_->currentData().toString()
                                : QStringLiteral("auto");
    const bool isOffline = (modeStr == QStringLiteral("offline_only"));
    const bool hasCloudConsent =
        (modeStr == QStringLiteral("cloud") && cloudConsentCheck_ != nullptr && cloudConsentCheck_->isChecked());
    const bool allowSha1 = !isOffline && (coverSha1Check_ == nullptr || coverSha1Check_->isChecked());

    aiObj.insert(QStringLiteral("access_mode"), modeStr);
    aiObj.insert(QStringLiteral("offline_only"), isOffline);
    aiObj.insert(QStringLiteral("cloud_consent"), hasCloudConsent);
    aiObj.insert(QStringLiteral("allow_cover_sha1"), allowSha1);

    outcome_.config.offlineOnly = isOffline;
    outcome_.config.allowCoverSha1 = allowSha1;
    outcome_.config.autoCheckChronology =
        (autoChronologyCheck_ == nullptr) || autoChronologyCheck_->isChecked();
    if (unslothUrlEdit_) aiObj.insert(QStringLiteral("unsloth_url"), unslothUrlEdit_->text().trimmed());
    if (unslothKeyEdit_) aiObj.insert(QStringLiteral("unsloth_api_key"), unslothKeyEdit_->text().trimmed());
    if (unslothModelCombo_) aiObj.insert(QStringLiteral("unsloth_model"), unslothModelCombo_->currentText().trimmed());
    if (ggufPathCombo_) aiObj.insert(QStringLiteral("gguf_path"), selectedGgufPath());
    if (localServerUrlCombo_) aiObj.insert(QStringLiteral("server_url"), localServerUrlCombo_->currentText().trimmed());
    if (cloudPresetCombo_) aiObj.insert(QStringLiteral("cloud_preset"), cloudPresetCombo_->currentData().toString());
    if (cloudModelEdit_) aiObj.insert(QStringLiteral("cloud_model"), cloudModelEdit_->text().trimmed());
    if (cloudKeyEdit_) aiObj.insert(QStringLiteral("cloud_api_key"), cloudKeyEdit_->text().trimmed());
    if (cloudUrlEdit_) {
        const QString cu = cloudUrlEdit_->text().trimmed();
        if (!cu.isEmpty()) {
            aiObj.insert(QStringLiteral("cloud_url"), cu);
            aiObj.remove(QStringLiteral("cloud_base_url"));
        }
    }
    outcome_.aiSettings = aiObj;
    outcome_.hasAiSettings = true;
    if (store_) {
        store_->set(QStringLiteral("ai_assistant"), core::JsonValue(aiObj));
        if (smartVisionEnabledCheck_) {
            core::SmartVisionConfig svCfg;
            svCfg.enabled = smartVisionEnabledCheck_->isChecked();
            svCfg.preferredProvider = smartVisionProviderCombo_
                                          ? smartVisionProviderCombo_->currentData().toString()
                                          : QStringLiteral("auto");
            core::saveSmartVisionConfig(*store_, svCfg);
        }
        if (semanticSearchEnabledCheck_) {
            core::SemanticSearchConfig semCfg = core::loadSemanticSearchConfig(*store_);
            semCfg.enabled = semanticSearchEnabledCheck_->isChecked();
            core::saveSemanticSearchConfig(*store_, semCfg);
        }
    }

    outcome_.detailedLog = detailedLogCheck_->isChecked();
    outcome_.accepted = true;
    accept();
    return true;
}

void SettingsDialog::buildAiTab() {
    auto* scroll = new QScrollArea(tabs_);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* aiTab = new QWidget(scroll);
    auto* aiL = new QVBoxLayout(aiTab);
    aiL->setContentsMargins(12, 12, 12, 12);
    aiL->setSpacing(10);
    scroll->setWidget(aiTab);

    // Access mode card — 3 plain-Russian options (G12)
    QFrame* modeCard = makeCard(aiTab);
    auto* ml = new QVBoxLayout(modeCard);
    ml->setContentsMargins(12, 10, 12, 10);
    ml->setSpacing(6);
    ml->addWidget(makeLabel(QStringLiteral("Режим работы помощника и доступа к сети"), QStringLiteral("section"), false, modeCard));

    modeAutoRadio_ = new QRadioButton(
        QStringLiteral("Авто — локальные модели и разрешённые каталоги (облачный ИИ выключен)"), modeCard);
    modeOfflineRadio_ = new QRadioButton(
        QStringLiteral("Только офлайн на этом ПК — без каталогов, облака и веб-поиска CLI"), modeCard);
    modeCloudRadio_ = new QRadioButton(
        QStringLiteral("Облачный ИИ по ключу — разрешить выбранный облачный API с явным согласием"), modeCard);
    ml->addWidget(modeAutoRadio_);
    ml->addWidget(modeOfflineRadio_);
    ml->addWidget(modeCloudRadio_);

    aiAccessModeCombo_ = new QComboBox(modeCard);
    aiAccessModeCombo_->addItem(QStringLiteral("Авто"), QStringLiteral("auto"));
    aiAccessModeCombo_->addItem(QStringLiteral("Только офлайн на этом ПК"), QStringLiteral("offline_only"));
    aiAccessModeCombo_->addItem(QStringLiteral("Облачный ИИ по ключу"), QStringLiteral("cloud"));
    aiAccessModeCombo_->hide();
    ml->addWidget(aiAccessModeCombo_);

    const bool initialConsent = savedAi_.contains(QStringLiteral("cloud_consent"))
                                    ? savedAi_.value(QStringLiteral("cloud_consent")).toBool(false)
                                    : (core::readAiAccessMode(savedAi_) == core::AiAccessMode::CloudByKey);
    cloudConsentCheck_ = new QCheckBox(
        QStringLiteral("Явно разрешаю отправлять названия папок и глав в выбранный облачный API по моему ключу"),
        modeCard);
    cloudConsentCheck_->setChecked(initialConsent);
    ml->addWidget(cloudConsentCheck_);

    accessModeHintLabel_ = makeLabel({}, QStringLiteral("tiny"), true, modeCard);
    ml->addWidget(accessModeHintLabel_);
    aiL->addWidget(modeCard);

    // Legacy cloud_base_url migration banner stays visible outside spoiler if action is required
    const core::CloudConfigResolution cloudCfg = core::resolveCloudApiSettings(savedAi_);
    cloudMigrationBanner_ = makeCard(aiTab);
    auto* migL = new QHBoxLayout(cloudMigrationBanner_);
    migL->setContentsMargins(8, 6, 8, 6);
    migL->addWidget(makeLabel(cloudCfg.migrationHint, QStringLiteral("warning"), true, cloudMigrationBanner_), 1);
    migL->addWidget(makeButton(QStringLiteral("Перенести в cloud_url"),
                               [this]() { migrateLegacyCloudConfig(true); },
                               QStringLiteral("check"), QStringLiteral("primary"), {}, cloudMigrationBanner_));
    migL->addWidget(makeButton(QStringLiteral("Очистить"),
                               [this]() { migrateLegacyCloudConfig(false); },
                               {}, QStringLiteral("flat"), {}, cloudMigrationBanner_));
    cloudMigrationBanner_->setVisible(cloudCfg.requiresMigrationPrompt);
    aiL->addWidget(cloudMigrationBanner_);

    // Collapsible «Для опытных» spoiler (G12 — collapsed by default!)
    advancedAiToggle_ = new QToolButton(aiTab);
    advancedAiToggle_->setText(
        QStringLiteral("Для опытных: MCP, TOML/JSON, GGUF, CLI, SHA-1, API, порты и cookies"));
    advancedAiToggle_->setCheckable(true);
    advancedAiToggle_->setChecked(false);
    advancedAiToggle_->setArrowType(Qt::RightArrow);
    advancedAiToggle_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    aiL->addWidget(advancedAiToggle_);

    advancedAiContainer_ = new QWidget(aiTab);
    advancedAiContainer_->setVisible(false);
    auto* advL = new QVBoxLayout(advancedAiContainer_);
    advL->setContentsMargins(0, 4, 0, 0);
    advL->setSpacing(10);

    // SHA-1 cover lookup toggle inside «Для опытных» (synced with Sites tab)
    QFrame* shaCard = makeCard(advancedAiContainer_);
    auto* shal = new QVBoxLayout(shaCard);
    shal->setContentsMargins(12, 8, 12, 8);
    coverSha1Check_ = new QCheckBox(
        QStringLiteral("Поиск по SHA-1 хешу обложки (отправляется только хеш, не сама картинка; cookies — во вкладке «Сайты»)"),
        shaCard);
    const bool initSha1 = coverSha1SitesCheck_ ? coverSha1SitesCheck_->isChecked() : true;
    coverSha1Check_->setChecked(initSha1);
    shal->addWidget(coverSha1Check_);
    advL->addWidget(shaCard);

    if (coverSha1SitesCheck_) {
        connect(coverSha1Check_, &QCheckBox::toggled, this, [this](bool on) {
            if (coverSha1SitesCheck_ && coverSha1SitesCheck_->isChecked() != on) {
                coverSha1SitesCheck_->setChecked(on);
            }
        });
        connect(coverSha1SitesCheck_, &QCheckBox::toggled, this, [this](bool on) {
            if (coverSha1Check_ && coverSha1Check_->isChecked() != on) {
                coverSha1Check_->setChecked(on);
            }
        });
    }

    // CLI Agents card (inside «Для опытных»)
    QFrame* cliCard = makeCard(advancedAiContainer_);
    auto* clil = new QVBoxLayout(cliCard);
    clil->setContentsMargins(12, 10, 12, 10);
    clil->setSpacing(6);
    clil->addWidget(makeLabel(QStringLiteral("Прямой запуск в 1 клик (Codex / Antigravity CLI)"),
                              QStringLiteral("section"), false, cliCard));
    const auto cliInfo = core::detectCliAgents();
    for (const QString& cid : {QStringLiteral("codex_cli"), QStringLiteral("agy_cli")}) {
        const auto info = cliInfo.value(cid);
        auto* r = new QHBoxLayout();
        r->addWidget(makeLabel(info.name, QStringLiteral("section"), false, cliCard));
        r->addWidget(makeLabel(
            info.available ? QStringLiteral("Готов к запуску в 1 клик") : QStringLiteral("Не установлен"),
            info.available ? QStringLiteral("good") : QStringLiteral("tiny"), false, cliCard));
        r->addStretch(1);
        if (cid == QStringLiteral("agy_cli") && !info.available) {
            r->addWidget(makeButton(
                QStringLiteral("Установить agy CLI…"),
                []() { core::launchAgyCliInstaller(); },
                QStringLiteral("add"), QStringLiteral("flat"), {}, cliCard));
        }
        clil->addLayout(r);
    }
    advL->addWidget(cliCard);

    // Unsloth card (ports & .gguf paths inside «Для опытных»)
    const core::UnslothLocalStatus us = core::detectUnslothLocal(savedAi_);
    QFrame* usCard = makeCard(advancedAiContainer_);
    auto* usl = new QVBoxLayout(usCard);
    usl->setContentsMargins(12, 10, 12, 10);
    usl->setSpacing(6);
    usl->addWidget(makeLabel(QStringLiteral("Unsloth (порты Studio и локальные модели .gguf)"),
                             QStringLiteral("section"), false, usCard));
    auto* uform = new QFormLayout();
    uform->setSpacing(6);
    unslothUrlEdit_ = new QLineEdit(us.studioUrl, usCard);
    unslothUrlEdit_->setPlaceholderText(QStringLiteral("http://127.0.0.1:8888"));
    unslothKeyEdit_ = new QLineEdit(us.studioApiKey, usCard);
    unslothKeyEdit_->setEchoMode(QLineEdit::Password);
    unslothKeyEdit_->setPlaceholderText(QStringLiteral("sk-unsloth-… (если включён в Studio)"));
    unslothModelCombo_ = new QComboBox(usCard);
    unslothModelCombo_->setEditable(true);
    if (!us.studioModel.isEmpty()) {
        unslothModelCombo_->addItem(us.studioModel);
        unslothModelCombo_->setCurrentText(us.studioModel);
    }
    ggufPathCombo_ = new QComboBox(usCard);
    ggufPathCombo_->setEditable(true);
    for (const auto& g : us.ggufModels) {
        ggufPathCombo_->addItem(QStringLiteral("%1   —   %2").arg(g.label, core::winFileName(g.path)), g.path);
    }
    const QString savedGguf = savedAi_.value(QStringLiteral("gguf_path")).toString().trimmed();
    if (!savedGguf.isEmpty()) {
        const int gIdx = ggufPathCombo_->findData(savedGguf);
        if (gIdx >= 0) ggufPathCombo_->setCurrentIndex(gIdx);
        else ggufPathCombo_->setCurrentText(savedGguf);
    }
    auto* ggufRow = new QWidget(usCard);
    auto* ggufL = new QHBoxLayout(ggufRow);
    ggufL->setContentsMargins(0, 0, 0, 0);
    ggufL->addWidget(ggufPathCombo_, 1);
    ggufL->addWidget(makeButton(
        QStringLiteral("Выбрать…"),
        [this]() {
            const QString picked = QFileDialog::getOpenFileName(
                this, QStringLiteral("Выберите файл модели GGUF"), selectedGgufPath(),
                QStringLiteral("GGUF (*.gguf)"));
            if (picked.isEmpty()) return;
            try {
                ggufPathCombo_->setCurrentText(core::weightFiles(picked).front());
            } catch (const core::ModelError&) {
            }
        },
        QStringLiteral("folder"), QStringLiteral("flat"), {}, ggufRow));

    uform->addRow(QStringLiteral("Адрес Studio"), unslothUrlEdit_);
    uform->addRow(QStringLiteral("API-ключ"), unslothKeyEdit_);
    uform->addRow(QStringLiteral("Модель Studio"), unslothModelCombo_);
    uform->addRow(QStringLiteral("Файл .gguf"), ggufRow);
    usl->addLayout(uform);

    unslothStatusLabel_ = makeLabel({}, QStringLiteral("tiny"), true, usCard);
    unslothStatusLabel_->hide();
    auto* uBtnRow = new QHBoxLayout();
    uBtnRow->addWidget(makeButton(QStringLiteral("Проверить Unsloth Studio"),
                                  [this]() { (void)probeUnslothStudio(); },
                                  QStringLiteral("scan"), QStringLiteral("flat"), {}, usCard));
    uBtnRow->addStretch(1);
    usl->addLayout(uBtnRow);
    usl->addWidget(unslothStatusLabel_);
    advL->addWidget(usCard);

    // Cloud API card (unified cloud_url inside «Для опытных»)
    QFrame* cloudCard = makeCard(advancedAiContainer_);
    auto* cdl = new QVBoxLayout(cloudCard);
    cdl->setContentsMargins(12, 10, 12, 10);
    cdl->setSpacing(6);
    cdl->addWidget(makeLabel(QStringLiteral("Облачный API (Gemini / OpenAI / OpenRouter / DeepSeek / HTTPS)"),
                             QStringLiteral("section"), false, cloudCard));

    auto* cform = new QFormLayout();
    cform->setSpacing(6);
    cloudPresetCombo_ = new QComboBox(cloudCard);
    for (const auto& p : core::cloudApiPresets()) {
        cloudPresetCombo_->addItem(p.name, p.id);
    }
    const int cpIdx = cloudPresetCombo_->findData(cloudCfg.presetId);
    cloudPresetCombo_->setCurrentIndex(cpIdx >= 0 ? cpIdx : 0);

    cloudUrlEdit_ = new QLineEdit(cloudCfg.effectiveUrl, cloudCard);
    cloudUrlEdit_->setPlaceholderText(QStringLiteral("https://... (общий ключ cloud_url)"));
    cloudModelEdit_ = new QLineEdit(cloudCfg.modelName, cloudCard);
    cloudModelEdit_->setPlaceholderText(QStringLiteral("gemini-2.5-flash / gpt-4.1-mini"));
    cloudKeyEdit_ = new QLineEdit(cloudCfg.apiKey, cloudCard);
    cloudKeyEdit_->setEchoMode(QLineEdit::Password);
    cloudKeyEdit_->setPlaceholderText(QStringLiteral("API-ключ (хранится только на вашем ПК)"));

    cform->addRow(QStringLiteral("Провайдер"), cloudPresetCombo_);
    cform->addRow(QStringLiteral("Адрес (cloud_url)"), cloudUrlEdit_);
    cform->addRow(QStringLiteral("Модель"), cloudModelEdit_);
    cform->addRow(QStringLiteral("API-ключ"), cloudKeyEdit_);
    cdl->addLayout(cform);

    cloudStatusLabel_ = makeLabel({}, QStringLiteral("tiny"), true, cloudCard);
    cloudStatusLabel_->hide();
    auto* cBtnRow = new QHBoxLayout();
    cBtnRow->addWidget(makeButton(QStringLiteral("Проверить облачный API"),
                                  [this]() { (void)probeCloudApi(); },
                                  QStringLiteral("globe"), QStringLiteral("flat"), {}, cloudCard));
    cBtnRow->addStretch(1);
    cdl->addLayout(cBtnRow);
    cdl->addWidget(cloudStatusLabel_);

    connect(cloudPresetCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) {
                const QString pid = cloudPresetCombo_->currentData().toString();
                if (const auto* preset = core::findCloudApiPreset(pid)) {
                    if (!preset->baseUrl.isEmpty()) cloudUrlEdit_->setText(preset->baseUrl);
                    if (!preset->defaultModel.isEmpty()) cloudModelEdit_->setText(preset->defaultModel);
                }
            });
    advL->addWidget(cloudCard);

    // Other local servers card (LM Studio / Ollama ports inside «Для опытных»)
    QFrame* srvCard = makeCard(advancedAiContainer_);
    auto* svl = new QVBoxLayout(srvCard);
    svl->setContentsMargins(12, 10, 12, 10);
    svl->setSpacing(6);
    svl->addWidget(makeLabel(QStringLiteral("Другой локальный сервер и порты (LM Studio :1234 / Ollama :11434)"),
                             QStringLiteral("section"), false, srvCard));
    localServerUrlCombo_ = new QComboBox(srvCard);
    localServerUrlCombo_->setEditable(true);
    for (const auto& ep : core::defaultLocalEndpoints()) {
        localServerUrlCombo_->addItem(ep.url);
    }
    const QString savedSrv = savedAi_.value(QStringLiteral("server_url")).toString().trimmed();
    if (!savedSrv.isEmpty()) {
        localServerUrlCombo_->setCurrentText(savedSrv);
    }
    localServerStatusLabel_ = makeLabel(QStringLiteral("Только локально (127.0.0.1)"),
                                        QStringLiteral("tiny"), true, srvCard);
    auto* srvRow = new QHBoxLayout();
    srvRow->addWidget(localServerUrlCombo_, 1);
    srvRow->addWidget(makeButton(
        QStringLiteral("Проверить"),
        [this]() {
            const auto res = core::probeLocalServerDetailed(localServerUrlCombo_->currentText().trimmed());
            localServerStatusLabel_->setText(res.message);
        },
        QStringLiteral("scan"), QStringLiteral("flat"), {}, srvCard));
    svl->addLayout(srvRow);
    svl->addWidget(localServerStatusLabel_);
    advL->addWidget(srvCard);

    // MCP Clients & TOML/JSON / Unsloth JSON export card (G11, inside «Для опытных»)
    QFrame* mcpCard = makeCard(advancedAiContainer_);
    auto* mcpl = new QVBoxLayout(mcpCard);
    mcpl->setContentsMargins(12, 10, 12, 10);
    mcpl->setSpacing(6);
    mcpl->addWidget(makeLabel(
        QStringLiteral("Подключение внешних ИИ-клиентов (MCP / JSON / TOML) и Unsloth Studio"),
        QStringLiteral("section"), false, mcpCard));
    mcpl->addWidget(makeLabel(
        QStringLiteral("Подключает нативный manga-manager-mcp.exe к Antigravity, Codex, Claude Desktop "
                       "и Cursor, сохраняя все остальные настройки и серверы клиента."),
        QStringLiteral("tiny"), true, mcpCard));

    const auto detectedClients = core::detectMcpClients();
    for (const core::MCPClientStatus& st : detectedClients) {
        auto* row = new QHBoxLayout();
        row->setSpacing(8);
        auto* nameLbl = makeLabel(st.name, QStringLiteral("section"), false, mcpCard);
        auto* badgeLbl = makeLabel(
            st.connected ? QStringLiteral("Подключён")
                         : (st.installed ? QStringLiteral("Найден, не подключён")
                                         : QStringLiteral("Конфиг не найден")),
            st.connected ? QStringLiteral("good") : QStringLiteral("tiny"), false, mcpCard);
        const QString cid = st.id;
        auto* btn = makeButton(
            st.connected ? QStringLiteral("Обновить") : QStringLiteral("Подключить"),
            [this, cid]() { (void)connectMcpClientById(cid); },
            QStringLiteral("check"), st.connected ? QStringLiteral("flat") : QStringLiteral("primary"),
            st.configPath, mcpCard);
        row->addWidget(nameLbl);
        row->addWidget(badgeLbl, 1);
        row->addWidget(btn);
        mcpl->addLayout(row);
        mcpClientBadges_.insert(cid, badgeLbl);
        mcpConnectBtns_.insert(cid, btn);
    }

    auto* mcpToolRow = new QHBoxLayout();
    mcpToolRow->setSpacing(6);
    mcpToolRow->addWidget(makeButton(
        QStringLiteral("Скопировать JSON"),
        [this]() {
            if (QApplication::clipboard()) {
                QApplication::clipboard()->setText(core::buildJsonMcpSnippet());
            }
            if (mcpStatusLabel_) {
                mcpStatusLabel_->setText(QStringLiteral("JSON-конфиг MCP скопирован в буфер обмена."));
                mcpStatusLabel_->show();
            }
        },
        QStringLiteral("open"), QStringLiteral("flat"), {}, mcpCard));
    mcpToolRow->addWidget(makeButton(
        QStringLiteral("Скопировать TOML (Codex)"),
        [this]() {
            if (QApplication::clipboard()) {
                QApplication::clipboard()->setText(core::buildCodexTomlSnippet());
            }
            if (mcpStatusLabel_) {
                mcpStatusLabel_->setText(QStringLiteral("TOML-секция для Codex скопирована в буфер обмена."));
                mcpStatusLabel_->show();
            }
        },
        QStringLiteral("open"), QStringLiteral("flat"), {}, mcpCard));
    unslothMcpExportBtn_ = makeButton(
        QStringLiteral("Экспорт JSON для Unsloth…"),
        [this]() {
            const QString dest = QFileDialog::getSaveFileName(
                this, QStringLiteral("Сохранить MCP JSON для Unsloth Studio"),
                QStringLiteral("manga-manager-ai-mcp.json"),
                QStringLiteral("JSON (*.json)"));
            if (!dest.isEmpty()) {
                (void)exportUnslothMcpJsonTo(dest);
            }
        },
        QStringLiteral("folder"), QStringLiteral("flat"), {}, mcpCard);
    mcpToolRow->addWidget(unslothMcpExportBtn_);
    mcpToolRow->addStretch(1);
    mcpl->addLayout(mcpToolRow);

    mcpStatusLabel_ = makeLabel({}, QStringLiteral("tiny"), true, mcpCard);
    mcpStatusLabel_->hide();
    mcpl->addWidget(mcpStatusLabel_);
    advL->addWidget(mcpCard);

    // Optional Smart Vision module card (ONNX Runtime + DirectML, zero Python)
    QFrame* svCard = makeCard(advancedAiContainer_);
    auto* smartVisL = new QVBoxLayout(svCard);
    smartVisL->setContentsMargins(14, 12, 14, 12);
    smartVisL->setSpacing(6);
    smartVisL->addWidget(makeLabel(
        QStringLiteral("Подключаемый модуль «Умное зрение» (ONNX Runtime / DirectML)"),
        QStringLiteral("h2"), false, svCard));
    smartVisL->addWidget(makeLabel(
        QStringLiteral("Устанавливается по желанию в пользовательский каталог с проверкой версии и SHA-256. "
                       "Python не требуется; отключение или удаление не мешает чтению."),
        QStringLiteral("tiny"), true, svCard));

    const core::SmartVisionConfig savedSv =
        store_ ? core::loadSmartVisionConfig(*store_) : core::SmartVisionConfig{};
    smartVisionEnabledCheck_ =
        new QCheckBox(QStringLiteral("Включить подключаемый модуль «Умное зрение»"), svCard);
    smartVisionEnabledCheck_->setChecked(savedSv.enabled);
    smartVisL->addWidget(smartVisionEnabledCheck_);

    auto* svProvRow = new QHBoxLayout();
    svProvRow->setSpacing(8);
    svProvRow->addWidget(makeLabel(QStringLiteral("Ускорение:"), QStringLiteral("muted"), false, svCard));
    smartVisionProviderCombo_ = new QComboBox(svCard);
    smartVisionProviderCombo_->addItem(QStringLiteral("Авто (DirectML / CPU)"), QStringLiteral("auto"));
    smartVisionProviderCombo_->addItem(QStringLiteral("Только DirectML (GPU)"), QStringLiteral("dml"));
    smartVisionProviderCombo_->addItem(QStringLiteral("Только CPU"), QStringLiteral("cpu"));
    const int svProvIdx = smartVisionProviderCombo_->findData(savedSv.preferredProvider);
    if (svProvIdx >= 0) smartVisionProviderCombo_->setCurrentIndex(svProvIdx);
    svProvRow->addWidget(smartVisionProviderCombo_, 1);
    smartVisL->addLayout(svProvRow);

    auto* svBtnRow = new QHBoxLayout();
    svBtnRow->setSpacing(8);
    smartVisionInstallBtn_ = makeButton(
        QStringLiteral("Установить из пакета…"),
        [this]() {
            const QString pkg = QFileDialog::getOpenFileName(
                this, QStringLiteral("Выберите ZIP-пакет модуля «Умное зрение»"),
                profileDir_, QStringLiteral("ZIP-пакет (*.zip)"));
            if (!pkg.isEmpty()) {
                core::SmartVisionPackageSpec spec;
                spec.source = pkg;
                (void)installSmartVisionPackage(spec);
            }
        },
        QStringLiteral("folder"), QStringLiteral("flat"), {}, svCard);
    svBtnRow->addWidget(smartVisionInstallBtn_);

    svBtnRow->addWidget(makeButton(
        QStringLiteral("Проверить"),
        [this]() { (void)refreshSmartVisionStatus(); },
        QStringLiteral("check"), QStringLiteral("flat"), {}, svCard));

    smartVisionUninstallBtn_ = makeButton(
        QStringLiteral("Удалить модуль"),
        [this]() { (void)uninstallSmartVision(); },
        QStringLiteral("trash"), QStringLiteral("flat"), {}, svCard);
    svBtnRow->addWidget(smartVisionUninstallBtn_);
    svBtnRow->addStretch(1);
    smartVisL->addLayout(svBtnRow);

    smartVisionStatusLabel_ = makeLabel({}, QStringLiteral("tiny"), true, svCard);
    smartVisionStatusLabel_->setTextFormat(Qt::PlainText);
    smartVisL->addWidget(smartVisionStatusLabel_);

    // Opt-in Russian semantic search (Qwen3-Embedding-0.6B) with independently versioned & deletable index
    const core::SemanticSearchConfig savedSem =
        store_ ? core::loadSemanticSearchConfig(*store_) : core::SemanticSearchConfig{};
    semanticSearchEnabledCheck_ = new QCheckBox(
        QStringLiteral("Включить смысловой поиск по-русски (Qwen3-Embedding-0.6B, по выбору)"), svCard);
    semanticSearchEnabledCheck_->setChecked(savedSem.enabled);
    smartVisL->addWidget(semanticSearchEnabledCheck_);

    auto* semRow = new QHBoxLayout();
    semRow->setSpacing(8);
    deleteSemanticIndexBtn_ = makeButton(
        QStringLiteral("Удалить смысловой индекс"),
        [this]() { (void)deleteSemanticIndex(); },
        QStringLiteral("trash"), QStringLiteral("flat"),
        QStringLiteral("Удалить только файл смыслового индекса без изменения библиотеки и обычного поиска"),
        svCard);
    semRow->addWidget(deleteSemanticIndexBtn_);
    semRow->addStretch(1);
    smartVisL->addLayout(semRow);

    semanticIndexStatusLabel_ = makeLabel({}, QStringLiteral("tiny"), true, svCard);
    semanticIndexStatusLabel_->setTextFormat(Qt::PlainText);
    smartVisL->addWidget(semanticIndexStatusLabel_);
    advL->addWidget(svCard);

    connect(smartVisionEnabledCheck_, &QCheckBox::toggled, this, [this](bool enabled) {
        setSmartVisionEnabled(enabled);
    });
    connect(smartVisionProviderCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (store_ && smartVisionEnabledCheck_ && smartVisionProviderCombo_) {
            core::saveSmartVisionConfig(
                *store_,
                core::SmartVisionConfig{smartVisionEnabledCheck_->isChecked(),
                                        smartVisionProviderCombo_->currentData().toString()});
        }
        (void)refreshSmartVisionStatus();
    });
    connect(semanticSearchEnabledCheck_, &QCheckBox::toggled, this, [this](bool enabled) {
        setSemanticSearchEnabled(enabled);
    });
    (void)refreshSmartVisionStatus();
    (void)refreshSemanticIndexStatus();

    aiL->addWidget(advancedAiContainer_);

    // Wire mode radio buttons & combo box synchronization
    connect(modeAutoRadio_, &QRadioButton::toggled, this, [this](bool on) {
        if (on) syncAccessModeUi(QStringLiteral("auto"), false);
    });
    connect(modeOfflineRadio_, &QRadioButton::toggled, this, [this](bool on) {
        if (on) syncAccessModeUi(QStringLiteral("offline_only"), false);
    });
    connect(modeCloudRadio_, &QRadioButton::toggled, this, [this](bool on) {
        if (on) syncAccessModeUi(QStringLiteral("cloud"), false);
    });
    connect(aiAccessModeCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        syncAccessModeUi(aiAccessModeCombo_->currentData().toString(), true);
    });
    connect(advancedAiToggle_, &QToolButton::toggled, this, [this](bool on) {
        setAdvancedAiExpanded(on);
    });

    const QString curMode = core::aiAccessModeToString(core::readAiAccessMode(savedAi_));
    syncAccessModeUi(curMode, false);

    aiL->addStretch(1);
    tabs_->addTab(scroll, QStringLiteral("ИИ и агенты"));
}

void SettingsDialog::syncAccessModeUi(const QString& modeCode, bool fromCombo) {
    const QString norm = (modeCode == QStringLiteral("offline_only") || modeCode == QStringLiteral("cloud"))
                             ? modeCode
                             : QStringLiteral("auto");
    if (!fromCombo && aiAccessModeCombo_) {
        const int idx = aiAccessModeCombo_->findData(norm);
        if (idx >= 0 && aiAccessModeCombo_->currentIndex() != idx) {
            const QSignalBlocker blocker(aiAccessModeCombo_);
            aiAccessModeCombo_->setCurrentIndex(idx);
        }
    }
    if (modeAutoRadio_ && modeOfflineRadio_ && modeCloudRadio_) {
        const QSignalBlocker b1(modeAutoRadio_);
        const QSignalBlocker b2(modeOfflineRadio_);
        const QSignalBlocker b3(modeCloudRadio_);
        modeAutoRadio_->setChecked(norm == QStringLiteral("auto"));
        modeOfflineRadio_->setChecked(norm == QStringLiteral("offline_only"));
        modeCloudRadio_->setChecked(norm == QStringLiteral("cloud"));
    }
    if (cloudConsentCheck_) {
        const bool isCloud = (norm == QStringLiteral("cloud"));
        cloudConsentCheck_->setEnabled(isCloud);
        if (!isCloud) {
            cloudConsentCheck_->setChecked(false);
        }
    }
    if (accessModeHintLabel_) {
        if (norm == QStringLiteral("offline_only")) {
            accessModeHintLabel_->setText(QStringLiteral(
                "Офлайн-режим активен: внешние каталоги, облачный ИИ, SHA-1 обложки и веб-поиск CLI заблокированы."));
        } else if (norm == QStringLiteral("cloud")) {
            accessModeHintLabel_->setText(QStringLiteral(
                "Облачный ИИ заработает только после отметки галочки согласия выше и ввода API-ключа в разделе «Для опытных»."));
        } else {
            accessModeHintLabel_->setText(QStringLiteral(
                "В режиме «Авто» сначала используются каталоги и локальный ИИ на ПК; облачный ИИ не вызывается."));
        }
    }
}

void SettingsDialog::setAiAccessMode(const QString& modeCode) {
    syncAccessModeUi(modeCode, false);
}

void SettingsDialog::setCloudConsent(bool enabled) {
    if (cloudConsentCheck_) {
        cloudConsentCheck_->setChecked(enabled);
    }
}

void SettingsDialog::setCoverSha1Allowed(bool enabled) {
    if (coverSha1Check_) coverSha1Check_->setChecked(enabled);
    if (coverSha1SitesCheck_) coverSha1SitesCheck_->setChecked(enabled);
}

void SettingsDialog::setAdvancedAiExpanded(bool expanded) {
    if (advancedAiToggle_) {
        const QSignalBlocker b(advancedAiToggle_);
        advancedAiToggle_->setChecked(expanded);
        advancedAiToggle_->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    }
    if (advancedAiContainer_) {
        advancedAiContainer_->setVisible(expanded);
    }
}

void SettingsDialog::setAdvancedSitesExpanded(bool expanded) {
    if (advancedSitesToggle_) {
        const QSignalBlocker b(advancedSitesToggle_);
        advancedSitesToggle_->setChecked(expanded);
        advancedSitesToggle_->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    }
    if (advancedSitesContainer_) {
        advancedSitesContainer_->setVisible(expanded);
    }
}

QString SettingsDialog::selectedGgufPath() const {
    if (!ggufPathCombo_) return {};
    const int idx = ggufPathCombo_->currentIndex();
    const QString dataPath = idx >= 0 ? ggufPathCombo_->itemData(idx).toString() : QString{};
    const QString txt = ggufPathCombo_->currentText().trimmed();
    if (!dataPath.isEmpty() && idx >= 0 && txt == ggufPathCombo_->itemText(idx)) {
        return dataPath;
    }
    return txt;
}

bool SettingsDialog::migrateLegacyCloudConfig(bool adoptLegacyUrl) {
    if (!core::migrateLegacyCloudUrl(savedAi_, adoptLegacyUrl)) {
        return false;
    }
    if (store_) {
        store_->set(QStringLiteral("ai_assistant"), core::JsonValue(savedAi_));
    }
    if (cloudMigrationBanner_) cloudMigrationBanner_->hide();
    const auto res = core::resolveCloudApiSettings(savedAi_);
    if (cloudUrlEdit_) cloudUrlEdit_->setText(res.effectiveUrl);
    return true;
}

core::LocalServerProbeResult SettingsDialog::probeUnslothStudio() {
    const QString url = unslothUrlEdit_->text().trimmed().isEmpty()
                            ? QString::fromLatin1(core::kUnslothDefaultUrl)
                            : unslothUrlEdit_->text().trimmed();
    const auto res = core::probeLocalServerDetailed(url, unslothKeyEdit_->text().trimmed());
    if (unslothStatusLabel_) {
        unslothStatusLabel_->setText(res.message);
        unslothStatusLabel_->show();
    }
    if (res.ok && !res.models.isEmpty() && unslothModelCombo_) {
        const QString cur = unslothModelCombo_->currentText().trimmed();
        unslothModelCombo_->clear();
        for (const QString& m : res.models) unslothModelCombo_->addItem(m);
        if (!cur.isEmpty()) unslothModelCombo_->setCurrentText(cur);
    }
    return res;
}

core::CloudProbeResult SettingsDialog::probeCloudApi() {
    const QString modeStr = aiAccessModeCombo_
                                ? aiAccessModeCombo_->currentData().toString()
                                : QStringLiteral("auto");
    if (modeStr == QStringLiteral("offline_only")) {
        const core::CloudProbeResult blocked{
            false,
            QStringLiteral("Включён режим «Только офлайн на этом ПК» — проверка облачного API запрещена."),
            {},
        };
        if (cloudStatusLabel_) {
            cloudStatusLabel_->setText(blocked.message);
            cloudStatusLabel_->show();
        }
        return blocked;
    }
    if (modeStr != QStringLiteral("cloud") ||
        (cloudConsentCheck_ != nullptr && !cloudConsentCheck_->isChecked())) {
        const core::CloudProbeResult blocked{
            false,
            QStringLiteral("Облачный ИИ требует явного согласия: выберите «Облачный ИИ по ключу» и поставьте галочку согласия."),
            {},
        };
        if (cloudStatusLabel_) {
            cloudStatusLabel_->setText(blocked.message);
            cloudStatusLabel_->show();
        }
        return blocked;
    }
    const auto res = core::probeCloudApi(cloudUrlEdit_->text().trimmed(), cloudKeyEdit_->text().trimmed());
    if (cloudStatusLabel_) {
        cloudStatusLabel_->setText(res.message);
        cloudStatusLabel_->show();
    }
    return res;
}

void SettingsDialog::refreshMcpClientStatuses() {
    const auto clients = core::detectMcpClients();
    for (const core::MCPClientStatus& st : clients) {
        if (QLabel* badge = mcpClientBadges_.value(st.id, nullptr)) {
            badge->setText(st.connected ? QStringLiteral("Подключён")
                                        : (st.installed ? QStringLiteral("Найден, не подключён")
                                                        : QStringLiteral("Конфиг не найден")));
            badge->setProperty("role", st.connected ? QStringLiteral("good") : QStringLiteral("tiny"));
        }
        if (QPushButton* btn = mcpConnectBtns_.value(st.id, nullptr)) {
            btn->setText(st.connected ? QStringLiteral("Обновить") : QStringLiteral("Подключить"));
            btn->setToolTip(st.configPath);
        }
    }
}

bool SettingsDialog::connectMcpClientById(const QString& clientId, QString* errorOut) {
    try {
        const core::MCPClientStatus st = core::connectMcpClient(clientId);
        refreshMcpClientStatuses();
        if (mcpStatusLabel_) {
            mcpStatusLabel_->setText(
                QStringLiteral("%1 подключён (%2).").arg(st.name, st.configPath));
            mcpStatusLabel_->show();
        }
        return true;
    } catch (const std::exception& exc) {
        const QString err = QString::fromUtf8(exc.what());
        if (errorOut) *errorOut = err;
        if (mcpStatusLabel_) {
            mcpStatusLabel_->setText(err);
            mcpStatusLabel_->show();
        }
        return false;
    }
}

bool SettingsDialog::exportUnslothMcpJsonTo(const QString& filePath, QString* errorOut) {
    QString err;
    const bool ok = core::exportUnslothMcpJson(filePath, {}, &err);
    if (!ok) {
        if (errorOut) *errorOut = err;
        if (mcpStatusLabel_) {
            mcpStatusLabel_->setText(err);
            mcpStatusLabel_->show();
        }
        return false;
    }
    if (mcpStatusLabel_) {
        mcpStatusLabel_->setText(
            QStringLiteral("JSON для Unsloth Studio сохранён: %1").arg(core::normalizeWinPath(filePath)));
        mcpStatusLabel_->show();
    }
    return true;
}

core::SmartVisionStatus SettingsDialog::refreshSmartVisionStatus() {
    const QString moduleDir = core::smartVisionModuleDir(profileDir_);
    core::SmartVisionConfig cfg;
    cfg.enabled = smartVisionEnabledCheck_ ? smartVisionEnabledCheck_->isChecked() : false;
    cfg.preferredProvider = smartVisionProviderCombo_
                                ? smartVisionProviderCombo_->currentData().toString()
                                : QStringLiteral("auto");
    const auto status = core::probeSmartVisionCapabilities(moduleDir, cfg);
    if (smartVisionStatusLabel_) {
        smartVisionStatusLabel_->setText(status.summary);
    }
    if (smartVisionUninstallBtn_) {
        smartVisionUninstallBtn_->setEnabled(status.installed && !preview_);
    }
    if (smartVisionInstallBtn_) {
        smartVisionInstallBtn_->setEnabled(!preview_);
    }
    return status;
}

core::SmartVisionInstallResult SettingsDialog::installSmartVisionPackage(const core::SmartVisionPackageSpec& spec) {
    const QString moduleDir = core::smartVisionModuleDir(profileDir_);
    const auto res = core::installSmartVisionModule(moduleDir, spec);
    if (res.ok) {
        if (smartVisionEnabledCheck_) {
            const QSignalBlocker b(smartVisionEnabledCheck_);
            smartVisionEnabledCheck_->setChecked(true);
        }
        if (store_) {
            const QString prov = smartVisionProviderCombo_
                                     ? smartVisionProviderCombo_->currentData().toString()
                                     : QStringLiteral("auto");
            core::saveSmartVisionConfig(*store_, core::SmartVisionConfig{true, prov});
        }
        (void)refreshSmartVisionStatus();
    } else if (smartVisionStatusLabel_) {
        smartVisionStatusLabel_->setText(QStringLiteral("Ошибка установки: %1").arg(res.error));
    }
    return res;
}

bool SettingsDialog::uninstallSmartVision(QString* errorOut) {
    const QString moduleDir = core::smartVisionModuleDir(profileDir_);
    QString err;
    const bool ok = core::uninstallSmartVisionModule(moduleDir, &err);
    if (errorOut) *errorOut = err;
    if (ok) {
        if (smartVisionEnabledCheck_) {
            const QSignalBlocker b(smartVisionEnabledCheck_);
            smartVisionEnabledCheck_->setChecked(false);
        }
        if (store_) {
            const QString prov = smartVisionProviderCombo_
                                     ? smartVisionProviderCombo_->currentData().toString()
                                     : QStringLiteral("auto");
            core::saveSmartVisionConfig(*store_, core::SmartVisionConfig{false, prov});
        }
        (void)refreshSmartVisionStatus();
    } else if (smartVisionStatusLabel_) {
        smartVisionStatusLabel_->setText(QStringLiteral("Ошибка удаления: %1").arg(err));
    }
    return ok;
}

void SettingsDialog::setSmartVisionEnabled(bool enabled) {
    if (smartVisionEnabledCheck_ && smartVisionEnabledCheck_->isChecked() != enabled) {
        const QSignalBlocker b(smartVisionEnabledCheck_);
        smartVisionEnabledCheck_->setChecked(enabled);
    }
    if (store_) {
        const QString prov = smartVisionProviderCombo_
                                 ? smartVisionProviderCombo_->currentData().toString()
                                 : QStringLiteral("auto");
        core::saveSmartVisionConfig(*store_, core::SmartVisionConfig{enabled, prov});
    }
    (void)refreshSmartVisionStatus();
}

core::SemanticIndexInfo SettingsDialog::refreshSemanticIndexStatus() {
    const QString idxPath = core::semanticIndexPathForProfile(profileDir_);
    const QString modDir = core::smartVisionModuleDir(profileDir_);
    const core::SmartVisionConfig svCfg{
        smartVisionEnabledCheck_ ? smartVisionEnabledCheck_->isChecked() : false,
        smartVisionProviderCombo_ ? smartVisionProviderCombo_->currentData().toString() : QStringLiteral("auto"),
    };
    const auto avail = core::checkQwen3EmbeddingAvailability(modDir, svCfg);
    const auto info = core::inspectSemanticIndex(idxPath, avail.ready ? avail.modelFingerprint : QString());
    if (semanticIndexStatusLabel_) {
        semanticIndexStatusLabel_->setText(info.summary);
    }
    if (deleteSemanticIndexBtn_) {
        deleteSemanticIndexBtn_->setEnabled(info.exists && !preview_);
    }
    return info;
}

void SettingsDialog::setSemanticSearchEnabled(bool enabled) {
    if (semanticSearchEnabledCheck_ && semanticSearchEnabledCheck_->isChecked() != enabled) {
        const QSignalBlocker b(semanticSearchEnabledCheck_);
        semanticSearchEnabledCheck_->setChecked(enabled);
    }
    if (store_) {
        core::SemanticSearchConfig cfg = core::loadSemanticSearchConfig(*store_);
        cfg.enabled = enabled;
        core::saveSemanticSearchConfig(*store_, cfg);
    }
    (void)refreshSemanticIndexStatus();
}

bool SettingsDialog::deleteSemanticIndex(QString* errorOut) {
    const QString idxPath = core::semanticIndexPathForProfile(profileDir_);
    QString err;
    const bool ok = core::deleteSemanticIndex(idxPath, &err);
    if (errorOut) *errorOut = err;
    (void)refreshSemanticIndexStatus();
    if (!ok && semanticIndexStatusLabel_) {
        semanticIndexStatusLabel_->setText(QStringLiteral("Ошибка удаления индекса: %1").arg(err));
    }
    return ok;
}

}  // namespace mma::ui
