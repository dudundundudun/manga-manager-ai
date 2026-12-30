#include "ui/main_window.hpp"
#include "ui/style_search_dialog.hpp"
#include "ui/wd_tagger_dialog.hpp"

#include "core/demo.hpp"
#include "core/diagnostics.hpp"
#include "core/jp_authors.hpp"
#include "core/pdf_export.hpp"
#include "core/version.hpp"
#include "core/win_paths.hpp"
#include "ui/miko_dialog.hpp"
#include "ui/style.hpp"

#include <QCloseEvent>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QMessageBox>
#include <QMenu>
#include <QMimeData>
#include <QSizePolicy>
#include <QStandardPaths>
#include <QStyle>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace mma::ui {

// --- DropNavButton (D15: «Сборка» tab accepts dropped library cards in order) ---

DropNavButton::DropNavButton(const QString& text, bool acceptCardDrops, QWidget* parent)
    : QPushButton(text, parent), acceptCardDrops_(acceptCardDrops) {
    setProperty("role", QStringLiteral("nav"));
    setCursor(Qt::PointingHandCursor);
    setAcceptDrops(acceptCardDrops_);
}

QStringList DropNavButton::parseItemUids(const QMimeData* mime) {
    if (mime == nullptr || !mime->hasFormat(QString::fromUtf8(kItemUidsMime))) {
        return {};
    }
    const auto parsed = core::parseJson(mime->data(QString::fromUtf8(kItemUidsMime)));
    if (!parsed.has_value() || !parsed->isArray()) {
        return {};
    }
    QStringList uids;
    for (const auto& el : parsed->asArray()) {
        const QString u = el.toString();
        if (!u.isEmpty() && !uids.contains(u)) {
            uids.append(u);
        }
    }
    return uids;
}

void DropNavButton::dragEnterEvent(QDragEnterEvent* event) {
    if (acceptCardDrops_ && event != nullptr && !parseItemUids(event->mimeData()).isEmpty()) {
        event->acceptProposedAction();
        return;
    }
    if (event != nullptr) event->ignore();
}

void DropNavButton::dragMoveEvent(QDragMoveEvent* event) {
    if (acceptCardDrops_ && event != nullptr && !parseItemUids(event->mimeData()).isEmpty()) {
        event->acceptProposedAction();
        return;
    }
    if (event != nullptr) event->ignore();
}

void DropNavButton::dropEvent(QDropEvent* event) {
    if (!acceptCardDrops_ || event == nullptr) {
        if (event != nullptr) event->ignore();
        return;
    }
    const QStringList uids = parseItemUids(event->mimeData());
    if (uids.isEmpty()) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
    emit itemUidsDropped(uids);
}

MainWindow::MainWindow(const QString& homeDir, bool preview, QWidget* parent)
    : QMainWindow(parent), homeDir_(homeDir), preview_(preview) {
    setWindowTitle(QString::fromUtf8(kAppName));
    setWindowIcon(appLogoIcon());
    setAcceptDrops(true);
    resize(1220, 820);
    setMinimumSize(940, 640);

    auto* root = new QFrame(this);
    root->setObjectName(QStringLiteral("base"));
    auto* rootLayout = new QVBoxLayout(root);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // --- Top Bar ---
    topBar_ = new QFrame(root);
    topBar_->setObjectName(QStringLiteral("top"));
    auto* topLayout = new QHBoxLayout(topBar_);
    topLayout->setContentsMargins(20, 11, 20, 11);
    topLayout->setSpacing(12);

    auto* logo = makeLabel({}, {}, false, topBar_);
    logo->setPixmap(appLogoIcon().pixmap(32, 32));
    topLayout->addWidget(logo);
    topLayout->addWidget(makeLabel(QString::fromUtf8(kAppName), QStringLiteral("brand"), false, topBar_));

    demoBadge_ = makeLabel(QStringLiteral("Демо"), QStringLiteral("tag"), false, topBar_);
    demoBadge_->hide();
    topLayout->addWidget(demoBadge_);

    previewBadge_ = makeLabel(QStringLiteral("Предпросмотр"), QStringLiteral("tag"), false, topBar_);
    previewBadge_->setVisible(preview_);
    topLayout->addWidget(previewBadge_);

    topLayout->addStretch(1);

    // 4-tab segmented switcher (Библиотека | Связи | Сборка | Готовые)
    auto* navBox = new QFrame(topBar_);
    navBox->setObjectName(QStringLiteral("pillbar"));
    auto* navLayout = new QHBoxLayout(navBox);
    navLayout->setContentsMargins(3, 3, 3, 3);
    navLayout->setSpacing(4);

    const char* kTabNames[4] = {"Библиотека", "Связи", "Сборка", "Готовые"};
    for (int i = 0; i < 4; ++i) {
        auto* navBtn = new DropNavButton(QString::fromUtf8(kTabNames[i]), /*acceptCardDrops=*/(i == 2), navBox);
        connect(navBtn, &QPushButton::clicked, this, [this, i]() { switchTab(i); });
        if (i == 2) {
            connect(navBtn, &DropNavButton::itemUidsDropped, this, [this](const QStringList& uids) {
                addDroppedUidsToBuilder(uids);
            });
        }
        navButtons_[static_cast<std::size_t>(i)] = navBtn;
        navLayout->addWidget(navBtn);
    }
    topLayout->addWidget(navBox);
    topLayout->addStretch(1);

    scanBtn_ = makeButton(
        QStringLiteral("Обновить"),
        [this]() { startScan(); },
        QStringLiteral("scan"),
        QStringLiteral("flat"),
        QStringLiteral("Просканировать папки заново"),
        topBar_);
    smartAssistantBtn_ = makeButton(
        QStringLiteral("Умный помощник"),
        [this]() { (void)openSmartAssistant(); },
        QStringLiteral("sparkle"),
        QStringLiteral("flat"),
        QStringLiteral("Единый помощник по текущей вкладке: каталоги, ИИ, MCP и ручной обмен"),
        topBar_);
    settingsBtn_ = makeButton(
        QStringLiteral("Настройки"),
        [this]() { openSettingsDialog(); },
        QStringLiteral("settings"),
        QStringLiteral("flat"),
        QStringLiteral("Открыть настройки приложения"),
        topBar_);
    topLayout->addWidget(scanBtn_);
    topLayout->addWidget(smartAssistantBtn_);
    topLayout->addWidget(settingsBtn_);
    rootLayout->addWidget(topBar_);

    // --- Main Content Stack (0=Welcome, 1=Library, 2=Graph, 3=Builder, 4=Ready) ---
    stack_ = new QStackedWidget(root);
    stack_->addWidget(buildWelcomePage());
    libraryView_ = new LibraryView(stack_);
    stack_->addWidget(libraryView_);
    graphView_ = new GraphView(stack_);
    stack_->addWidget(graphView_);
    builderView_ = new BuilderView(stack_);
    stack_->addWidget(builderView_);
    readyView_ = new ReadyView(stack_);
    stack_->addWidget(readyView_);
    rootLayout->addWidget(stack_, 1);

    connect(libraryView_, &LibraryView::sendToBuilder, this, [this](const std::vector<core::Item>& items) {
        sendToBuilder(items);
    });
    connect(builderView_, &BuilderView::queueChanged, this, [this](int count) {
        if (QPushButton* btn = navButton(2); btn != nullptr) {
            btn->setText(count > 0 ? QStringLiteral("Сборка · %1").arg(count) : QStringLiteral("Сборка"));
        }
        if (!closing_ && !restoringState_ && hasOpenProfile()) {
            core::JsonArray uids;
            for (const auto& it : builderView_->queuedItems()) {
                uids.push_back(core::JsonValue(it.uid));
            }
            core::JsonObject qObj;
            qObj.insert(QStringLiteral("title"), core::JsonValue(builderView_->titleEdit()->text().trimmed()));
            qObj.insert(QStringLiteral("author"), core::JsonValue(builderView_->authorEdit()->text().trimmed()));
            qObj.insert(QStringLiteral("uids"), core::JsonValue(std::move(uids)));
            store_->set(QStringLiteral("builder_queue"), core::JsonValue(std::move(qObj)));
        }
    });
    connect(builderView_, &BuilderView::externalPathsDropped, this, [this](const QStringList& paths) {
        onExternalDrop(paths);
    });
    connect(builderView_, &BuilderView::verifyOrderRequested, this, [this]() {
        openOrderVerifyDialog();
    });
    connect(builderView_, &BuilderView::manualTocRequested, this, [this]() {
        openManualTocDialog();
    });
    connect(builderView_, &BuilderView::chooseTargetRequested, this, [this]() {
        openSettingsDialog();
    });
    connect(builderView_, &BuilderView::buildRequested, this, [this](const BuildRequestPayload& payload) {
        startBuildFromPayload(payload);
    });
    connect(builderView_, &BuilderView::showItemInGraphRequested, this, [this](const core::Item& it) {
        openItemInGraph(it);
    });
    connect(builderView_, &BuilderView::showAuthorInGraphRequested, this, [this](const QString& ak) {
        openAuthorInGraph(ak);
    });

    connect(graphView_, &GraphView::sendChainToBuilder, this,
            [this](const std::vector<core::Item>& chain, const QString& title, const QString& author) {
                sendToBuilder(chain, title, author, /*replaceQueue=*/true);
            });
    connect(graphView_, &GraphView::edgeAdded, this,
            [this](const QString& src, const QString& dst, const QString& kind, const QString& note) {
                if (closing_ || !hasOpenProfile()) return;
                store_->saveEdge(src, dst, kind, note, QStringLiteral("user"));
                refreshFromStore();
                showUndoToast(
                    QStringLiteral("Связь добавлена (%1)").arg(core::edgeKindLabel(kind)),
                    [this, src, dst, kind]() {
                        if (!hasOpenProfile()) return;
                        store_->deleteEdge(src, dst, kind);
                        refreshFromStore();
                    });
            });
    connect(graphView_, &GraphView::edgeDeleted, this,
            [this](const QString& src, const QString& dst, const QString& kind) {
                if (closing_ || !hasOpenProfile()) return;
                QString prevNote;
                QString prevOrigin = QStringLiteral("user");
                for (const auto& e : store_->listEdges()) {
                    if (e.src == src && e.dst == dst && e.kind == kind) {
                        prevNote = e.note;
                        prevOrigin = e.origin;
                        break;
                    }
                }
                store_->deleteEdge(src, dst, kind);
                refreshFromStore();
                showUndoToast(
                    QStringLiteral("Связь удалена"),
                    [this, src, dst, kind, prevNote, prevOrigin]() {
                        if (!hasOpenProfile()) return;
                        store_->saveEdge(src, dst, kind, prevNote, prevOrigin);
                        refreshFromStore();
                    });
            });
    connect(graphView_, &GraphView::missingAdded, this,
            [this](const QString& id, const QString& title, const QString& author,
                   const QString& date, const QString& note) {
                if (closing_ || !hasOpenProfile()) return;
                store_->saveMissingNode(id, title, author, date, note);
                refreshFromStore();
                showUndoToast(
                    QStringLiteral("Добавлен пропуск «%1»").arg(title),
                    [this, id]() {
                        if (!hasOpenProfile()) return;
                        store_->deleteMissingNode(id);
                        refreshFromStore();
                    });
            });
    connect(graphView_, &GraphView::missingDeleted, this, [this](const QString& id) {
        if (closing_ || !hasOpenProfile()) return;
        store_->deleteMissingNode(id);
        refreshFromStore();
    });
    connect(graphView_, &GraphView::openExternalAiRequested, this,
            [this](const std::vector<core::Item>& visibleItems,
                   const std::vector<core::GraphEdge>& edges,
                   const QString& authorLabel) {
                openExternalAiDialog(visibleItems, edges, authorLabel);
            });
    connect(graphView_, &GraphView::proposalAccepted, this, [this](const core::ExternalProposal& prop) {
        if (closing_ || !hasOpenProfile()) return;
        const QString consumedId = pendingGraphProposalId_;
        pendingGraphProposalId_.clear();
        core::applyProposal(*store_, items_, prop);
        if (!consumedId.isEmpty()) {
            store_->deleteProposal(consumedId);
        }
        refreshFromStore();
    });
    connect(graphView_, &GraphView::proposalRejected, this, [this]() {
        pendingGraphProposalId_.clear();
    });
    connect(graphView_, &GraphView::requestOpenReader, this, [this](const core::Item& it) {
        openReader(it);
    });
    connect(graphView_, &GraphView::requestEditItem, this, [this](const core::Item& it) {
        editItem(it);
    });
    connect(graphView_, &GraphView::requestOnlineLookup, this, [this](const core::Item& it) {
        openOnlineLookup(it, 0);
    });
    connect(graphView_, &GraphView::requestRevealItem, this, [this](const core::Item& it) {
        revealPathInExplorer(it.path);
    });
    connect(graphView_, &GraphView::requestOpenFolder, this, [this](const QString& folder) {
        if (openFolderHook_) {
            openFolderHook_(folder);
        } else {
            QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
        }
    });
    connect(graphView_, &GraphView::requestRenameItem, this, [this](const core::Item& it) {
        const QString curName = core::winFileName(it.path);
        const QString stem = it.isArchive ? QFileInfo(curName).completeBaseName() : curName;
        bool ok = false;
        const QString newName = QInputDialog::getText(
            this, QStringLiteral("Переименовать на диске"),
            QStringLiteral("Новое имя (исходные данные и теги сохранятся):"),
            QLineEdit::Normal, stem, &ok);
        if (ok && !newName.trimmed().isEmpty()) {
            renameLibraryItem(it, newName.trimmed());
        }
    });
    connect(graphView_, &GraphView::requestDeleteItems, this, [this](const std::vector<core::Item>& sel) {
        deleteLibraryItems(sel);
    });

    connect(readyView_, &ReadyView::readPlanRequested, this, [this](const core::JsonObject& plan) {
        openReadyPlanReader(plan);
    });
    connect(readyView_, &ReadyView::exportPdfRequested, this, [this](const core::JsonObject& plan) {
        if (closing_ || !hasOpenProfile() || isBackgroundTaskRunning()) return;
        QString path = plan.value(QStringLiteral("dest")).toString() + QStringLiteral(".pdf");
        while (true) {
            path = QFileDialog::getSaveFileName(
                this, QStringLiteral("Экспорт в новый PDF"), path, QStringLiteral("PDF (*.pdf)"),
                nullptr, QFileDialog::DontConfirmOverwrite);
            if (path.isEmpty()) return;
            if (!path.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) {
                path += QStringLiteral(".pdf");
            }
            if (!QFileInfo::exists(path)) break;
            QMessageBox::warning(this, QStringLiteral("Экспорт в PDF"),
                                 QStringLiteral("Файл уже существует. Выберите другое имя."));
        }
        exportReadyPdf(plan, path);
    });
    connect(readyView_, &ReadyView::openPlanRequested, this, [this](const core::JsonObject& plan) {
        openReadyPlanFolder(plan);
    });
    connect(readyView_, &ReadyView::revealPlanRequested, this, [this](const core::JsonObject& plan) {
        revealPathInExplorer(core::planPublishedPath(plan));
    });
    connect(readyView_, &ReadyView::phoneReadRequested, this, [this](const core::JsonObject& plan) {
        openPhoneDialog(plan);
    });
    connect(readyView_, &ReadyView::editPlanRequested, this, [this](const core::JsonObject& plan) {
        editReadyPlan(plan);
    });
    connect(readyView_, &ReadyView::rollbackRequested, this, [this](const core::JsonObject& plan) {
        rollbackReadyPlan(plan);
    });
    connect(readyView_, &ReadyView::forgetRequested, this, [this](const core::JsonObject& plan) {
        forgetReadyPlan(plan);
    });
    connect(readyView_, &ReadyView::deletePlanRequested, this, [this](const core::JsonObject& plan) {
        deleteReadyPlan(plan);
    });
    connect(readyView_, &ReadyView::openRelationsRequested, this, [this](const core::JsonObject& plan) {
        openPlanInGraph(plan);
    });
    connect(readyView_, &ReadyView::cleanupBackupsRequested, this, [this]() {
        cleanupReadyBackups();
    });

    connect(libraryView_, &LibraryView::requestEditItem, this, [this](const core::Item& it) {
        editItem(it);
    });
    connect(libraryView_, &LibraryView::requestOpenReader, this, [this](const core::Item& it) {
        openReader(it);
    });
    connect(libraryView_, &LibraryView::requestToggleFavorite, this, [this](const QString& uid) {
        toggleFavorite(uid);
    });
    connect(libraryView_, &LibraryView::requestFindAuthorAndTags, this,
            [this](const std::vector<core::Item>&) {
                auto dlg = createAuthorSuggestionsDialog(this);
                if (dlg && dlg->exec() == QDialog::Accepted) {
                    applyAuthorSuggestions(dlg->selectedSuggestions());
                }
            });
    connect(libraryView_, &LibraryView::requestFindSimilarStyle, this, [this](const core::Item& it) {
        (void)openSimilarStyleDialog(it);
    });
    libraryView_->setSemanticSearchHook(
        [this](const core::SearchFilter& flt,
               const QMap<QString, core::WorkMeta>& meta,
               const QSet<QString>& ready,
               const QMap<QString, QString>& authorDisplay,
               const QMap<QString, QStringList>& authorAlts) -> std::optional<std::vector<core::Item>> {
            if (closing_ || !hasOpenProfile()) return std::nullopt;
            const QString profileDir = core::winParentPath(store_->path());
            const auto res = core::semanticSearchWorks(
                *store_,
                core::smartVisionModuleDir(profileDir),
                core::semanticIndexPathForProfile(profileDir),
                items_,
                flt,
                &meta,
                &ready,
                &authorDisplay,
                authorAlts.isEmpty() ? nullptr : &authorAlts,
                {},
                semanticEmbedHook_);
            if (!res.ok) return std::nullopt;
            return res.items();
        });
    connect(libraryView_, &LibraryView::requestShowRelations, this, [this](const core::Item& it) {
        openItemInGraph(it);
    });
    connect(libraryView_, &LibraryView::requestShowAuthorInGraph, this, [this](const QString& ak) {
        openAuthorInGraph(ak);
    });
    connect(libraryView_, &LibraryView::requestOpenVersionStack, this, [this](const QString& groupKey) {
        openVersionStackDialog(groupKey);
    });
    connect(libraryView_, &LibraryView::requestOpenOrderCenter, this, [this]() {
        openOrderCenterDialog();
    });
    connect(libraryView_, &LibraryView::requestVerifyLibraryChronology, this,
            [this](const std::vector<core::Item>& targets, const QString& label) {
                verifyLibraryChronology(targets, label, /*switchToChronoSort=*/true);
            });
    connect(libraryView_, &LibraryView::requestOpenChronologyCompare, this,
            [this](const std::vector<core::Item>& targets, const QString& label) {
                openChronologyCompareDialog(targets, label);
            });
    connect(libraryView_, &LibraryView::requestRevealItem, this, [this](const core::Item& it) {
        revealPathInExplorer(it.path);
    });
    connect(libraryView_, &LibraryView::requestRenameItem, this, [this](const core::Item& it) {
        const QString curName = core::winFileName(it.path);
        const QString stem = it.isArchive ? QFileInfo(curName).completeBaseName() : curName;
        bool ok = false;
        const QString newName = QInputDialog::getText(
            this, QStringLiteral("Переименовать на диске"),
            QStringLiteral("Новое имя (исходные данные и теги сохранятся):"),
            QLineEdit::Normal, stem, &ok);
        if (ok && !newName.trimmed().isEmpty()) {
            renameLibraryItem(it, newName.trimmed());
        }
    });
    connect(libraryView_, &LibraryView::requestDeleteItems, this, [this](const std::vector<core::Item>& sel) {
        deleteLibraryItems(sel);
    });
    connect(libraryView_, &LibraryView::requestMergeAuthors, this,
            [this](const QStringList& sourceKeys, const QString& preferredTargetKey) {
                auto dlg = createMergeAuthorsDialog(sourceKeys, preferredTargetKey, this);
                if (dlg && dlg->exec() == QDialog::Accepted && !dlg->targetName().isEmpty()) {
                    mergeAuthors(sourceKeys, dlg->targetName());
                }
            });
    connect(libraryView_, &LibraryView::requestFindDuplicateAuthors, this, [this]() {
        auto dlg = createDuplicateAuthorsDialog(this);
        if (dlg && dlg->exec() == QDialog::Accepted) {
            for (const auto& pair : dlg->selectedPairs()) {
                mergeAuthors({pair.keyA, pair.keyB}, pair.suggestedName);
            }
        }
    });
    connect(libraryView_, &LibraryView::requestUnmergeAuthor, this,
            [this](const QString& authorKey, const QString& displayName) {
                auto dlg = createUnmergeAuthorDialog(authorKey, displayName, this);
                if (dlg && dlg->exec() == QDialog::Accepted) {
                    const QStringList subs = dlg->selectedSubjects();
                    if (!subs.isEmpty()) {
                        unmergeAuthorAliases(subs);
                    }
                }
            });
    connect(libraryView_, &LibraryView::requestOpenAuthorSuggestions, this, [this]() {
        auto dlg = createAuthorSuggestionsDialog(this);
        if (dlg && dlg->exec() == QDialog::Accepted) {
            applyAuthorSuggestions(dlg->selectedSuggestions());
        }
    });
    connect(libraryView_, &LibraryView::requestReassignItemsAuthor, this,
            [this](const std::vector<core::Item>& targets, const QString& targetAuthorKey) {
                if (targets.empty()) return;
                if (!targetAuthorKey.isEmpty()) {
                    // Filter out items that already belong to targetAuthorKey (safe no-op on self-drop!)
                    std::vector<core::Item> toChange;
                    for (const core::Item& it : targets) {
                        if (core::canonicalAuthorKey(it.author) != targetAuthorKey) {
                            toChange.push_back(it);
                        }
                    }
                    if (toChange.empty()) {
                        return;
                    }
                    const QString disp = libraryView_->authorDisplayMap().value(targetAuthorKey, targetAuthorKey);
                    auto dlg = createReassignAuthorDialog(static_cast<int>(toChange.size()), disp, this);
                    if (dlg && dlg->exec() == QDialog::Accepted) {
                        assignAuthorToItems(toChange, dlg->chosenAuthor());
                    }
                    return;
                }
                auto dlg = createReassignAuthorDialog(
                    static_cast<int>(targets.size()), targets.front().author, this);
                if (dlg && dlg->exec() == QDialog::Accepted) {
                    assignAuthorToItems(targets, dlg->chosenAuthor());
                }
            });
    connect(libraryView_, &LibraryView::uiStateChanged, this, [this]() {
        persistLibraryUiState();
    });

    // Opt-in download status and the quiet undo notification bar.
    downloadStatus_ = makeButton({}, [this]() { showDownloads(); }, QStringLiteral("folder"),
                                 QStringLiteral("flat"), QStringLiteral("Показать список загрузок"), root);
    downloadStatus_->hide();
    rootLayout->addWidget(downloadStatus_);
    downloadTimer_ = new QTimer(this);
    downloadTimer_->setSingleShot(true);
    connect(downloadTimer_, &QTimer::timeout, this, &MainWindow::checkDownloads);

    toastBar_ = new ToastBar(root);
    rootLayout->addWidget(toastBar_);

    // --- Non-blocking Background Task Bar ---
    bgBar_ = new QFrame(root);
    bgBar_->setObjectName(QStringLiteral("bar"));
    auto* bgLayout = new QHBoxLayout(bgBar_);
    bgLayout->setContentsMargins(20, 7, 20, 7);
    bgLayout->setSpacing(10);
    bgStatusLabel_ = makeLabel({}, QStringLiteral("tiny"), false, bgBar_);
    bgStatusLabel_->setMinimumWidth(80);
    bgStatusLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    bgProgress_ = new QProgressBar(bgBar_);
    bgProgress_->setTextVisible(false);
    bgProgress_->setFixedWidth(180);
    bgStopBtn_ = makeButton(
        QStringLiteral("Остановить"),
        [this]() { cancelBackgroundTask(); },
        QStringLiteral("close"),
        QStringLiteral("mini"),
        {},
        bgBar_);
    bgLayout->addWidget(bgStatusLabel_, 1);
    bgLayout->addWidget(bgProgress_);
    bgLayout->addWidget(bgStopBtn_);
    bgBar_->hide();
    rootLayout->addWidget(bgBar_);

    bgHideTimer_ = new QTimer(this);
    bgHideTimer_->setSingleShot(true);
    connect(bgHideTimer_, &QTimer::timeout, this, [this]() {
        if (bgBar_) bgBar_->hide();
    });

    // --- Non-blocking Background Chronology Bar (separate from bgBar_ so builds/edits stay unblocked) ---
    chronoBar_ = new QFrame(root);
    chronoBar_->setObjectName(QStringLiteral("bar"));
    auto* chronoLayout = new QHBoxLayout(chronoBar_);
    chronoLayout->setContentsMargins(20, 6, 20, 6);
    chronoLayout->setSpacing(10);
    chronoStatusLabel_ = makeLabel({}, QStringLiteral("tiny"), false, chronoBar_);
    chronoStatusLabel_->setMinimumWidth(80);
    chronoStatusLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    chronoProgress_ = new QProgressBar(chronoBar_);
    chronoProgress_->setTextVisible(false);
    chronoProgress_->setFixedWidth(160);
    chronoStopBtn_ = makeButton(
        QStringLiteral("Остановить"),
        [this]() { cancelChronologyCheck(); },
        QStringLiteral("close"),
        QStringLiteral("mini"),
        {},
        chronoBar_);
    chronoLayout->addWidget(chronoStatusLabel_, 1);
    chronoLayout->addWidget(chronoProgress_);
    chronoLayout->addWidget(chronoStopBtn_);
    chronoBar_->hide();
    rootLayout->addWidget(chronoBar_);

    chronoHideTimer_ = new QTimer(this);
    chronoHideTimer_->setSingleShot(true);
    connect(chronoHideTimer_, &QTimer::timeout, this, [this]() {
        if (chronoBar_ && chronoWorker_ == nullptr) chronoBar_->hide();
    });

    autoChronoTimer_ = new QTimer(this);
    autoChronoTimer_->setSingleShot(true);
    connect(autoChronoTimer_, &QTimer::timeout, this, [this]() {
        startBackgroundChronologySweep(/*allowInHeadlessTest=*/false);
    });

    // --- Non-blocking Slim Rescan Progress Bar ---
    scanBar_ = new QFrame(root);
    scanBar_->setObjectName(QStringLiteral("bar"));
    auto* scanLayout = new QHBoxLayout(scanBar_);
    scanLayout->setContentsMargins(20, 7, 20, 7);
    scanLayout->setSpacing(10);
    scanStatusLabel_ = makeLabel({}, QStringLiteral("tiny"), false, scanBar_);
    scanStatusLabel_->setMinimumWidth(80);
    scanStatusLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    scanProgress_ = new QProgressBar(scanBar_);
    scanProgress_->setTextVisible(false);
    scanProgress_->setFixedWidth(220);
    scanCancelBtn_ = makeButton(
        QStringLiteral("Отменить"),
        [this]() { cancelScan(); },
        QStringLiteral("close"),
        QStringLiteral("mini"),
        {},
        scanBar_);
    scanLayout->addWidget(scanStatusLabel_, 1);
    scanLayout->addWidget(scanProgress_);
    scanLayout->addWidget(scanCancelBtn_);
    scanBar_->hide();
    rootLayout->addWidget(scanBar_);

    setCentralWidget(root);
    updateNavButtons();

    if (!homeDir_.isEmpty()) {
        openProfile(false);
    }
}

MainWindow::~MainWindow() {
    closing_ = true;
    ++profileGeneration_;
    stopAndDetachWorkers(true);
    if (store_) {
        store_->close();
        store_.reset();
    }
}

QWidget* MainWindow::buildWelcomePage() {
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(24, 24, 24, 24);

    auto* card = new QFrame(page);
    card->setObjectName(QStringLiteral("card"));
    card->setMaximumWidth(540);
    auto* cl = new QVBoxLayout(card);
    cl->setContentsMargins(36, 32, 36, 32);
    cl->setSpacing(14);

    auto* logo = makeLabel({}, {}, false, card);
    logo->setPixmap(appLogoIcon().pixmap(56, 56));
    cl->addWidget(logo);
    cl->addWidget(makeLabel(QStringLiteral("Соберите мангу в общий каталог"), QStringLiteral("headline"), true, card));
    cl->addWidget(makeLabel(
        QStringLiteral("Укажите папку, где лежат ваши разрозненные главы или архивы. "
                       "Программа покажет их с обложками, поможет сложить истории по порядку "
                       "и аккуратно пронумерует страницы 001… до конца. Оригиналы останутся на месте."),
        QStringLiteral("muted"), true, card));

    if (preview_) {
        cl->addWidget(makeLabel(
            QStringLiteral("Включён режим предпросмотра (--preview): публикация на диск отключена."),
            QStringLiteral("warning"), true, card));
    }

    auto* btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    btnRow->addWidget(makeButton(
        QStringLiteral("Попробовать демо"),
        [this]() { switchDemo(); },
        QStringLiteral("book"),
        QStringLiteral("primary"),
        QStringLiteral("Открыть изолированную демо-библиотеку"),
        card));
    btnRow->addWidget(makeButton(
        QStringLiteral("Настройки"),
        [this]() { openSettingsDialog(); },
        QStringLiteral("settings"),
        QStringLiteral("flat"),
        {},
        card));
    btnRow->addStretch(1);
    cl->addLayout(btnRow);

    layout->addWidget(card, 0, Qt::AlignCenter);
    return page;
}

QWidget* MainWindow::buildTabPlaceholder(const QString& title, const QString& subtitle) {
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->addWidget(makeLabel(title, QStringLiteral("headline"), false, page));
    layout->addWidget(makeLabel(subtitle, QStringLiteral("muted"), true, page));
    layout->addStretch(1);
    return page;
}

QString MainWindow::activeDbPath() const {
    return store_ ? store_->path() : QString();
}

QString MainWindow::logFilePath() const {
    if (homeDir_.isEmpty()) {
        return {};
    }
    return core::normalizeWinPath(
        QDir(QDir(homeDir_).filePath(QStringLiteral("logs")))
            .filePath(QString::fromUtf8(mma::diag::kFilename)));
}

int MainWindow::currentStackIndex() const noexcept {
    return stack_ ? stack_->currentIndex() : 0;
}

QPushButton* MainWindow::navButton(int tabIndex) const {
    if (tabIndex < 0 || tabIndex >= 4) {
        return nullptr;
    }
    return navButtons_[static_cast<std::size_t>(tabIndex)];
}

void MainWindow::updateNavButtons() {
    for (int i = 0; i < 4; ++i) {
        QPushButton* btn = navButtons_[static_cast<std::size_t>(i)];
        if (btn == nullptr) continue;
        btn->setProperty("active", i == activeTab_);
        if (btn->style() != nullptr) {
            btn->style()->unpolish(btn);
            btn->style()->polish(btn);
        }
    }
}

void MainWindow::updateConflictingCommands() {
    if (scanBtn_ != nullptr) {
        scanBtn_->setEnabled(!isScanRunning() && hasOpenProfile());
    }
}

void MainWindow::persistLibraryUiState() {
    if (closing_ || restoringState_ || !hasOpenProfile() || libraryView_ == nullptr) {
        return;
    }
    store_->set(QStringLiteral("library_ui_state"), core::JsonValue(libraryView_->uiState().toJson()));
}

void MainWindow::stopDownloadMonitor() {
    downloadTimer_->stop();
    delete downloadWatcher_;
    downloadWatcher_ = nullptr;
    if (downloadWorker_) {
        downloadWorker_->requestInterruption();
        downloadWorker_->wait();
        downloadWorker_->deleteLater();
        downloadWorker_ = nullptr;
    }
    downloadState_ = core::DownloadMonitor{};
    downloadReport_ = core::DownloadReport{};
    downloadStatus_->hide();
}

void MainWindow::startDownloadMonitor() {
    if (closing_ || !hasOpenProfile() || preview_ || demo_ || config_.harvesterRoots.isEmpty()) return;
    downloadStatus_->setText(QStringLiteral("Harvester  ·  Проверяем папки загрузок…"));
    downloadStatus_->show();
    downloadWatcher_ = new QFileSystemWatcher(this);
    connect(downloadWatcher_, &QFileSystemWatcher::directoryChanged, this, [this]() {
        // Coalesce bursts without continually postponing a check during a long download.
        if (!downloadTimer_->isActive() || downloadTimer_->remainingTime() > 1000) {
            downloadTimer_->start(1000);
        }
    });
    downloadTimer_->start(0);  // Catch up after a restart, even without a filesystem event.
}

void MainWindow::checkDownloads() {
    if (!downloadWatcher_ || closing_ || !hasOpenProfile()) return;
    if (downloadWorker_ || isScanRunning() || isBackgroundTaskRunning()) {
        downloadTimer_->start(1000);
        return;
    }
    struct Result {
        core::DownloadMonitor state;
        core::DownloadReport report;
        QStringList liveRoots;
    };
    auto work = [state = downloadState_, roots = config_.harvesterRoots](
                    core::Store& store, const ProgressFn&, const CheckCancelFn& check) mutable -> std::any {
        Result result;
        result.report = core::pollDownloads(state, store, roots, check);
        result.state = std::move(state);
        const QString inbox = store.getOr(QStringLiteral("harvester_inbox"), QString()).toString();
        if (!inbox.isEmpty()) roots.append(inbox);
        for (const auto& root : roots) {
            check();
            try {
                result.liveRoots.append(QDir::fromNativeSeparators(core::realDir(root)));
            } catch (const mma::diag::AppError&) {
                // Missing roots are picked up by the next periodic check.
            }
        }
        return result;
    };
    auto* task = new BackgroundTask(store_->path(), QStringLiteral("Загрузки Harvester"),
                                    mma::diag::newId(), profileGeneration_, std::move(work), this);
    downloadWorker_ = task;
    connect(task, &QThread::finished, this, [this, task]() {
        if (task != downloadWorker_) return;
        task->deleteLater();
        downloadWorker_ = nullptr;
        if (closing_ || task->profileGeneration() != profileGeneration_ || !downloadWatcher_) return;
        if (const auto* result = std::any_cast<Result>(&task->result())) {
            downloadState_ = result->state;
            downloadReport_ = result->report;
            const auto watched = downloadWatcher_->directories();
            for (const auto& root : watched) {
                if (!result->liveRoots.contains(root)) downloadWatcher_->removePath(root);
            }
            for (const auto& root : result->liveRoots) {
                if (!watched.contains(root)) downloadWatcher_->addPath(root);
            }
            if (downloadReport_.changed) refreshFromStore();
        } else if (task->hasError()) {
            downloadReport_ = core::DownloadReport{};
            downloadReport_.review.append(task->errorMessage());
        }
        QString status = QStringLiteral("Harvester  ·  Готово %1  ·  На проверке %2")
                             .arg(downloadReport_.ready.size()).arg(downloadReport_.review.size());
        if (downloadReport_.pending) status += QStringLiteral("  ·  Ждём завершения записи…");
        downloadStatus_->setText(status + QStringLiteral("  ·  Подробнее…"));
        // Watch notifications can be lost, particularly in subfolders or on a detached drive.
        if (!downloadTimer_->isActive()) downloadTimer_->start(downloadReport_.pending ? 1200 : 30000);
        emit downloadsChecked();
    });
    task->start();
}

void MainWindow::showDownloads() {
    if (!downloadWatcher_ || !hasOpenProfile()) return;
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Загрузки Harvester"));
    dialog.resize(720, 550);
    auto* layout = new QVBoxLayout(&dialog);
    auto* summary = makeLabel({}, QStringLiteral("muted"), true, &dialog);
    auto* list = new QListWidget(&dialog);
    layout->addWidget(summary);
    layout->addWidget(list);
    layout->addWidget(makeButton(QStringLiteral("Проверить снова"), [this]() {
        downloadTimer_->start(0);
    }, QStringLiteral("scan"), {}, {}, &dialog));
    auto fill = [this, summary, list]() {
        summary->setText(downloadReport_.pending
            ? QStringLiteral("Ждём, пока файлы перестанут меняться.")
            : QStringLiteral("Если загрузка осталась на проверке, убедитесь, что скачаны все страницы."));
        list->clear();
        for (const auto& entry : downloadReport_.review) list->addItem(QStringLiteral("На проверке  ·  ") + entry);
        QMap<QString, const core::Item*> byPath;
        for (const auto& item : items_) byPath.insert(core::winPathKey(item.path), &item);
        for (const auto& entry : downloadReport_.ready) {
            QStringList line{QStringLiteral("Готово")};
            if (const auto* item = byPath.value(core::winPathKey(entry))) {
                line.append(item->title);
                const QString id = item->xml.value(QStringLiteral("harvester_id")).toString();
                if (!id.isEmpty()) line.append(id);
                if (!item->translator.isEmpty()) line.append(item->translator);
            }
            list->addItem(line.join(QStringLiteral("  ·  ")) + QLatin1Char('\n') + entry);
        }
    };
    connect(this, &MainWindow::downloadsChecked, &dialog, fill);
    layout->addWidget(makeLabel(
        QStringLiteral("Если загрузчик умеет отправлять сигналы о завершении и проверять наличие глав, "
                       "выберите для обмена отдельную папку. Обычная проверка загрузок работает и без сигналов."),
        QStringLiteral("muted"), true, &dialog));
    auto* inboxLabel = makeLabel({}, {}, true, &dialog);
    inboxLabel->setTextFormat(Qt::PlainText);
    inboxLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(inboxLabel);
    auto* inboxRow = new QHBoxLayout();
    auto* chooseInbox = makeButton(QStringLiteral("Выбрать папку сигналов…"), {}, QStringLiteral("folder"), {}, {}, &dialog);
    auto* disableInbox = makeButton(QStringLiteral("Отключить сигналы"), {}, {}, {}, {}, &dialog);
    inboxRow->addWidget(chooseInbox);
    inboxRow->addWidget(disableInbox);
    inboxRow->addStretch();
    layout->addLayout(inboxRow);
    const QString inboxKey = QStringLiteral("harvester_inbox");
    auto showInbox = [inboxLabel, disableInbox](const QString& path) {
        inboxLabel->setText(path.isEmpty() ? QStringLiteral("Приём сигналов выключен")
                                          : QStringLiteral("Папка сигналов  ·  ") + path);
        disableInbox->setEnabled(!path.isEmpty());
    };
    auto saveInbox = [this, &dialog, inboxKey, showInbox, fill](const QString& path) {
        if (!downloadWatcher_ || !hasOpenProfile()) return;
        stopDownloadMonitor();
        try {
            store_->set(inboxKey, path);
            showInbox(path);
        } catch (const std::exception& ex) {
            QMessageBox::warning(&dialog, QStringLiteral("Настройка сигналов"), QString::fromUtf8(ex.what()));
        }
        startDownloadMonitor();
        fill();
    };
    connect(chooseInbox, &QPushButton::clicked, &dialog, [this, &dialog, saveInbox]() {
        const QString path = QFileDialog::getExistingDirectory(&dialog, QStringLiteral("Папка сигналов Harvester"),
                                                               {}, QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
        if (path.isEmpty() || !hasOpenProfile()) return;
        try {
            const QString dir = core::realDir(path);
            QStringList reserved = config_.sources + config_.harvesterRoots;
            reserved.append(core::winParentPath(store_->path()));
            if (!config_.target.isEmpty()) reserved.append(config_.target);
            for (const auto& root : reserved) {
                if (core::isRelativeTo(dir, root) || core::isRelativeTo(root, dir)) {
                    QMessageBox::warning(&dialog, QStringLiteral("Папка сигналов"),
                        QStringLiteral("Выберите отдельную папку. Она не должна пересекаться с загрузками, "
                                       "библиотекой, каталогом или папкой настроек."));
                    return;
                }
            }
            saveInbox(dir);
        } catch (const std::exception& ex) {
            QMessageBox::warning(&dialog, QStringLiteral("Папка сигналов"), QString::fromUtf8(ex.what()));
        }
    });
    connect(disableInbox, &QPushButton::clicked, &dialog, [saveInbox]() { saveInbox({}); });
    showInbox(store_->getOr(inboxKey, QString()).toString());
    fill();
    dialog.exec();
}

void MainWindow::stopAndDetachWorkers(bool waitForExit) {
    stopDownloadMonitor();
    auto retire = [&](BackgroundTask*& slot) {
        if (slot == nullptr) return;
        BackgroundTask* t = slot;
        slot = nullptr;
        t->requestInterruption();
        if (waitForExit) {
            if (t->isRunning()) {
                t->wait(5000);
            }
            delete t;
        } else {
            retiringWorkers_.push_back(t);
            connect(t, &QThread::finished, this, [this, t]() {
                auto it = std::find(retiringWorkers_.begin(), retiringWorkers_.end(), t);
                if (it != retiringWorkers_.end()) {
                    retiringWorkers_.erase(it);
                }
                t->deleteLater();
            });
        }
    };

    if (autoChronoTimer_) autoChronoTimer_->stop();
    if (chronoHideTimer_) chronoHideTimer_->stop();

    retire(scanWorker_);
    retire(bgWorker_);
    retire(chronoWorker_);

    if (waitForExit) {
        for (BackgroundTask* t : retiringWorkers_) {
            t->requestInterruption();
            if (t->isRunning()) {
                t->wait(5000);
            }
            delete t;
        }
        retiringWorkers_.clear();
    }

    if (scanBar_) scanBar_->hide();
    if (bgBar_) bgBar_->hide();
    if (bgHideTimer_) bgHideTimer_->stop();
    if (chronoBar_) chronoBar_->hide();
    updateConflictingCommands();
}

void MainWindow::switchTab(int tabIndex) {
    if (tabIndex < 0 || tabIndex >= 4) {
        return;
    }
    activeTab_ = tabIndex;
    const bool hasContent = !config_.sources.isEmpty() || downloadWatcher_ || !items_.empty() || demo_ ||
                            (builderView_ != nullptr && !builderView_->queuedItems().empty());
    if (stack_ != nullptr) {
        stack_->setCurrentIndex(hasContent ? (tabIndex + 1) : 0);
    }
    updateNavButtons();
}

void MainWindow::refreshFromStore() {
    if (closing_ || !hasOpenProfile()) {
        return;
    }
    decisions_ = store_->decisions();
    workMeta_ = store_->allWorkMeta();
    chronologyState_ = core::loadChronologyState(*store_);
    readingStates_ = core::loadAllReadingStates(*store_);
    items_ = core::applyEffectiveItems(store_->items(), decisions_);

    QSet<QString> readyUids;
    const auto activePlans = store_->active();
    for (auto it = activePlans.constBegin(); it != activePlans.constEnd(); ++it) {
        if (const auto* ids = it.value().find(QStringLiteral("item_uids")); ids && ids->isArray()) {
            for (const auto& el : ids->asArray()) {
                readyUids.insert(el.toString());
            }
        }
    }

    series_ = core::groupSeries(items_, decisions_, &activePlans);

    orderCenterSummary_ = buildOrderCenterSummary(items_, decisions_, workMeta_, store_.get());

    const QMap<QString, QStringList> altNames =
        core::buildAuthorAlternateNamesMap(decisions_, &items_, &workMeta_);
    if (libraryView_ != nullptr) {
        QSet<QString> exactCopyUids;
        for (const auto& grp : orderCenterSummary_.exactCopies.groups) {
            for (const auto& entry : grp.entries) {
                exactCopyUids.insert(entry.uid);
            }
        }
        restoringState_ = true;
        libraryView_->setData(items_, readyUids, workMeta_, altNames, readingStates_, decisions_);
        libraryView_->setChronologyState(chronologyState_);
        libraryView_->setSmartShelfContext(series_, exactCopyUids);
        libraryView_->setOrderCenterCount(orderCenterSummary_.totalCount());
        restoringState_ = false;
    }
    if (graphView_ != nullptr) {
        graphView_->setData(items_, series_, store_->listEdges(), store_->listMissingNodes(),
                            static_cast<int>(store_->listProposals().size()));
    }
    if (builderView_ != nullptr) {
        restoringState_ = true;
        builderView_->setContext(items_, series_, config_, store_.get(), decisions_, &workMeta_);
        restoringState_ = false;
    }
    if (readyView_ != nullptr) {
        const auto activeMap = store_->active();
        std::vector<core::JsonObject> readyPlans;
        readyPlans.reserve(static_cast<std::size_t>(activeMap.size()));
        for (auto it = activeMap.constBegin(); it != activeMap.constEnd(); ++it) {
            readyPlans.push_back(it.value());
        }
        readyView_->setPlans(readyPlans);
        readyView_->setReadingStates(readingStates_);
        readyView_->setBackupSummary(core::listBackups(config_.target, store_.get()));
        if (QPushButton* readyBtn = navButton(3); readyBtn != nullptr) {
            readyBtn->setText(readyPlans.empty()
                                  ? QStringLiteral("Готовые")
                                  : QStringLiteral("Готовые · %1").arg(readyPlans.size()));
        }
    }
    emit indexUpdated();
    emit phoneAccessPolicyChanged();
}

void MainWindow::refreshReadingStates() {
    if (closing_ || !hasOpenProfile()) {
        return;
    }
    readingStates_ = core::loadAllReadingStates(*store_);
    if (readyView_ != nullptr) {
        readyView_->setReadingStates(readingStates_);
    }
}

void MainWindow::openProfile(bool demo) {
    if (closing_) {
        return;
    }

    ++profileGeneration_;
    emit phoneAccessPolicyChanged();
    stopAndDetachWorkers(true);
    if (toastBar_) {
        toastBar_->dismiss();
    }

    if (homeDir_.isEmpty()) {
        demo_ = demo;
        if (demoBadge_) demoBadge_->setVisible(demo_);
        switchTab(activeTab_);
        updateConflictingCommands();
        return;
    }

    if (store_) {
        store_->close();
        store_.reset();
    }

    demo_ = demo;
    const QString normHome = core::normalizeWinPath(homeDir_);
    const QString dbDir =
        demo_ ? core::normalizeWinPath(QDir(normHome).filePath(QStringLiteral("demo/config"))) : normHome;
    QDir().mkpath(dbDir);

    const QString dbPath = core::normalizeWinPath(QDir(dbDir).filePath(QStringLiteral("manga_manager_ai.db")));
    mma::diag::info(QStringLiteral("Открытие профиля | demo=%1")
                        .arg(demo_ ? QStringLiteral("true") : QStringLiteral("false")));

    store_ = std::make_unique<core::Store>(dbPath);
    lastRecoveryMessages_.clear();
    if (!preview_) {
        lastRecoveryMessages_ = core::recoverJobs(*store_);
    }
    const auto savedCfg = store_->get(QStringLiteral("config"));
    config_ = savedCfg.has_value() ? AppConfig::fromJson(*savedCfg) : AppConfig{};

    if (demo_ && config_.sources.isEmpty()) {
        const QString demoRoot = core::normalizeWinPath(QDir(normHome).filePath(QStringLiteral("demo")));
        const core::DemoConfig dc = core::createDemoLibrary(demoRoot);
        config_.sources = dc.sources;
        config_.target = dc.target;
        config_.archive = dc.archive;
        store_->set(QStringLiteral("config"), core::JsonValue(config_.toJson()));
    }

    if (demoBadge_) {
        demoBadge_->setVisible(demo_);
    }

    items_.clear();
    series_.clear();
    decisions_.clear();
    workMeta_.clear();
    chronologyState_ = core::ChronologyState{};
    readingStates_.clear();
    orderCenterSummary_ = OrderCenterSummary{};
    if (graphView_ != nullptr) {
        graphView_->setData(items_, series_, store_->listEdges(), store_->listMissingNodes(),
                            static_cast<int>(store_->listProposals().size()));
    }
    if (builderView_ != nullptr) {
        restoringState_ = true;
        builderView_->clearQueue();
        restoringState_ = false;
    }
    refreshFromStore();

    startDownloadMonitor();
    // Restore persisted Library selection & filters cleanly after loading items
    if (libraryView_ != nullptr) {
        const auto savedUi = store_->get(QStringLiteral("library_ui_state"));
        restoringState_ = true;
        if (savedUi.has_value()) {
            libraryView_->restoreUiState(LibraryUiState::fromJson(*savedUi));
        } else {
            libraryView_->resetFilters();
        }
        restoringState_ = false;
    }

    switchTab(activeTab_);
    updateConflictingCommands();
    scheduleAutoChronologyCheck();
}

void MainWindow::switchDemo() {
    openProfile(!demo_);
}

void MainWindow::applyConfig(const AppConfig& newConfig, bool rescanIfSourcesChanged) {
    if (closing_ || !hasOpenProfile()) {
        return;
    }
    const bool sourcesChanged = (newConfig.sources != config_.sources);
    const bool downloadsChanged = (newConfig.harvesterRoots != config_.harvesterRoots);
    if (downloadsChanged) stopDownloadMonitor();
    config_ = newConfig;
    store_->set(QStringLiteral("config"), core::JsonValue(config_.toJson()));
    emit phoneAccessPolicyChanged();
    if (downloadsChanged) startDownloadMonitor();
    if (effectiveOfflineOnly() || !config_.autoCheckChronology) {
        if (autoChronoTimer_) autoChronoTimer_->stop();
        cancelChronologyCheck();
    } else {
        scheduleAutoChronologyCheck();
    }
    switchTab(activeTab_);
    if (rescanIfSourcesChanged && sourcesChanged && !config_.sources.isEmpty()) {
        startScan();
    }
}

bool MainWindow::startScan(const std::function<void(const CheckCancelFn&)>& testHook) {
    if (closing_ || !hasOpenProfile() || isScanRunning()) {
        return false;
    }
    if (downloadWatcher_) downloadTimer_->start(0);
    if (config_.sources.isEmpty()) return downloadWatcher_ != nullptr;

    lastWorkerError_.clear();
    const QString dbPath = store_->path();
    const QStringList sources = config_.sources;
    const QString target = config_.target;
    const QString appDir = core::winParentPath(dbPath);
    const quint64 gen = profileGeneration_;

    auto work = [sources, target, appDir, testHook](
                    core::Store& workerStore,
                    const ProgressFn& progress,
                    const CheckCancelFn& check) -> std::any {
        if (testHook) {
            testHook(check);
        }
        check();
        core::ScanOptions opts;
        opts.target = target;
        opts.appDir = appDir;
        opts.previous = workerStore.items();
        opts.fast = true;
        opts.progress = progress;
        opts.check = check;
        core::ScanReport rep = core::scanLibrary(sources, opts);
        check();
        workerStore.saveScan(rep, check);
        return rep;
    };

    scanStatusLabel_->setText(QStringLiteral("Обновление библиотеки…"));
    scanProgress_->setRange(0, 0);
    scanCancelBtn_->setEnabled(true);
    scanBar_->show();

    auto* task = new BackgroundTask(
        dbPath, QStringLiteral("Обновление библиотеки"), mma::diag::newId(), gen, std::move(work), this);
    scanWorker_ = task;
    updateConflictingCommands();

    connect(task, &BackgroundTask::statusChanged, this, [this, task](int cur, int total, const QString& msg) {
        if (closing_ || scanWorker_ != task || task->profileGeneration() != profileGeneration_) {
            return;
        }
        scanProgress_->setRange(0, std::max(0, total));
        scanProgress_->setValue(cur);
        if (!msg.isEmpty()) {
            scanStatusLabel_->setText(msg);
        }
    });
    connect(task, &QThread::finished, this, [this, task]() { onScanFinished(task); });
    task->start();
    return true;
}

void MainWindow::cancelScan() {
    if (scanWorker_ != nullptr) {
        scanCancelBtn_->setEnabled(false);
        scanStatusLabel_->setText(QStringLiteral("Отмена обновления…"));
        scanWorker_->requestInterruption();
    }
}

void MainWindow::onScanFinished(BackgroundTask* task) {
    if (task == nullptr) {
        return;
    }
    const bool isCurrent = (!closing_ && scanWorker_ == task &&
                            task->profileGeneration() == profileGeneration_ && hasOpenProfile());
    if (scanWorker_ == task) {
        scanWorker_ = nullptr;
    }

    if (isCurrent) {
        scanBar_->hide();
        updateConflictingCommands();

        if (task->wasCancelled()) {
            mma::diag::info(QStringLiteral("Обновление библиотеки отменено; предыдущий индекс сохранён"));
        } else if (task->hasError()) {
            lastWorkerError_ = task->errorMessage();
            emit workerErrorOccurred(lastWorkerError_);
        } else {
            refreshFromStore();
            switchTab(activeTab_);
            scheduleAutoChronologyCheck();
        }
    }

    task->deleteLater();
}

bool MainWindow::runBackgroundTask(const QString& title,
                                   TaskWorkFn work,
                                   const std::function<void(const std::any&)>& onSuccess,
                                   const QString& doneLabel) {
    if (closing_ || !hasOpenProfile() || isBackgroundTaskRunning()) {
        return false;
    }

    lastWorkerError_.clear();
    bgHideTimer_->stop();
    bgStatusLabel_->setText(title);
    bgProgress_->setRange(0, 0);
    bgStopBtn_->setEnabled(true);
    bgBar_->show();

    auto* task = new BackgroundTask(
        store_->path(), title, mma::diag::newId(), profileGeneration_, std::move(work), this);
    bgWorker_ = task;

    connect(task, &BackgroundTask::statusChanged, this, [this, task](int cur, int total, const QString& msg) {
        if (closing_ || bgWorker_ != task || task->profileGeneration() != profileGeneration_) {
            return;
        }
        bgProgress_->setRange(0, std::max(0, total));
        bgProgress_->setValue(cur);
        if (!msg.isEmpty()) {
            bgStatusLabel_->setText(msg);
        }
    });
    connect(task, &QThread::finished, this, [this, task, onSuccess, doneLabel]() {
        onBackgroundFinished(task, onSuccess, doneLabel);
    });
    task->start();
    return true;
}

void MainWindow::cancelBackgroundTask() {
    if (bgWorker_ != nullptr) {
        bgStopBtn_->setEnabled(false);
        bgStatusLabel_->setText(QStringLiteral("Остановка фоновой задачи…"));
        bgWorker_->requestInterruption();
    }
}

void MainWindow::onBackgroundFinished(BackgroundTask* task,
                                      const std::function<void(const std::any&)>& onSuccess,
                                      const QString& doneLabel) {
    if (task == nullptr) {
        return;
    }
    const bool isCurrent = (!closing_ && bgWorker_ == task &&
                            task->profileGeneration() == profileGeneration_ && hasOpenProfile());
    if (bgWorker_ == task) {
        bgWorker_ = nullptr;
    }

    if (isCurrent) {
        if (task->wasCancelled()) {
            bgStatusLabel_->setText(QStringLiteral("Фоновая задача остановлена"));
            bgHideTimer_->start(2500);
        } else if (task->hasError()) {
            lastWorkerError_ = task->errorMessage();
            bgStatusLabel_->setText(QStringLiteral("Ошибка: %1").arg(lastWorkerError_));
            bgHideTimer_->start(4000);
            emit workerErrorOccurred(lastWorkerError_);
        } else {
            refreshFromStore();
            if (onSuccess) {
                onSuccess(task->result());
            }
            bgStatusLabel_->setText(doneLabel.isEmpty() ? QStringLiteral("Готово") : doneLabel);
            bgProgress_->setRange(0, 1);
            bgProgress_->setValue(1);
            bgHideTimer_->start(3000);
        }
    }

    task->deleteLater();
}

bool MainWindow::waitForTasks(int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while ((isScanRunning() || isBackgroundTaskRunning() || isChronologyCheckRunning() || !retiringWorkers_.empty()) &&
           timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return !isScanRunning() && !isBackgroundTaskRunning() && !isChronologyCheckRunning() && retiringWorkers_.empty();
}

void MainWindow::showUndoToast(const QString& message, std::function<void()> undoCallback, int autoHideMs) {
    if (closing_ || toastBar_ == nullptr) {
        return;
    }
    toastBar_->showMessage(message, std::move(undoCallback), autoHideMs);
}

std::unique_ptr<SettingsDialog> MainWindow::createSettingsDialog(QWidget* parent) {
    const QString profileDir = hasOpenProfile() ? core::winParentPath(store_->path()) : homeDir_;
    return std::make_unique<SettingsDialog>(
        config_, profileDir, logFilePath(), demo_, preview_,
        [this]() { openLogViewerDialog(); },
        parent ? parent : this,
        store_.get());
}

void MainWindow::openSettingsDialog() {
    auto dlg = createSettingsDialog(this);
    if (dlg->exec() != QDialog::Accepted) {
        return;
    }
    const SettingsOutcome& res = dlg->outcome();
    mma::diag::detailed(res.detailedLog);
    if (res.toggleDemo) {
        switchDemo();
        return;
    }
    if (res.hasAiSettings && hasOpenProfile()) {
        store_->set(QStringLiteral("ai_assistant"), core::JsonValue(res.aiSettings));
    }
    applyConfig(res.config, true);
}

std::unique_ptr<EditItemDialog> MainWindow::createEditItemDialog(const core::Item& item, QWidget* parent) {
    const QStringList authors = libraryView_ ? libraryView_->knownAuthors() : QStringList{};
    const QStringList tags = libraryView_ ? libraryView_->knownTags() : QStringList{};
    return std::make_unique<EditItemDialog>(item, store_.get(), parent ? parent : this, authors, tags);
}

bool MainWindow::editItem(const core::Item& item) {
    if (closing_ || !hasOpenProfile()) {
        return false;
    }
    const auto prevEditIt = decisions_.constFind({QStringLiteral("edit"), item.uid});
    const std::optional<core::JsonValue> prevEdit =
        (prevEditIt != decisions_.constEnd()) ? std::optional<core::JsonValue>(prevEditIt.value()) : std::nullopt;
    const std::optional<core::WorkMeta> prevMeta = store_->getWorkMeta(item.uid);

    auto dlg = createEditItemDialog(item, this);
    if (dlg->exec() != QDialog::Accepted || !dlg->outcome().saved) {
        return false;
    }

    refreshFromStore();
    const QString uid = item.uid;
    showUndoToast(
        QStringLiteral("Данные «%1» сохранены").arg(dlg->outcome().title),
        [this, uid, prevEdit, prevMeta]() {
            if (!hasOpenProfile()) return;
            store_->decide(QStringLiteral("edit"), uid, prevEdit);
            core::WorkMetaPatch restore;
            restore.titleJp = prevMeta ? prevMeta->titleJp : QString();
            restore.releaseDate = prevMeta ? prevMeta->releaseDate : QString();
            restore.sourceUrl = prevMeta ? prevMeta->sourceUrl : QString();
            restore.note = prevMeta ? prevMeta->note : QString();
            restore.tags = prevMeta ? prevMeta->tags : QString();
            store_->saveWorkMeta(uid, restore);
            refreshFromStore();
        });
    return true;
}

std::unique_ptr<LogViewerDialog> MainWindow::createLogViewerDialog(QWidget* parent) {
    return std::make_unique<LogViewerDialog>(
        logFilePath(), std::function<void(const QString&)>{}, parent ? parent : this);
}

void MainWindow::openLogViewerDialog() {
    auto dlg = createLogViewerDialog(this);
    dlg->exec();
}

std::unique_ptr<PageViewer> MainWindow::createPageViewer(const core::Item& item, int startIndex, QWidget* parent) {
    auto pv = std::make_unique<PageViewer>(item, store_.get(), startIndex, parent ? parent : this);
    pv->setNextChapter(core::findNextChapter(item, items_, decisions_, series_));
    auto* menu = pv->viewMenuButton()->menu();
    menu->addSeparator();
    menu->addAction(QStringLiteral("Передать на перевод"), this, [this, item, viewer = pv.get()]() {
        showMikoDialog(*this, item, viewer);
    });
    connect(pv.get(), &PageViewer::readingStateChanged, this, [this](const QString&) {
        if (!closing_ && hasOpenProfile()) {
            refreshFromStore();
        }
    });
    return pv;
}

void MainWindow::openReader(const core::Item& item, int startIndex) {
    core::Item current = item;
    int idx = startIndex;
    while (!closing_) {
        auto pv = createPageViewer(current, idx, this);
        pv->exec();
        const auto nextOpt = pv->pendingNextChapter();
        if (!nextOpt.has_value()) {
            break;
        }
        current = *nextOpt;
        idx = -1;
    }
}

bool MainWindow::toggleFavorite(const QString& uid) {
    if (closing_ || !hasOpenProfile() || uid.isEmpty()) {
        return false;
    }
    const bool fav = core::toggleFavorite(*store_, uid);
    refreshFromStore();
    return fav;
}

void MainWindow::pinVersionInStack(const QString& groupKey, const QString& editionUid) {
    const QString gk = groupKey;
    const QString uid = editionUid;
    if (closing_ || !hasOpenProfile() || gk.isEmpty() || uid.isEmpty()) {
        return;
    }
    const auto prevIt = decisions_.constFind({QStringLiteral("pin_version"), gk});
    const std::optional<core::JsonValue> prevVal =
        (prevIt != decisions_.constEnd()) ? std::optional<core::JsonValue>(prevIt.value()) : std::nullopt;

    store_->decide(QStringLiteral("pin_version"), gk, core::JsonValue(uid));
    refreshFromStore();
    showUndoToast(
        QStringLiteral("Издание закреплено как лучшая версия"),
        [this, gk, prevVal]() {
            if (!hasOpenProfile()) return;
            store_->decide(QStringLiteral("pin_version"), gk, prevVal);
            refreshFromStore();
        });
}

void MainWindow::splitVersionStack(const QString& groupKey) {
    const QString gk = groupKey;
    if (closing_ || !hasOpenProfile() || gk.isEmpty()) {
        return;
    }
    const auto prevIt = decisions_.constFind({QStringLiteral("split_stack"), gk});
    const std::optional<core::JsonValue> prevVal =
        (prevIt != decisions_.constEnd()) ? std::optional<core::JsonValue>(prevIt.value()) : std::nullopt;

    store_->decide(QStringLiteral("split_stack"), gk, core::JsonValue(true));
    refreshFromStore();
    showUndoToast(
        QStringLiteral("Группа версий разделена"),
        [this, gk, prevVal]() {
            if (!hasOpenProfile()) return;
            store_->decide(QStringLiteral("split_stack"), gk, prevVal);
            refreshFromStore();
        });
}

std::unique_ptr<VersionStackDialog> MainWindow::createVersionStackDialog(const QString& groupKey, QWidget* parent) {
    if (libraryView_ == nullptr) return nullptr;
    const auto groupOpt = libraryView_->findVersionStack(groupKey);
    if (!groupOpt.has_value()) return nullptr;
    return std::make_unique<VersionStackDialog>(*groupOpt, parent ? parent : this);
}

void MainWindow::openVersionStackDialog(const QString& groupKey) {
    const QString gk = groupKey;
    auto dlg = createVersionStackDialog(gk, this);
    if (!dlg || dlg->exec() != QDialog::Accepted) {
        return;
    }
    switch (dlg->chosenAction()) {
        case VersionStackDialog::Action::OpenEdition:
            if (dlg->chosenEdition().has_value()) {
                openReader(*dlg->chosenEdition());
            }
            break;
        case VersionStackDialog::Action::PinEdition:
            if (dlg->chosenEdition().has_value()) {
                pinVersionInStack(gk, dlg->chosenEdition()->uid);
            }
            break;
        case VersionStackDialog::Action::ExpandInGrid:
            if (libraryView_ != nullptr) {
                libraryView_->expandVersionStack(gk);
            }
            break;
        case VersionStackDialog::Action::SplitGroup:
            splitVersionStack(gk);
            break;
        case VersionStackDialog::Action::None:
            break;
    }
}

std::unique_ptr<OrderCenterDialog> MainWindow::createOrderCenterDialog(QWidget* parent) {
    return std::make_unique<OrderCenterDialog>(orderCenterSummary_, parent ? parent : this);
}

bool MainWindow::openOrderCenterDialog() {
    if (closing_ || !hasOpenProfile()) {
        return false;
    }
    auto dlg = createOrderCenterDialog(this);
    if (!dlg || dlg->exec() != QDialog::Accepted) {
        return false;
    }
    if (!dlg->requestedLibraryFilter().isEmpty() && libraryView_ != nullptr) {
        const int idx = libraryView_->statusCombo()->findData(dlg->requestedLibraryFilter());
        if (idx >= 0) {
            libraryView_->statusCombo()->setCurrentIndex(idx);
        }
        switchTab(0);
        return true;
    }
    if (!dlg->requestedVersionStackKey().isEmpty()) {
        openVersionStackDialog(dlg->requestedVersionStackKey());
        return true;
    }
    if (dlg->requestedWdTagger()) {
        return openWdTaggerDialog(orderCenterSummary_.untaggedItems);
    }
    if (const auto cleanupReq = dlg->requestedCopyCleanup(); cleanupReq.has_value()) {
        return trashVerifiedExactCopies(*cleanupReq).has_value();
    }
    if (dlg->wasApplied()) {
        return applyOrderCenterPlan(dlg->currentPlan()) > 0;
    }
    return false;
}

bool MainWindow::openWdTaggerDialog(const std::vector<core::Item>& items, core::WdInferPageFn inferFn) {
    if (closing_ || !hasOpenProfile() || items.empty()) {
        return false;
    }
    const QString profileDir = core::winParentPath(store_->path());
    const QString modDir = core::smartVisionModuleDir(profileDir);
    WdTaggerDialog dlg(*store_, modDir, items, std::move(inferFn), this);
    (void)dlg.runSuggestions();
    dlg.exec();
    if (dlg.hadChanges()) {
        refreshFromStore();
        return true;
    }
    return false;
}

bool MainWindow::openSimilarStyleDialog(const core::Item& queryItem, core::SiglipEmbedPageFn embedFn) {
    if (closing_ || !hasOpenProfile() || queryItem.offline || queryItem.pages.empty()) {
        return false;
    }
    const QString profileDir = core::winParentPath(store_->path());
    const QString modDir = core::smartVisionModuleDir(profileDir);
    StyleSearchDialog dlg(*store_, modDir, queryItem, items_, std::move(embedFn), this);
    (void)dlg.runSearch();
    if (dlg.exec() == QDialog::Accepted && dlg.selectedItemToOpen().has_value()) {
        openReader(*dlg.selectedItemToOpen());
        return true;
    }
    return false;
}

core::SemanticIndexStats MainWindow::buildSemanticIndex(bool forceRebuild, core::TextEmbedFn embedFn) {
    if (closing_ || !hasOpenProfile()) {
        core::SemanticIndexStats st;
        st.error = QStringLiteral("Профиль не открыт.");
        return st;
    }
    const QString profileDir = core::winParentPath(store_->path());
    const auto allMeta = store_->allWorkMeta();
    const auto authorAlts = core::buildAuthorAlternateNamesMap(store_->decisions(), &items_, &allMeta);
    const core::TextEmbedFn fn = embedFn ? std::move(embedFn) : semanticEmbedHook_;
    return core::buildOrUpdateSemanticIndex(
        *store_,
        core::smartVisionModuleDir(profileDir),
        core::semanticIndexPathForProfile(profileDir),
        items_,
        allMeta,
        authorAlts.isEmpty() ? nullptr : &authorAlts,
        forceRebuild,
        {},
        fn);
}

bool MainWindow::deleteSemanticIndex(QString* errorOut) {
    if (closing_ || !hasOpenProfile()) {
        if (errorOut) *errorOut = QStringLiteral("Профиль не открыт.");
        return false;
    }
    const QString profileDir = core::winParentPath(store_->path());
    return core::deleteSemanticIndex(core::semanticIndexPathForProfile(profileDir), errorOut);
}

std::optional<core::DuplicateCleanupOutcome> MainWindow::trashVerifiedExactCopies(
    const core::DuplicateCleanupRequest& request,
    QString* errorOut) {
    if (closing_ || !hasOpenProfile()) {
        if (errorOut) *errorOut = QStringLiteral("Профиль не открыт.");
        return std::nullopt;
    }
    try {
        const core::DuplicateCleanupOutcome out = core::executeDuplicateCleanupToTrash(
            *store_, request, allowedManagedRoots(), recycleHook_);
        if (builderView_ != nullptr && !out.trashedUids.isEmpty()) {
            const QSet<QString> uidSet(out.trashedUids.begin(), out.trashedUids.end());
            builderView_->removeUids(uidSet);
        }
        refreshFromStore();
        if (toastBar_ && out.executed) {
            toastBar_->showMessage(
                QStringLiteral("Перемещено копий в Корзину: %1 (освободится %2)")
                    .arg(out.trashedPaths.size())
                    .arg(core::humanSize(out.freedBytes)),
                {}, 6000);
        }
        return out;
    } catch (const std::exception& exc) {
        const QString msg = QString::fromUtf8(exc.what());
        if (errorOut) *errorOut = msg;
        lastWorkerError_ = msg;
        emit workerErrorOccurred(msg);
        return std::nullopt;
    }
}

int MainWindow::applyOrderCenterPlan(const OrderCenterPlan& plan) {
    if (closing_ || !hasOpenProfile() || plan.actionableCount() == 0) {
        return 0;
    }

    // Snapshot decisions before batch apply so one click on Undo restores EVERY applied fix atomically!
    const core::DecisionsMap before = store_->decisions();
    const std::vector<core::Item> raw = store_->items();

    int appliedCount = 0;
    for (const auto& dup : plan.mergesToApply) {
        core::mergeAuthorsInStore(*store_, raw, store_->decisions(), {dup.keyA, dup.keyB}, dup.suggestedName);
        ++appliedCount;
    }
    for (const auto& jp : plan.jpMergesToApply) {
        core::confirmJpLatinAuthorPair(*store_, raw, store_->decisions(), jp, jp.suggestedTarget);
        ++appliedCount;
    }
    for (const auto& s : plan.suggestionsToApply) {
        const QString cleanAuth = core::cleanAuthorName(s.authorName);
        core::JsonObject fields;
        fields.insert(QStringLiteral("title"), core::JsonValue(s.item.title));
        fields.insert(QStringLiteral("author"), core::JsonValue(cleanAuth));
        fields.insert(QStringLiteral("number"), core::JsonValue(s.item.number));
        fields.insert(QStringLiteral("volume"), core::JsonValue(s.item.volume));
        fields.insert(QStringLiteral("lang"), core::JsonValue(s.item.lang));
        fields.insert(QStringLiteral("translator"), core::JsonValue(s.item.translator));
        fields.insert(QStringLiteral("marker"), core::JsonValue(s.item.marker));
        core::JsonObject editVal;
        editVal.insert(QStringLiteral("digest"), core::JsonValue(s.item.digest));
        editVal.insert(QStringLiteral("fields"), core::JsonValue(std::move(fields)));
        store_->decide(QStringLiteral("edit"), s.item.uid, core::JsonValue(std::move(editVal)), s.item.path);
        ++appliedCount;
    }

    const core::DecisionsMap after = store_->decisions();
    struct DecisionDelta {
        QString kind;
        QString subject;
        std::optional<core::JsonValue> prevValue;
    };
    std::vector<DecisionDelta> deltas;
    for (auto it = after.constBegin(); it != after.constEnd(); ++it) {
        const auto prevIt = before.constFind(it.key());
        if (prevIt == before.constEnd()) {
            deltas.push_back(DecisionDelta{it.key().first, it.key().second, std::nullopt});
        } else if (!(prevIt.value() == it.value())) {
            deltas.push_back(DecisionDelta{it.key().first, it.key().second, prevIt.value()});
        }
    }

    refreshFromStore();
    if (!deltas.empty()) {
        showUndoToast(
            QStringLiteral("Применено правок из Центра порядка: %1").arg(appliedCount),
            [this, deltas]() {
                if (!hasOpenProfile()) return;
                for (const auto& d : deltas) {
                    store_->decide(d.kind, d.subject, d.prevValue);
                }
                refreshFromStore();
            });
    }
    return appliedCount;
}

core::MergeAuthorsResult MainWindow::mergeAuthors(const QStringList& sourceKeys, const QString& targetName) {
    const QStringList srcCopy = sourceKeys;
    const QString targetCopy = targetName.trimmed();
    if (closing_ || !hasOpenProfile() || srcCopy.isEmpty() || targetCopy.isEmpty()) {
        return {};
    }
    const core::DecisionsMap before = store_->decisions();
    const std::vector<core::Item> raw = store_->items();
    const core::MergeAuthorsResult res =
        core::mergeAuthorsInStore(*store_, raw, before, srcCopy, targetCopy);
    const core::DecisionsMap after = store_->decisions();

    QStringList addedSubjects;
    QMap<QString, core::JsonValue> prevVals;
    for (auto it = after.constBegin(); it != after.constEnd(); ++it) {
        if (it.key().first != QLatin1String("alias")) continue;
        const auto prevIt = before.constFind(it.key());
        if (prevIt == before.constEnd()) {
            addedSubjects.append(it.key().second);
        } else if (!(prevIt.value() == it.value())) {
            addedSubjects.append(it.key().second);
            prevVals.insert(it.key().second, prevIt.value());
        }
    }

    refreshFromStore();
    if (!addedSubjects.isEmpty()) {
        showUndoToast(
            QStringLiteral("Авторы объединены в «%1»").arg(targetCopy),
            [this, addedSubjects, prevVals]() {
                if (!hasOpenProfile()) return;
                QStringList toDelete;
                for (const QString& subj : addedSubjects) {
                    if (prevVals.contains(subj)) {
                        store_->decide(QStringLiteral("alias"), subj, prevVals.value(subj));
                    } else {
                        toDelete.append(subj);
                    }
                }
                if (!toDelete.isEmpty()) {
                    core::unmergeAuthorAliases(*store_, toDelete);
                }
                refreshFromStore();
            });
    }
    return res;
}

int MainWindow::unmergeAuthorAliases(const QStringList& subjects) {
    if (closing_ || !hasOpenProfile() || subjects.isEmpty()) {
        return 0;
    }
    const int removed = core::unmergeAuthorAliases(*store_, subjects);
    refreshFromStore();
    return removed;
}

int MainWindow::assignAuthorToItems(const std::vector<core::Item>& targetItems, const QString& authorName) {
    if (closing_ || !hasOpenProfile() || targetItems.empty()) {
        return 0;
    }
    const QString cleanAuth = core::cleanAuthorName(authorName);
    struct PrevEdit {
        QString uid;
        std::optional<core::JsonValue> value;
    };
    std::vector<PrevEdit> undoList;
    int updated = 0;

    for (const core::Item& it : targetItems) {
        const auto prevIt = decisions_.constFind({QStringLiteral("edit"), it.uid});
        undoList.push_back(PrevEdit{
            it.uid,
            (prevIt != decisions_.constEnd()) ? std::optional<core::JsonValue>(prevIt.value()) : std::nullopt});

        core::JsonObject fields;
        fields.insert(QStringLiteral("title"), core::JsonValue(it.title));
        fields.insert(QStringLiteral("author"), core::JsonValue(cleanAuth));
        fields.insert(QStringLiteral("number"), core::JsonValue(it.number));
        fields.insert(QStringLiteral("volume"), core::JsonValue(it.volume));
        fields.insert(QStringLiteral("lang"), core::JsonValue(it.lang));
        fields.insert(QStringLiteral("translator"), core::JsonValue(it.translator));
        fields.insert(QStringLiteral("marker"), core::JsonValue(it.marker));

        core::JsonObject editVal;
        editVal.insert(QStringLiteral("digest"), core::JsonValue(it.digest));
        editVal.insert(QStringLiteral("fields"), core::JsonValue(std::move(fields)));
        store_->decide(QStringLiteral("edit"), it.uid, core::JsonValue(std::move(editVal)), it.path);
        ++updated;
    }

    refreshFromStore();
    showUndoToast(
        QStringLiteral("Автор «%1» назначен (%2)").arg(cleanAuth.isEmpty() ? QStringLiteral("Без автора") : cleanAuth).arg(updated),
        [this, undoList]() {
            if (!hasOpenProfile()) return;
            for (const auto& p : undoList) {
                store_->decide(QStringLiteral("edit"), p.uid, p.value);
            }
            refreshFromStore();
        });
    return updated;
}

int MainWindow::applyAuthorSuggestions(const std::vector<core::TitleAuthorSuggestion>& suggestions) {
    if (closing_ || !hasOpenProfile() || suggestions.empty()) {
        return 0;
    }
    int count = 0;
    for (const auto& s : suggestions) {
        count += assignAuthorToItems({s.item}, s.authorName);
    }
    return count;
}

std::unique_ptr<MergeAuthorsDialog> MainWindow::createMergeAuthorsDialog(const QStringList& sourceKeys,
                                                                         const QString& preferredTargetKey,
                                                                         QWidget* parent) {
    const auto& dispMap = libraryView_->authorDisplayMap();
    QStringList sourceNames;
    for (const QString& k : sourceKeys) {
        sourceNames.append(dispMap.value(k, k));
    }
    const QString suggested = !preferredTargetKey.isEmpty()
                                  ? dispMap.value(preferredTargetKey, preferredTargetKey)
                                  : core::preferredAuthorDisplay(sourceNames);
    QStringList existing = dispMap.values();
    existing.removeDuplicates();
    return std::make_unique<MergeAuthorsDialog>(sourceNames, suggested, existing, parent ? parent : this);
}

std::unique_ptr<DuplicateAuthorsDialog> MainWindow::createDuplicateAuthorsDialog(QWidget* parent) {
    return std::make_unique<DuplicateAuthorsDialog>(libraryView_->duplicatePairs(), parent ? parent : this);
}

std::unique_ptr<UnmergeAuthorDialog> MainWindow::createUnmergeAuthorDialog(const QString& authorKey,
                                                                           const QString& displayName,
                                                                           QWidget* parent) {
    const auto aliases = hasOpenProfile()
                             ? core::aliasesForAuthor(authorKey, displayName, *store_)
                             : std::vector<core::AuthorAliasEntry>{};
    return std::make_unique<UnmergeAuthorDialog>(displayName, aliases, parent ? parent : this);
}

std::unique_ptr<LibraryAuthorSuggestionsDialog> MainWindow::createAuthorSuggestionsDialog(QWidget* parent) {
    return std::make_unique<LibraryAuthorSuggestionsDialog>(
        libraryView_->authorSuggestions(), parent ? parent : this);
}

std::unique_ptr<ReassignAuthorDialog> MainWindow::createReassignAuthorDialog(int itemCount,
                                                                             const QString& initialAuthor,
                                                                             QWidget* parent) {
    QStringList existing = libraryView_->authorDisplayMap().values();
    existing.removeDuplicates();
    return std::make_unique<ReassignAuthorDialog>(itemCount, existing, initialAuthor, parent ? parent : this);
}

bool MainWindow::requestPublish(const QString& seriesTitle, QString* blockedReason) {
    if (preview_) {
        const QString reason =
            QStringLiteral("Режим предпросмотра (--preview): публикация «%1» на диск отключена.")
                .arg(seriesTitle);
        mma::diag::info(reason);
        if (blockedReason != nullptr) {
            *blockedReason = reason;
        }
        return false;
    }
    if (isScanRunning()) {
        const QString reason =
            QStringLiteral("Дождитесь завершения обновления библиотеки перед публикацией.");
        if (blockedReason != nullptr) {
            *blockedReason = reason;
        }
        return false;
    }
    return true;
}

void MainWindow::sendToBuilder(const std::vector<core::Item>& items,
                               const QString& title,
                               const QString& author,
                               bool replaceQueue) {
    if (builderView_ == nullptr) {
        return;
    }
    builderView_->loadItems(items, title, author, replaceQueue);
    switchTab(2);
}

void MainWindow::openItemInGraph(const core::Item& item) {
    if (graphView_ == nullptr) {
        return;
    }
    switchTab(1);
    graphView_->focusItem(item);
}

void MainWindow::openAuthorInGraph(const QString& authorKey) {
    if (graphView_ == nullptr) {
        return;
    }
    switchTab(1);
    graphView_->clearItemFocus();
    graphView_->selectAuthorKey(authorKey.isEmpty() ? QStringLiteral("__all__") : authorKey);
}

void MainWindow::openPlanInGraph(const core::JsonObject& plan) {
    if (graphView_ == nullptr) {
        return;
    }
    QHash<QString, core::Item> byPath;
    for (const core::Item& it : items_) {
        byPath.insert(core::winPathKey(it.path), it);
    }
    if (const auto* inputs = plan.find(QStringLiteral("inputs")); inputs != nullptr && inputs->isArray()) {
        for (const auto& entry : inputs->asArray()) {
            if (!entry.isObject()) continue;
            const QString p = entry.asObject().value(QStringLiteral("path")).toString();
            const auto found = byPath.constFind(core::winPathKey(p));
            if (found != byPath.constEnd()) {
                openItemInGraph(found.value());
                return;
            }
        }
    }
    const QString author = plan.value(QStringLiteral("author")).toString().trimmed();
    if (!author.isEmpty()) {
        openAuthorInGraph(core::canonicalAuthorKey(author));
    } else {
        switchTab(1);
    }
}

std::unique_ptr<OnlineDialog> MainWindow::createOnlineDialog(const std::optional<core::Item>& seedItem,
                                                             int initialTab,
                                                             QWidget* parent) {
    AppConfig eff = config_;
    if (hasOpenProfile()) {
        const auto savedVal = store_->get(QStringLiteral("ai_assistant"));
        if (savedVal.has_value() && savedVal->isObject()) {
            eff.offlineOnly = !core::isExternalNetworkAllowed(savedVal->asObject());
            eff.allowCoverSha1 = core::isCoverSha1LookupAllowed(savedVal->asObject());
        }
    }
    return std::make_unique<OnlineDialog>(eff, items_, seedItem, initialTab,
                                          parent ? parent : this);
}

bool MainWindow::applyOnlineOutcome(const OnlineDialogOutcome& outcome,
                                    const std::optional<core::Item>& seedItem) {
    if (closing_ || !hasOpenProfile()) {
        return false;
    }
    if (outcome.action == OnlineDialogOutcome::Action::LoadBuilder) {
        if (outcome.items.empty()) return false;
        sendToBuilder(outcome.items, outcome.title, outcome.author, /*replaceQueue=*/true);
        return true;
    }
    if (outcome.action == OnlineDialogOutcome::Action::AiMatch) {
        if (builderView_ == nullptr || outcome.titles.isEmpty()) return false;
        auto dlg = createManualTocDialog(this);
        if (!dlg) return false;
        dlg->titleEdit()->setText(outcome.title);
        dlg->authorEdit()->setText(outcome.author);
        dlg->tocEdit()->setPlainText(outcome.titles.join(QLatin1Char('\n')));
        if (dlg->exec() == QDialog::Accepted && dlg->outcome().applied) {
            sendToBuilder(dlg->outcome().orderedItems, dlg->outcome().title, dlg->outcome().author, true);
            return true;
        }
        return false;
    }
    if (outcome.action == OnlineDialogOutcome::Action::ApplyMeta && seedItem.has_value()) {
        const core::Item& it = *seedItem;
        if (!outcome.author.trimmed().isEmpty()) {
            const QString snapped =
                core::matchExistingAuthor(outcome.author, core::buildAuthorDisplayMap(items_));
            assignAuthorToItems({it}, snapped);
        }
        const auto existingMeta = store_->getWorkMeta(it.uid);
        QStringList rawTags;
        if (existingMeta.has_value() && !existingMeta->tags.isEmpty()) {
            rawTags.append(existingMeta->tags);
        }
        rawTags.append(outcome.tags);
        const QStringList mergedTags = core::normalizeTags(rawTags);

        core::WorkMetaPatch patch;
        auto fill = [&](const QString& cur, const QString& val) -> std::optional<QString> {
            const QString s = !cur.isEmpty() ? cur : val.trimmed();
            return !s.isEmpty() ? std::optional<QString>(s) : std::nullopt;
        };
        patch.titleJp = fill(existingMeta ? existingMeta->titleJp : QString(), outcome.titleJp);
        patch.series = fill(existingMeta ? existingMeta->series : QString(), outcome.series);
        patch.releaseDate = fill(existingMeta ? existingMeta->releaseDate : QString(), outcome.releaseDate);
        patch.rjCode = fill(existingMeta ? existingMeta->rjCode : QString(), outcome.rjCode);
        patch.sourceUrl = fill(existingMeta ? existingMeta->sourceUrl : QString(), outcome.sourceUrl);
        if (!mergedTags.isEmpty()) {
            patch.tagsList = mergedTags;
        }
        store_->saveWorkMeta(it.uid, patch);
        refreshFromStore();
        return true;
    }
    return false;
}

bool MainWindow::openOnlineLookup(const std::optional<core::Item>& seedItem, int initialTab) {
    auto dlg = createOnlineDialog(seedItem, initialTab, this);
    if (!dlg || dlg->exec() != QDialog::Accepted) {
        return false;
    }
    return applyOnlineOutcome(dlg->outcome(), seedItem);
}

std::unique_ptr<OrderVerifyDialog> MainWindow::createOrderVerifyDialog(bool autoStart, QWidget* parent) {
    if (builderView_ == nullptr) {
        return nullptr;
    }
    const auto queued = builderView_->queuedItems();
    const QString title = builderView_->titleEdit()->text().trimmed();
    const QString author = builderView_->authorEdit()->text().trimmed();
    return std::make_unique<OrderVerifyDialog>(
        store_.get(), config_, queued, items_, title, author, autoStart, parent ? parent : this);
}

bool MainWindow::applyOrderVerifyOutcome(const OrderDialogOutcome& outcome) {
    if (closing_ || builderView_ == nullptr) {
        return false;
    }
    if (outcome.action == OrderDialogOutcome::Action::ApplyOrder ||
        outcome.action == OrderDialogOutcome::Action::LoadBuilder) {
        if (outcome.items.empty()) return false;
        const auto prevItems = builderView_->queuedItems();
        const QString prevTitle = builderView_->titleEdit()->text();
        const QString prevAuthor = builderView_->authorEdit()->text();
        sendToBuilder(outcome.items, outcome.title, outcome.author, /*replaceQueue=*/true);
        if (!prevItems.empty()) {
            showUndoToast(
                QStringLiteral("Применён выбранный порядок (%1 гл.)").arg(outcome.items.size()),
                [this, prevItems, prevTitle, prevAuthor]() {
                    if (builderView_ != nullptr) {
                        builderView_->loadItems(prevItems, prevTitle, prevAuthor, /*replaceQueue=*/true);
                    }
                });
        }
        return true;
    }
    if (outcome.action == OrderDialogOutcome::Action::AiVerify) {
        return openAiDialog(outcome.report, outcome.provider, outcome.autoRun);
    }
    if (outcome.action == OrderDialogOutcome::Action::AiMatch && !outcome.titles.isEmpty()) {
        auto dlg = createManualTocDialog(this);
        if (!dlg) return false;
        dlg->titleEdit()->setText(outcome.title);
        dlg->authorEdit()->setText(outcome.author);
        dlg->tocEdit()->setPlainText(outcome.titles.join(QLatin1Char('\n')));
        if (dlg->exec() == QDialog::Accepted && dlg->outcome().applied) {
            sendToBuilder(dlg->outcome().orderedItems, dlg->outcome().title, dlg->outcome().author, true);
            return true;
        }
        return false;
    }
    return false;
}

std::unique_ptr<AIDialog> MainWindow::createAiDialog(const std::optional<core::OrderReport>& siteReport,
                                                     const QString& autoProvider,
                                                     bool autoRun,
                                                     QWidget* parent) {
    const std::vector<core::Item> queued = builderView_ ? builderView_->queuedItems() : std::vector<core::Item>{};
    const QString curAuthor = builderView_ ? builderView_->authorEdit()->text().trimmed() : QString{};
    return std::make_unique<AIDialog>(
        store_.get(), items_, queued, curAuthor, siteReport, autoProvider, autoRun,
        parent ? parent : this);
}

bool MainWindow::applyAiDialogOutcome(const AiDialogOutcome& outcome) {
    if (closing_ || !outcome.applied || outcome.items.empty() || builderView_ == nullptr) {
        return false;
    }
    const auto prevItems = builderView_->queuedItems();
    const QString prevTitle = builderView_->titleEdit()->text();
    const QString prevAuthor = builderView_->authorEdit()->text();
    sendToBuilder(outcome.items, outcome.title, outcome.author, /*replaceQueue=*/true);

    // Dismiss consumed MCP builder proposal if present
    if (!outcome.mcpProposalId.isEmpty() && hasOpenProfile()) {
        const auto curVal = store_->get(QStringLiteral("builder_proposals"));
        if (curVal.has_value() && curVal->isArray()) {
            core::JsonArray kept;
            for (const auto& entry : curVal->asArray()) {
                if (!entry.isObject() ||
                    entry.asObject().value(QStringLiteral("id")).toString() != outcome.mcpProposalId) {
                    kept.push_back(entry);
                }
            }
            store_->set(QStringLiteral("builder_proposals"), core::JsonValue(std::move(kept)));
        }
    }

    if (!prevItems.empty()) {
        showUndoToast(
            QStringLiteral("Порядок от ИИ применён (%1 гл.)").arg(outcome.items.size()),
            [this, prevItems, prevTitle, prevAuthor]() {
                if (builderView_ != nullptr) {
                    builderView_->loadItems(prevItems, prevTitle, prevAuthor, /*replaceQueue=*/true);
                }
            });
    }
    return true;
}

bool MainWindow::openAiDialog(const std::optional<core::OrderReport>& siteReport,
                              const QString& autoProvider,
                              bool autoRun) {
    auto dlg = createAiDialog(siteReport, autoProvider, autoRun, this);
    if (!dlg || dlg->exec() != QDialog::Accepted) {
        return false;
    }
    return applyAiDialogOutcome(dlg->outcome());
}

std::unique_ptr<AIIdentifyDialog> MainWindow::createAiIdentifyDialog(
    const std::vector<core::Item>& targets,
    QWidget* parent) {
    return std::make_unique<AIIdentifyDialog>(
        store_.get(), targets, core::buildAuthorDisplayMap(items_), parent ? parent : this);
}

int MainWindow::applyAiIdentifyUpdates(const std::vector<AiIdentifyUpdate>& updates) {
    if (closing_ || !hasOpenProfile() || updates.empty()) {
        return 0;
    }
    int applied = 0;
    const QMap<QString, QString> displayMap = core::buildAuthorDisplayMap(items_);
    for (const auto& u : updates) {
        if (!u.author.trimmed().isEmpty()) {
            const QString snapped = core::matchExistingAuthor(u.author, displayMap);
            assignAuthorToItems({u.item}, snapped);
            ++applied;
        }
        core::WorkMetaPatch patch;
        const auto existing = store_->getWorkMeta(u.item.uid);
        auto pick = [](const QString& cur, const QString& val) -> std::optional<QString> {
            const QString s = !cur.isEmpty() ? cur : val.trimmed();
            return !s.isEmpty() ? std::optional<QString>(s) : std::nullopt;
        };
        patch.titleJp = pick(existing ? existing->titleJp : QString{}, u.titleJp);
        patch.releaseDate = pick(existing ? existing->releaseDate : QString{}, u.releaseDate);
        patch.sourceUrl = pick(existing ? existing->sourceUrl : QString{}, u.sourceUrl);
        if (patch.titleJp.has_value() || patch.releaseDate.has_value() || patch.sourceUrl.has_value()) {
            store_->saveWorkMeta(u.item.uid, patch);
        }
    }
    if (applied > 0) {
        refreshFromStore();
    }
    return applied;
}

int MainWindow::openAiIdentifyDialog(const std::vector<core::Item>& targets) {
    auto dlg = createAiIdentifyDialog(targets, this);
    if (!dlg || dlg->exec() != QDialog::Accepted) {
        return 0;
    }
    return applyAiIdentifyUpdates(dlg->acceptedUpdates());
}

std::unique_ptr<ExternalAIDialog> MainWindow::createExternalAiDialog(
    const std::vector<core::Item>& visibleItems,
    const std::vector<core::GraphEdge>& edges,
    const QString& authorLabel,
    QWidget* parent) {
    return std::make_unique<ExternalAIDialog>(
        store_.get(), visibleItems, items_, edges, authorLabel, parent ? parent : this);
}

void MainWindow::previewExternalProposal(const core::ExternalProposal& proposal,
                                         const QString& proposalId) {
    if (closing_ || graphView_ == nullptr) return;
    pendingGraphProposalId_ = proposalId;
    switchTab(1);
    graphView_->showProposalPreview(proposal);
}

bool MainWindow::openExternalAiDialog(const std::vector<core::Item>& visibleItems,
                                      const std::vector<core::GraphEdge>& edges,
                                      const QString& authorLabel) {
    auto dlg = createExternalAiDialog(visibleItems, edges, authorLabel, this);
    if (!dlg || dlg->exec() != QDialog::Accepted || !dlg->outcome().accepted) {
        return false;
    }
    previewExternalProposal(dlg->outcome().proposal, dlg->outcome().proposalId);
    return true;
}

SmartAssistantContext MainWindow::currentAssistantContext() const noexcept {
    switch (activeTab_) {
        case 1:
            return SmartAssistantContext::Graph;
        case 2:
            return SmartAssistantContext::Builder;
        case 3:
            return SmartAssistantContext::Ready;
        default:
            return SmartAssistantContext::Library;
    }
}

std::unique_ptr<SmartAssistantDialog> MainWindow::createSmartAssistantDialog(
    std::optional<SmartAssistantContext> contextOverride,
    QWidget* parent) {
    const SmartAssistantContext ctx = contextOverride.value_or(currentAssistantContext());

    AppConfig effCfg = config_;
    if (hasOpenProfile()) {
        const auto savedVal = store_->get(QStringLiteral("ai_assistant"));
        if (savedVal.has_value() && savedVal->isObject()) {
            effCfg.offlineOnly = !core::isExternalNetworkAllowed(savedVal->asObject());
            effCfg.allowCoverSha1 = core::isCoverSha1LookupAllowed(savedVal->asObject());
        }
    }

    std::vector<core::Item> focusItems;
    std::vector<core::GraphEdge> edges;
    QString title;
    QString author;

    if (ctx == SmartAssistantContext::Library) {
        if (libraryView_ != nullptr) {
            focusItems = libraryView_->selectedItems();
        }
    } else if (ctx == SmartAssistantContext::Graph) {
        if (graphView_ != nullptr) {
            const auto& g = graphView_->graph();
            for (const QString& nid : g.nodeOrder) {
                const auto it = g.nodes.constFind(nid);
                if (it != g.nodes.constEnd() && it.value().item.has_value()) {
                    focusItems.push_back(*it.value().item);
                }
            }
            edges = g.edges;
            const QString ak = graphView_->currentAuthorKey();
            if (!ak.isEmpty() && ak != QLatin1String("__all__") && ak != QLatin1String("__none__")) {
                author = core::buildAuthorDisplayMap(items_).value(ak, ak);
            }
        }
        if (focusItems.empty()) {
            focusItems = items_;
        }
    } else if (ctx == SmartAssistantContext::Builder) {
        if (builderView_ != nullptr) {
            focusItems = builderView_->queuedItems();
            title = builderView_->titleEdit()->text().trimmed();
            author = builderView_->authorEdit()->text().trimmed();
        }
    } else if (ctx == SmartAssistantContext::Ready) {
        if (readyView_ != nullptr) {
            if (const auto plan = readyView_->currentPlan(); plan.has_value()) {
                title = plan->value(QStringLiteral("title")).toString().trimmed();
                author = plan->value(QStringLiteral("author")).toString().trimmed();
                QHash<QString, core::Item> byPath;
                for (const auto& it : items_) {
                    byPath.insert(core::winPathKey(it.path), it);
                }
                if (const auto* inputs = plan->find(QStringLiteral("inputs"));
                    inputs != nullptr && inputs->isArray()) {
                    for (const auto& entry : inputs->asArray()) {
                        if (!entry.isObject()) continue;
                        const QString p = entry.asObject().value(QStringLiteral("path")).toString();
                        const auto found = byPath.constFind(core::winPathKey(p));
                        if (found != byPath.constEnd()) {
                            focusItems.push_back(found.value());
                        }
                    }
                }
            }
        }
        if (focusItems.empty() && builderView_ != nullptr) {
            focusItems = builderView_->queuedItems();
        }
    }

    auto dlg = std::make_unique<SmartAssistantDialog>(
        store_.get(), effCfg, ctx, items_, focusItems, edges, title, author,
        parent ? parent : this);

    dlg->setOpenSettingsHook([this]() { openSettingsDialog(); });
    dlg->setOpenClassicDialogHook([this, focusItems, edges, author](const QString& dlgId) {
        if (dlgId == QLatin1String("online")) {
            std::optional<core::Item> seed =
                !focusItems.empty() ? std::optional<core::Item>(focusItems.front()) : std::nullopt;
            (void)openOnlineLookup(seed, 0);
        } else if (dlgId == QLatin1String("order_verify")) {
            (void)openOrderVerifyDialog(true);
        } else if (dlgId == QLatin1String("ai_builder")) {
            (void)openAiDialog();
        } else if (dlgId == QLatin1String("external_graph")) {
            (void)openExternalAiDialog(focusItems, edges, author);
        } else if (dlgId == QLatin1String("ai_identify")) {
            (void)openAiIdentifyDialog(focusItems);
        } else if (dlgId == QLatin1String("manual_toc")) {
            openManualTocDialog();
        }
    });
    return dlg;
}

bool MainWindow::applySmartAssistantOutcome(const SmartAssistantOutcome& outcome) {
    if (closing_ || !outcome.applied) {
        return false;
    }
    if (outcome.kind == SmartAssistantOutcome::Kind::ApplyMeta && hasOpenProfile()) {
        std::vector<AiIdentifyUpdate> idUpdates;
        idUpdates.reserve(outcome.metaSuggestions.size());
        for (const auto& s : outcome.metaSuggestions) {
            idUpdates.push_back(s.update);
            if (!s.tags.isEmpty() || !s.series.isEmpty() || !s.rjCode.isEmpty()) {
                const auto existing = store_->getWorkMeta(s.update.item.uid);
                QStringList mergedTags;
                if (existing && !existing->tags.isEmpty()) mergedTags.append(existing->tags);
                mergedTags.append(s.tags);
                core::WorkMetaPatch patch;
                if (!mergedTags.isEmpty()) patch.tagsList = core::normalizeTags(mergedTags);
                if (!s.series.isEmpty() && (!existing || existing->series.isEmpty())) patch.series = s.series;
                if (!s.rjCode.isEmpty() && (!existing || existing->rjCode.isEmpty())) patch.rjCode = s.rjCode;
                store_->saveWorkMeta(s.update.item.uid, patch);
            }
        }
        const int changed = applyAiIdentifyUpdates(idUpdates);
        if (changed == 0) {
            refreshFromStore();
        }
        return !outcome.metaSuggestions.empty();
    }
    if (outcome.kind == SmartAssistantOutcome::Kind::ApplyOrder) {
        AiDialogOutcome aiOut;
        aiOut.applied = true;
        aiOut.title = outcome.seriesTitle;
        aiOut.author = outcome.seriesAuthor;
        aiOut.items = outcome.orderedItems;
        aiOut.mcpProposalId = outcome.proposalId;
        return applyAiDialogOutcome(aiOut);
    }
    if (outcome.kind == SmartAssistantOutcome::Kind::PreviewGraphProposal &&
        outcome.graphProposal.has_value()) {
        previewExternalProposal(*outcome.graphProposal, outcome.proposalId);
        return true;
    }
    return false;
}

bool MainWindow::openSmartAssistant(std::optional<SmartAssistantContext> contextOverride) {
    auto dlg = createSmartAssistantDialog(contextOverride, this);
    if (!dlg || dlg->exec() != QDialog::Accepted) {
        return false;
    }
    return applySmartAssistantOutcome(dlg->outcome());
}

bool MainWindow::openOrderVerifyDialog(bool autoStart) {
    if (builderView_ == nullptr) return false;
    if (builderView_->queuedItems().empty()) {
        return openOnlineLookup(std::nullopt, 2);
    }
    auto dlg = createOrderVerifyDialog(autoStart, this);
    if (!dlg || dlg->exec() != QDialog::Accepted) {
        return false;
    }
    return applyOrderVerifyOutcome(dlg->outcome());
}

bool MainWindow::effectiveOfflineOnly() const {
    if (config_.offlineOnly) {
        return true;
    }
    if (store_ != nullptr && !store_->isClosed()) {
        const auto savedVal = store_->get(QStringLiteral("ai_assistant"));
        if (savedVal.has_value() && savedVal->isObject()) {
            return !core::isExternalNetworkAllowed(savedVal->asObject());
        }
    }
    return false;
}

void MainWindow::scheduleAutoChronologyCheck() {
    if (closing_ || !hasOpenProfile() || demo_ || preview_ || !config_.autoCheckChronology ||
        effectiveOfflineOnly() || items_.empty() || autoChronoTimer_ == nullptr) {
        return;
    }
    if (qEnvironmentVariable("QT_QPA_PLATFORM") == QLatin1String("offscreen")) {
        return;
    }
    if (!isChronologyCheckRunning() && !isScanRunning()) {
        autoChronoTimer_->start(3500);
    }
}

void MainWindow::refreshChronologyOnly() {
    if (closing_ || !hasOpenProfile()) {
        return;
    }
    workMeta_ = store_->allWorkMeta();
    chronologyState_ = core::loadChronologyState(*store_);
    if (libraryView_ != nullptr) {
        restoringState_ = true;
        libraryView_->updateChronologyMetadata(workMeta_, chronologyState_);
        restoringState_ = false;
    }
}

void MainWindow::retireChronologyWorker() {
    if (chronoWorker_ == nullptr) {
        return;
    }
    BackgroundTask* t = chronoWorker_;
    chronoWorker_ = nullptr;
    t->requestInterruption();
    retiringWorkers_.push_back(t);
    connect(t, &QThread::finished, this, [this, t]() {
        auto it = std::find(retiringWorkers_.begin(), retiringWorkers_.end(), t);
        if (it != retiringWorkers_.end()) {
            retiringWorkers_.erase(it);
        }
        t->deleteLater();
    });
}

void MainWindow::cancelChronologyCheck() {
    if (autoChronoTimer_) autoChronoTimer_->stop();
    if (chronoWorker_ != nullptr) {
        if (chronoStopBtn_) chronoStopBtn_->setEnabled(false);
        if (chronoStatusLabel_) chronoStatusLabel_->setText(QStringLiteral("Остановка проверки хронологии…"));
        chronoWorker_->requestInterruption();
    }
}

bool MainWindow::verifyLibraryChronology(const std::vector<core::Item>& targets,
                                         const QString& label,
                                         bool switchToChronoSort) {
    if (closing_ || !hasOpenProfile()) {
        return false;
    }
    if (effectiveOfflineOnly()) {
        showUndoToast(QStringLiteral("Включён режим «Только офлайн» — проверка хронологии по сайтам отключена"), {}, 4500);
        return false;
    }

    std::vector<core::Item> liveTargets;
    liveTargets.reserve(targets.size());
    for (const core::Item& it : targets) {
        if (!it.offline) liveTargets.push_back(it);
    }
    if (liveTargets.empty()) {
        return false;
    }

    // Prioritize this user-requested author/view immediately by cancelling any idle sweep
    if (autoChronoTimer_) autoChronoTimer_->stop();
    retireChronologyWorker();

    const QString cleanLabel = label.trimmed();
    const QString titleText =
        cleanLabel.isEmpty()
            ? QStringLiteral("Проверка хронологии (%1 работ)…").arg(liveTargets.size())
            : QStringLiteral("Проверка хронологии (%1 · %2 работ)…").arg(cleanLabel).arg(liveTargets.size());

    const core::ChronologyState prevChrono = chronologyState_;
    const QString prevSort =
        (libraryView_ && libraryView_->sortCombo())
            ? libraryView_->sortCombo()->currentData().toString()
            : QStringLiteral("author");

    const QString dbPath = store_->path();
    const auto cookiesCopy = config_.exhentaiCookies;
    const auto transport = chronoTransportHook_;
    const int delayMs = (chronoDelayMs_ >= 0) ? chronoDelayMs_ : 250;
    const quint64 gen = profileGeneration_;

    if (chronoHideTimer_) chronoHideTimer_->stop();
    if (chronoStatusLabel_) chronoStatusLabel_->setText(titleText);
    if (chronoProgress_) {
        chronoProgress_->setRange(0, static_cast<int>(liveTargets.size()) + 1);
        chronoProgress_->setValue(0);
    }
    if (chronoStopBtn_) chronoStopBtn_->setEnabled(true);
    if (chronoBar_) chronoBar_->show();

    auto work = [liveTargets, cookiesCopy, transport, delayMs](
                    core::Store& workerStore,
                    const ProgressFn& progress,
                    const CheckCancelFn& check) -> std::any {
        core::OrderVerifyOptions opts;
        opts.exhentaiCookies = cookiesCopy;
        opts.delayMs = delayMs;
        opts.transport = transport;
        opts.queryJpStores = true;
        opts.queryBookWalker = true;
        opts.check = check;
        opts.progress = progress;

        const core::OrderReport rep = core::verifyQueueOrder(liveTargets, &workerStore, opts);
        core::recordOrderReportChronology(workerStore, rep);
        return rep;
    };

    auto* task = new BackgroundTask(dbPath, titleText, mma::diag::newId(), gen, std::move(work), this);
    chronoWorker_ = task;

    connect(task, &BackgroundTask::statusChanged, this, [this, task, cleanLabel](int cur, int total, const QString& msg) {
        if (closing_ || chronoWorker_ != task || task->profileGeneration() != profileGeneration_) {
            return;
        }
        if (chronoProgress_) {
            chronoProgress_->setRange(0, std::max(1, total));
            chronoProgress_->setValue(cur);
        }
        if (chronoStatusLabel_ && !msg.isEmpty()) {
            chronoStatusLabel_->setText(
                cleanLabel.isEmpty() ? msg : QStringLiteral("[%1] %2").arg(cleanLabel, msg));
        }
    });

    connect(task, &QThread::finished, this, [this, task, cleanLabel, switchToChronoSort, prevChrono, prevSort]() {
        const bool isCurrent = (!closing_ && chronoWorker_ == task &&
                                task->profileGeneration() == profileGeneration_ && hasOpenProfile());
        if (chronoWorker_ == task) {
            chronoWorker_ = nullptr;
        }
        if (isCurrent) {
            refreshChronologyOnly();
            if (task->wasCancelled()) {
                if (chronoStatusLabel_) chronoStatusLabel_->setText(QStringLiteral("Проверка хронологии остановлена"));
                if (chronoHideTimer_) chronoHideTimer_->start(2200);
            } else if (task->hasError()) {
                lastWorkerError_ = task->errorMessage();
                if (chronoStatusLabel_) chronoStatusLabel_->setText(QStringLiteral("Ошибка проверки: ") + lastWorkerError_);
                if (chronoHideTimer_) chronoHideTimer_->start(3500);
                emit workerErrorOccurred(lastWorkerError_);
            } else {
                int jpConfirmed = 0;
                int totalItems = 0;
                int conflicts = 0;
                if (task->result().has_value() && task->result().type() == typeid(core::OrderReport)) {
                    const auto rep = std::any_cast<core::OrderReport>(task->result());
                    totalItems = static_cast<int>(rep.items.size());
                    for (const core::Item& it : rep.items) {
                        const auto evIt = rep.evidence.constFind(it.uid);
                        if (evIt != rep.evidence.constEnd() && evIt->hasJpStoreEvidence()) {
                            ++jpConfirmed;
                        }
                    }
                    conflicts = static_cast<int>(rep.conflictUids().size());
                }
                if (switchToChronoSort && libraryView_ != nullptr) {
                    libraryView_->setSortBy(QStringLiteral("chronology"));
                }
                const QString who = cleanLabel.isEmpty()
                                        ? QStringLiteral("Хронология выстроена")
                                        : QStringLiteral("Хронология для «%1» выстроена").arg(cleanLabel);
                QString detail;
                if (jpConfirmed > 0) {
                    detail = QStringLiteral(" (%1 из %2 по японским магазинам)").arg(jpConfirmed).arg(totalItems);
                } else if (totalItems > 0) {
                    detail = QStringLiteral(" (%1 работ)").arg(totalItems);
                }
                if (conflicts > 0) {
                    detail += QStringLiteral(" · есть расхождения с фанатскими сайтами");
                }
                if (chronoStatusLabel_) chronoStatusLabel_->setText(who + detail);
                if (chronoHideTimer_) chronoHideTimer_->start(2500);

                showUndoToast(
                    who + detail,
                    [this, prevChrono, prevSort]() {
                        if (!hasOpenProfile()) return;
                        core::saveChronologyState(*store_, prevChrono);
                        refreshChronologyOnly();
                        if (libraryView_ != nullptr && !prevSort.isEmpty()) {
                            libraryView_->setSortBy(prevSort);
                        }
                    });
            }
        }
        task->deleteLater();
    });

    task->start();
    return true;
}

bool MainWindow::startBackgroundChronologySweep(bool allowInHeadlessTest) {
    if (closing_ || !hasOpenProfile() || demo_ || preview_ || !config_.autoCheckChronology ||
        effectiveOfflineOnly() || isScanRunning() || isChronologyCheckRunning() || items_.empty()) {
        return false;
    }
    if (!allowInHeadlessTest && qEnvironmentVariable("QT_QPA_PLATFORM") == QLatin1String("offscreen")) {
        return false;
    }

    // Group unchecked non-offline items by author (prioritizing currently opened author, then multi-work authors)
    const QString activeAuthorKey = libraryView_ ? libraryView_->selectedAuthorKey() : QString();
    QMap<QString, std::vector<core::Item>> byAuthor;
    QMap<QString, QString> authorLabels;
    for (const core::Item& it : items_) {
        if (it.offline) continue;
        const bool alreadyChecked = chronologyState_.checked.contains(it.uid);
        const bool alreadyRankedAndDated =
            chronologyState_.ranks.value(it.uid, 0) > 0 &&
            !workMeta_.value(it.uid).releaseDate.trimmed().isEmpty();
        if (alreadyChecked || alreadyRankedAndDated) {
            continue;
        }
        const QString ak = it.author.trimmed().isEmpty()
                               ? QStringLiteral("__none__")
                               : core::canonicalAuthorKey(it.author);
        byAuthor[ak].push_back(it);
        if (!authorLabels.contains(ak)) {
            authorLabels.insert(ak, it.author.trimmed().isEmpty() ? QStringLiteral("Без автора") : it.author.trimmed());
        }
    }
    if (byAuthor.isEmpty()) {
        return false;
    }

    struct AuthorBatch {
        QString key;
        QString label;
        std::vector<core::Item> items;
    };
    std::vector<AuthorBatch> batches;
    batches.reserve(static_cast<std::size_t>(byAuthor.size()));
    for (auto it = byAuthor.begin(); it != byAuthor.end(); ++it) {
        if (it.key() == QLatin1String("__none__") && it.value().size() < 2) {
            continue;
        }
        batches.push_back({it.key(), authorLabels.value(it.key()), std::move(it.value())});
    }
    if (batches.empty()) {
        return false;
    }
    std::stable_sort(batches.begin(), batches.end(), [&](const AuthorBatch& a, const AuthorBatch& b) {
        const int aActive = (!activeAuthorKey.isEmpty() && a.key == activeAuthorKey) ? 0 : 1;
        const int bActive = (!activeAuthorKey.isEmpty() && b.key == activeAuthorKey) ? 0 : 1;
        if (aActive != bActive) return aActive < bActive;
        const int aMulti = (a.items.size() >= 2) ? 0 : 1;
        const int bMulti = (b.items.size() >= 2) ? 0 : 1;
        if (aMulti != bMulti) return aMulti < bMulti;
        return a.items.size() > b.items.size();
    });

    // Cap each quiet background sweep to ~40 items so it stays polite and fast
    constexpr int kMaxItemsPerSweep = 40;
    std::vector<AuthorBatch> selectedBatches;
    int totalBudget = 0;
    for (auto& b : batches) {
        if (totalBudget >= kMaxItemsPerSweep && !selectedBatches.empty()) break;
        totalBudget += static_cast<int>(b.items.size());
        selectedBatches.push_back(std::move(b));
    }
    if (selectedBatches.empty()) {
        return false;
    }

    const QString dbPath = store_->path();
    const auto cookiesCopy = config_.exhentaiCookies;
    const auto transport = chronoTransportHook_;
    const int delayMs = (chronoDelayMs_ >= 0) ? chronoDelayMs_ : 900;
    const quint64 gen = profileGeneration_;

    if (chronoHideTimer_) chronoHideTimer_->stop();
    if (chronoStatusLabel_) {
        chronoStatusLabel_->setText(
            QStringLiteral("Фоновая проверка хронологии (0/%1)…").arg(totalBudget));
    }
    if (chronoProgress_) {
        chronoProgress_->setRange(0, std::max(1, totalBudget));
        chronoProgress_->setValue(0);
    }
    if (chronoStopBtn_) chronoStopBtn_->setEnabled(true);
    if (chronoBar_) chronoBar_->show();

    auto work = [this, selectedBatches = std::move(selectedBatches), totalBudget, cookiesCopy, transport, delayMs, gen](
                    core::Store& workerStore,
                    const ProgressFn& progress,
                    const CheckCancelFn& check) -> std::any {
        int doneItems = 0;
        int checkedAuthors = 0;
        for (const AuthorBatch& batch : selectedBatches) {
            check();
            core::OrderVerifyOptions opts;
            opts.exhentaiCookies = cookiesCopy;
            opts.delayMs = delayMs;
            opts.transport = transport;
            opts.queryJpStores = true;
            opts.queryBookWalker = true;
            opts.check = check;
            opts.progress = [&](int cur, int, const QString&) {
                if (progress) {
                    progress(std::min(totalBudget, doneItems + cur), totalBudget,
                             QStringLiteral("Фоновая хронология (%1 · %2/%3)")
                                 .arg(batch.label)
                                 .arg(std::min(totalBudget, doneItems + cur))
                                 .arg(totalBudget));
                }
            };
            const core::OrderReport rep = core::verifyQueueOrder(batch.items, &workerStore, opts);
            core::recordOrderReportChronology(workerStore, rep);
            doneItems += static_cast<int>(batch.items.size());
            ++checkedAuthors;

            // Gently refresh LibraryView dates & chronology after each author finishes
            QMetaObject::invokeMethod(
                this,
                [this, gen]() {
                    if (!closing_ && profileGeneration_ == gen && hasOpenProfile()) {
                        refreshChronologyOnly();
                    }
                },
                Qt::QueuedConnection);
        }
        return checkedAuthors;
    };

    auto* task = new BackgroundTask(
        dbPath, QStringLiteral("Фоновая проверка хронологии"), mma::diag::newId(), gen, std::move(work), this);
    chronoWorker_ = task;

    connect(task, &BackgroundTask::statusChanged, this, [this, task](int cur, int total, const QString& msg) {
        if (closing_ || chronoWorker_ != task || task->profileGeneration() != profileGeneration_) {
            return;
        }
        if (chronoProgress_) {
            chronoProgress_->setRange(0, std::max(1, total));
            chronoProgress_->setValue(cur);
        }
        if (chronoStatusLabel_ && !msg.isEmpty()) {
            chronoStatusLabel_->setText(msg);
        }
    });

    connect(task, &QThread::finished, this, [this, task]() {
        const bool isCurrent = (!closing_ && chronoWorker_ == task &&
                                task->profileGeneration() == profileGeneration_ && hasOpenProfile());
        if (chronoWorker_ == task) {
            chronoWorker_ = nullptr;
        }
        if (isCurrent) {
            refreshChronologyOnly();
            if (task->wasCancelled()) {
                if (chronoStatusLabel_) chronoStatusLabel_->setText(QStringLiteral("Фоновая проверка хронологии остановлена"));
                if (chronoHideTimer_) chronoHideTimer_->start(2000);
            } else if (task->hasError()) {
                if (chronoBar_) chronoBar_->hide();
            } else {
                if (chronoStatusLabel_) {
                    chronoStatusLabel_->setText(QStringLiteral("Фоновая хронология обновлена (японские магазины)"));
                }
                if (chronoHideTimer_) chronoHideTimer_->start(3000);
            }
        }
        task->deleteLater();
    });

    task->start();
    return true;
}

bool MainWindow::openChronologyCompareDialog(const std::vector<core::Item>& targets,
                                             const QString& label) {
    if (closing_ || !hasOpenProfile() || targets.empty()) {
        return false;
    }
    AppConfig effCfg = config_;
    effCfg.offlineOnly = effectiveOfflineOnly();
    const QString cleanLabel = label.trimmed();
    auto dlg = std::make_unique<OrderVerifyDialog>(
        store_.get(), effCfg, targets, items_, cleanLabel, cleanLabel, /*autoStart=*/true, this);
    if (chronoTransportHook_) {
        dlg->setHttpTransport(chronoTransportHook_);
    }
    if (chronoDelayMs_ >= 0) {
        dlg->setDelayMs(chronoDelayMs_);
    }
    if (dlg->exec() != QDialog::Accepted) {
        return false;
    }
    const OrderDialogOutcome outcome = dlg->outcome();
    if (outcome.action == OrderDialogOutcome::Action::ApplyOrder && !outcome.items.empty()) {
        const core::ChronologyState prevChrono = chronologyState_;
        const QString prevSort =
            (libraryView_ && libraryView_->sortCombo())
                ? libraryView_->sortCombo()->currentData().toString()
                : QStringLiteral("author");

        QStringList orderedUids;
        orderedUids.reserve(static_cast<qsizetype>(outcome.items.size()));
        for (const core::Item& it : outcome.items) {
            orderedUids.append(it.uid);
        }
        const core::OrderReport rep = outcome.report.value_or(core::analyzeOrderEvidence(outcome.items, {}));
        core::recordOrderReportChronology(*store_, rep, orderedUids);
        refreshChronologyOnly();
        if (libraryView_ != nullptr) {
            libraryView_->setSortBy(QStringLiteral("chronology"));
        }
        showUndoToast(
            QStringLiteral("Порядок для «%1» применён (%2 работ)")
                .arg(cleanLabel.isEmpty() ? QStringLiteral("Библиотеки") : cleanLabel)
                .arg(outcome.items.size()),
            [this, prevChrono, prevSort]() {
                if (!hasOpenProfile()) return;
                core::saveChronologyState(*store_, prevChrono);
                refreshChronologyOnly();
                if (libraryView_ != nullptr && !prevSort.isEmpty()) {
                    libraryView_->setSortBy(prevSort);
                }
            });
        return true;
    }
    return applyOrderVerifyOutcome(outcome);
}

int MainWindow::addDroppedUidsToBuilder(const QStringList& uids) {
    if (closing_ || builderView_ == nullptr || uids.isEmpty()) {
        return 0;
    }
    QHash<QString, core::Item> byUid;
    for (const core::Item& it : items_) {
        byUid.insert(it.uid, it);
    }
    QSet<QString> alreadyQueued;
    for (const core::Item& it : builderView_->queuedItems()) {
        alreadyQueued.insert(it.uid);
    }

    std::vector<core::Item> toAppend;
    QSet<QString> addedUids;
    for (const QString& uid : uids) {
        if (alreadyQueued.contains(uid) || addedUids.contains(uid)) {
            continue;
        }
        const auto itFound = byUid.constFind(uid);
        if (itFound == byUid.constEnd() || itFound->offline) {
            continue;
        }
        toAppend.push_back(itFound.value());
        addedUids.insert(uid);
    }

    if (toAppend.empty()) {
        return 0;
    }

    builderView_->loadItems(toAppend, {}, {}, /*replaceQueue=*/false);
    showUndoToast(
        QStringLiteral("Добавлено в «Сборку»: %1 гл.").arg(toAppend.size()),
        [this, addedUids]() {
            if (graphView_ != nullptr) {
        graphView_->setData(items_, series_, store_->listEdges(), store_->listMissingNodes(),
                            static_cast<int>(store_->listProposals().size()));
    }
    if (builderView_ != nullptr) {
                builderView_->removeUids(addedUids);
            }
        });
    return static_cast<int>(toAppend.size());
}

bool MainWindow::onExternalDrop(const QStringList& paths) {
    if (closing_ || !hasOpenProfile() || paths.isEmpty() || isBackgroundTaskRunning()) {
        return false;
    }

    QStringList validPaths;
    for (const QString& raw : paths) {
        QFileInfo fi(raw);
        if (fi.exists()) {
            validPaths.append(core::normalizeWinPath(fi.absoluteFilePath()));
        }
    }
    if (validPaths.isEmpty()) {
        return false;
    }

    struct DropOutcome {
        std::vector<core::Item> matched;
        QStringList mergedSources;
    };

    const QStringList currentSources = config_.sources;
    const QString target = config_.target;
    const QString appDir = core::winParentPath(store_->path());

    return runBackgroundTask(
        QStringLiteral("Чтение добавленных папок…"),
        [validPaths, currentSources, target, appDir](
            core::Store& workerStore,
            const ProgressFn& progress,
            const CheckCancelFn& check) -> std::any {
            QStringList dropRoots;
            for (const QString& p : validPaths) {
                QFileInfo fi(p);
                const QString rootPath = fi.isFile() ? core::winParentPath(p) : p;
                if (!dropRoots.contains(rootPath, Qt::CaseInsensitive)) {
                    dropRoots.append(rootPath);
                }
            }

            QStringList combinedSources = currentSources;
            for (const QString& r : dropRoots) {
                combinedSources.append(r);
            }
            const core::ValidatedDirs vd = core::validateDirs(combinedSources, target, appDir);

            const std::vector<core::Item> previous = workerStore.items();
            core::ScanOptions opts;
            opts.target = target;
            opts.appDir = appDir;
            opts.previous = previous;
            opts.fast = true;
            opts.progress = progress;
            opts.check = check;
            const core::ScanReport dropScan = core::scanLibrary(dropRoots, opts);
            check();

            auto matchesDropped = [&](const QString& itemPath) -> bool {
                const QString normItem = core::normalizeWinPath(itemPath);
                for (const QString& sel : validPaths) {
                    if (normItem.compare(sel, Qt::CaseInsensitive) == 0) {
                        return true;
                    }
                    QFileInfo sfi(sel);
                    if (sfi.isDir()) {
                        const QString prefix = sel.endsWith(QLatin1Char('\\'))
                                                   ? sel
                                                   : (sel + QLatin1Char('\\'));
                        if (normItem.startsWith(prefix, Qt::CaseInsensitive)) {
                            return true;
                        }
                    }
                }
                return false;
            };

            DropOutcome out;
            out.mergedSources = vd.roots;
            QSet<QString> matchedUids;
            for (const core::Item& it : dropScan.items) {
                if (matchesDropped(it.path)) {
                    out.matched.push_back(it);
                    matchedUids.insert(it.uid);
                }
            }

            // Persist merged items into Store without dropping existing library entries
            core::ScanReport mergedRep;
            mergedRep.errors = dropScan.errors;
            mergedRep.status = dropScan.status;
            for (const QString& root : vd.roots) {
                if (!mergedRep.status.contains(root)) {
                    mergedRep.status.insert(root, QFileInfo::exists(root));
                }
            }
            mergedRep.digestUpgrades = dropScan.digestUpgrades;
            QHash<QString, core::Item> byUid;
            for (const core::Item& it : previous) {
                byUid.insert(it.uid, it);
            }
            for (const core::Item& it : dropScan.items) {
                byUid.insert(it.uid, it);
            }
            mergedRep.items.reserve(static_cast<std::size_t>(byUid.size()));
            for (auto it = byUid.constBegin(); it != byUid.constEnd(); ++it) {
                mergedRep.items.push_back(it.value());
            }
            workerStore.saveScan(mergedRep, check);
            return out;
        },
        [this](const std::any& result) {
            if (!result.has_value()) return;
            const auto& out = std::any_cast<const DropOutcome&>(result);
            if (out.mergedSources != config_.sources) {
                config_.sources = out.mergedSources;
                if (hasOpenProfile()) {
                    store_->set(QStringLiteral("config"), core::JsonValue(config_.toJson()));
                }
            }
            refreshFromStore();
            if (!out.matched.empty() && builderView_ != nullptr) {
                // Re-resolve matched items through effective items (with aliases/edits)
                QHash<QString, core::Item> effByUid;
                for (const auto& it : items_) {
                    effByUid.insert(it.uid, it);
                }
                std::vector<core::Item> effMatched;
                for (const auto& it : out.matched) {
                    effMatched.push_back(effByUid.value(it.uid, it));
                }
                builderView_->loadItems(effMatched);
                switchTab(2);
            }
        },
        QStringLiteral("Папки добавлены в сборку"));
}

std::unique_ptr<ManualTocDialog> MainWindow::createManualTocDialog(QWidget* parent) {
    const QString initTitle = builderView_ ? builderView_->titleEdit()->text().trimmed() : QString();
    const QString initAuthor = builderView_ ? builderView_->authorEdit()->text().trimmed() : QString();
    return std::make_unique<ManualTocDialog>(
        items_, store_.get(), initTitle, initAuthor, parent ? parent : this);
}

bool MainWindow::openManualTocDialog() {
    if (closing_ || !hasOpenProfile() || builderView_ == nullptr) {
        return false;
    }
    const auto prevItems = builderView_->queuedItems();
    const QString prevTitle = builderView_->titleEdit()->text();
    const QString prevAuthor = builderView_->authorEdit()->text();

    auto dlg = createManualTocDialog(this);
    if (dlg->exec() != QDialog::Accepted || !dlg->outcome().applied) {
        return false;
    }

    const ManualTocOutcome& res = dlg->outcome();
    builderView_->loadItems(res.orderedItems, res.title, res.author, true);
    switchTab(2);

    showUndoToast(
        QStringLiteral("Применён порядок по оглавлению (%1 гл.)").arg(res.orderedItems.size()),
        [this, prevItems, prevTitle, prevAuthor]() {
            if (builderView_ == nullptr) return;
            builderView_->loadItems(prevItems, prevTitle, prevAuthor, true);
            if (prevItems.empty()) {
                builderView_->titleEdit()->setText(prevTitle);
                builderView_->authorEdit()->setText(prevAuthor);
            }
        });
    return true;
}

std::unique_ptr<BuildConfirmDialog> MainWindow::createBuildConfirmDialog(const BuildRequestPayload& payload,
                                                                         QString* errorOut,
                                                                         QWidget* parent,
                                                                         bool dryRunOnly) {
    if (builderView_ == nullptr || !hasOpenProfile()) {
        if (errorOut) *errorOut = QStringLiteral("Профиль не открыт.");
        return nullptr;
    }
    const QString appDir = core::winParentPath(store_->path());
    const auto plan = builderView_->buildDryRunPlan(appDir, errorOut);
    if (!plan.has_value()) {
        return nullptr;
    }
    return std::make_unique<BuildConfirmDialog>(*plan, payload.activePlan, dryRunOnly,
                                                parent ? parent : this);
}

bool MainWindow::previewBuild(const BuildRequestPayload& payload, QString* errorOut) {
    QString blockedReason;
    if (!requestPublish(payload.title, &blockedReason)) {
        if (errorOut) *errorOut = blockedReason;
        return false;
    }
    auto dlg = createBuildConfirmDialog(payload, errorOut, this, /*dryRunOnly=*/true);
    if (!dlg) {
        return false;
    }
    return dlg->exec() == QDialog::Accepted && dlg->wasConfirmed();
}

QString MainWindow::defaultBrowseDir(bool forTarget) const {
    if (forTarget && !config_.target.isEmpty() && QDir(config_.target).exists()) {
        return core::normalizeWinPath(config_.target);
    }
    for (const QString& src : config_.sources) {
        if (QDir(src).exists()) {
            const QString norm = core::normalizeWinPath(src);
            if (forTarget) {
                const QString parent = core::winParentPath(norm);
                return parent.isEmpty() ? norm : parent;
            }
            return norm;
        }
    }
    const QString homeLoc = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
    return core::normalizeWinPath(homeLoc.isEmpty() ? QDir::homePath() : homeLoc);
}

bool MainWindow::startBuildFromPayload(const BuildRequestPayload& payload, QString* errorOut) {
    QString blockedReason;
    if (!requestPublish(payload.title, &blockedReason)) {
        if (errorOut) *errorOut = blockedReason;
        if (toastBar_) {
            toastBar_->showMessage(blockedReason, {}, 5000);
        }
        return false;
    }
    if (closing_ || !hasOpenProfile() || builderView_ == nullptr || isBackgroundTaskRunning()) {
        if (errorOut) *errorOut = QStringLiteral("Дождитесь завершения текущей операции.");
        return false;
    }

    // If target catalog folder is not configured yet, ask once and remember it in config
    if (config_.target.trimmed().isEmpty()) {
        const QString startDir = defaultBrowseDir(/*forTarget=*/true);
        const QString chosen =
            targetPickerHook_
                ? targetPickerHook_(startDir)
                : QFileDialog::getExistingDirectory(
                      this, QStringLiteral("Куда складывать готовые сборники"), startDir);
        if (chosen.trimmed().isEmpty()) {
            return false;
        }
        try {
            const QString appDir = core::winParentPath(store_->path());
            const auto validated = core::validateDirs(config_.sources, chosen.trimmed(), appDir);
            config_.target = validated.output;
            store_->set(QStringLiteral("config"), core::JsonValue(config_.toJson()));
            restoringState_ = true;
            builderView_->setContext(items_, series_, config_, store_.get(), decisions_, &workMeta_);
            restoringState_ = false;
        } catch (const std::exception& exc) {
            const QString msg = QString::fromUtf8(exc.what());
            if (errorOut) *errorOut = msg;
            lastWorkerError_ = msg;
            emit workerErrorOccurred(msg);
            return false;
        }
    }

    const QString appDir = core::winParentPath(store_->path());
    QString planErr;
    const auto planOpt = builderView_->buildDryRunPlan(appDir, &planErr);
    if (!planOpt.has_value()) {
        if (errorOut) *errorOut = planErr;
        lastWorkerError_ = planErr;
        emit workerErrorOccurred(planErr);
        return false;
    }

    const core::JsonObject plan = *planOpt;
    const std::optional<core::JsonObject> oldActive = payload.activePlan;

    bool confirmed = false;
    if (buildConfirmHook_) {
        confirmed = buildConfirmHook_(plan, oldActive);
    } else {
        BuildConfirmDialog dlg(plan, oldActive, /*dryRunOnly=*/false, this);
        confirmed = (dlg.exec() == QDialog::Accepted && dlg.wasConfirmed());
    }
    if (!confirmed) {
        return false;
    }

    const QString title = plan.value(QStringLiteral("title")).toString();
    return runBackgroundTask(
        QStringLiteral("Сборка «%1»…").arg(title),
        [plan](core::Store& workerStore,
               const ProgressFn& progress,
               const CheckCancelFn& check) -> std::any {
            core::PublishOptions opts;
            opts.progress = progress;
            opts.check = check;
            return core::publish(workerStore, plan, opts);
        },
        [this](const std::any& res) {
            if (!res.has_value()) return;
            refreshFromStore();
            if (graphView_ != nullptr) {
        graphView_->setData(items_, series_, store_->listEdges(), store_->listMissingNodes(),
                            static_cast<int>(store_->listProposals().size()));
    }
    if (builderView_ != nullptr) {
                restoringState_ = true;
                builderView_->clearQueue();
                restoringState_ = false;
            }
            switchTab(3);
        },
        QStringLiteral("Сборник «%1» готов").arg(title));
}

bool MainWindow::editReadyPlan(const core::JsonObject& plan) {
    if (closing_ || !hasOpenProfile() || builderView_ == nullptr) {
        return false;
    }
    QHash<QString, core::Item> byPath;
    for (const core::Item& it : items_) {
        byPath.insert(core::winPathKey(it.path), it);
    }

    std::vector<core::Item> matched;
    if (const auto* inputs = plan.find(QStringLiteral("inputs")); inputs != nullptr && inputs->isArray()) {
        for (const auto& srcVal : inputs->asArray()) {
            if (!srcVal.isObject()) continue;
            const QString p = srcVal.asObject().value(QStringLiteral("path")).toString();
            const auto found = byPath.constFind(core::winPathKey(p));
            if (found != byPath.constEnd()) {
                matched.push_back(found.value());
            }
        }
    }
    if (matched.empty()) {
        return false;
    }

    const QString title = plan.value(QStringLiteral("title")).toString();
    const QString author = plan.value(QStringLiteral("author")).toString();
    const QString sid = plan.value(QStringLiteral("series")).toString();
    builderView_->loadItems(matched, title, author, /*replaceQueue=*/true, sid, plan);

    const QString ext = core::isPlanArchiveOnly(plan)
                            ? QString::fromLatin1(core::kArchiveModeCbzOnly)
                            : plan.value(QStringLiteral("archive")).toString();
    const int idx = builderView_->archiveCombo()->findData(ext);
    if (idx >= 0) {
        builderView_->archiveCombo()->setCurrentIndex(idx);
    }
    if (builderView_->exportComicInfoCheck() != nullptr) {
        builderView_->exportComicInfoCheck()->setChecked(
            plan.value(QStringLiteral("export_comic_info")).toBool(false));
    }
    switchTab(2);
    return true;
}

bool MainWindow::exportReadyPdf(const core::JsonObject& plan, const QString& target) {
    if (target.isEmpty()) return false;
    return runBackgroundTask(
        QStringLiteral("Экспорт в PDF…"),
        [plan, target](core::Store&, const ProgressFn& progress, const CheckCancelFn& check) -> std::any {
            core::exportPublishedPdf(plan, target, progress, check);
            return {};
        },
        {}, QStringLiteral("PDF сохранён • %1").arg(QFileInfo(target).fileName()));
}

bool MainWindow::openReadyPlanFolder(const core::JsonObject& plan) {
    const QString dest = core::normalizeWinPath(plan.value(QStringLiteral("dest")).toString());
    QString folderToOpen = dest;
    if (core::isPlanArchiveOnly(plan)) {
        const QString arc = core::planPublishedPath(plan);
        if (arc.isEmpty() || !QFileInfo::exists(arc)) {
            return false;
        }
        folderToOpen = core::winParentPath(arc);
    }
    if (folderToOpen.isEmpty() || !QDir(folderToOpen).exists()) {
        return false;
    }
    if (openFolderHook_) {
        return openFolderHook_(folderToOpen);
    }
    return QDesktopServices::openUrl(QUrl::fromLocalFile(folderToOpen));
}

std::unique_ptr<PageViewer> MainWindow::createReadyPlanViewer(const core::JsonObject& plan,
                                                              int startIndex,
                                                              bool preferArchive,
                                                              QString* errorOut,
                                                              QWidget* parent) {
    const auto readable = core::buildPublishedReadableItem(plan, preferArchive, errorOut);
    if (!readable.has_value()) {
        return nullptr;
    }
    auto pv = std::make_unique<PageViewer>(
        readable->item, store_.get(), startIndex, parent ? parent : this);
    pv->setChapterMap(readable->chapters);
    connect(pv.get(), &PageViewer::readingStateChanged, this, [this](const QString&) {
        if (hasOpenProfile()) {
            readingStates_ = core::loadAllReadingStates(*store_);
            if (readyView_ != nullptr) {
                readyView_->setReadingStates(readingStates_);
            }
        }
    });
    return pv;
}

bool MainWindow::openReadyPlanReader(const core::JsonObject& plan,
                                     bool preferArchive,
                                     QString* errorOut) {
    auto pv = createReadyPlanViewer(plan, /*startIndex=*/-1, preferArchive, errorOut, this);
    if (!pv) {
        return false;
    }
    pv->exec();
    return true;
}

std::unique_ptr<PhoneDialog> MainWindow::createPhoneDialog(const core::JsonObject& plan,
                                                           QWidget* parent) {
    if (closing_ || !hasOpenProfile()) {
        return nullptr;
    }
    return std::make_unique<PhoneDialog>(
        *this, plan, phoneTransportFactory_, phoneClock_, parent ? parent : this);
}

bool MainWindow::openPhoneDialog(const core::JsonObject& plan) {
    auto dlg = createPhoneDialog(plan, this);
    if (!dlg) {
        return false;
    }
    dlg->exec();
    return true;
}

bool MainWindow::rollbackReadyPlan(const core::JsonObject& plan, QString* errorOut) {
    QString blockedReason;
    if (!requestPublish(plan.value(QStringLiteral("title")).toString(), &blockedReason)) {
        if (errorOut) *errorOut = blockedReason;
        return false;
    }
    if (closing_ || !hasOpenProfile() || isBackgroundTaskRunning()) {
        return false;
    }

    core::JsonObject rbPlan;
    try {
        rbPlan = core::rollbackPlan(*store_, plan);
    } catch (const std::exception& exc) {
        const QString msg = QString::fromUtf8(exc.what());
        if (errorOut) *errorOut = msg;
        lastWorkerError_ = msg;
        emit workerErrorOccurred(msg);
        return false;
    }

    bool confirmed = false;
    if (buildConfirmHook_) {
        confirmed = buildConfirmHook_(rbPlan, plan);
    } else {
        BuildConfirmDialog dlg(rbPlan, plan, /*dryRunOnly=*/false, this);
        confirmed = (dlg.exec() == QDialog::Accepted && dlg.wasConfirmed());
    }
    if (!confirmed) {
        return false;
    }

    const QString title = rbPlan.value(QStringLiteral("title")).toString();
    return runBackgroundTask(
        QStringLiteral("Откат «%1»…").arg(title),
        [rbPlan](core::Store& workerStore,
                 const ProgressFn& progress,
                 const CheckCancelFn& check) -> std::any {
            core::PublishOptions opts;
            opts.progress = progress;
            opts.check = check;
            return core::publish(workerStore, rbPlan, opts);
        },
        [this](const std::any&) {
            refreshFromStore();
            switchTab(3);
        },
        QStringLiteral("Возвращена прошлая версия «%1»").arg(title));
}

bool MainWindow::forgetReadyPlan(const core::JsonObject& plan) {
    if (closing_ || !hasOpenProfile()) {
        return false;
    }
    const QString sid = plan.value(QStringLiteral("series")).toString();
    if (sid.isEmpty()) {
        return false;
    }
    store_->forget(sid);
    refreshFromStore();
    if (toastBar_) {
        toastBar_->showMessage(
            QStringLiteral("Сборник «%1» убран из списка (файлы на диске сохранены)")
                .arg(plan.value(QStringLiteral("title")).toString()),
            {}, 5000);
    }
    return true;
}

core::BackupCleanupResult MainWindow::cleanupReadyBackups() {
    core::BackupCleanupResult res;
    if (closing_ || !hasOpenProfile() || config_.target.isEmpty()) {
        return res;
    }
    res = core::cleanupBackups(config_.target, store_.get());
    if (readyView_ != nullptr) {
        readyView_->setBackupSummary(core::listBackups(config_.target, store_.get()));
    }
    if (toastBar_ && res.removedCount > 0) {
        toastBar_->showMessage(
            QStringLiteral("Очищено резервных копий: %1 (освобождено %2)")
                .arg(res.removedCount)
                .arg(core::humanSize(res.freedBytes)),
            {}, 5000);
    }
    return res;
}

std::unique_ptr<OrganizeDialog> MainWindow::createOrganizeDialog(QWidget* parent) {
    if (!hasOpenProfile()) {
        return nullptr;
    }
    return std::make_unique<OrganizeDialog>(
        items_, config_.sources, config_.target, core::winParentPath(store_->path()),
        store_.get(), parent ? parent : this);
}

bool MainWindow::runOrganize(const std::vector<core::OrganizeEntry>& entries,
                             const QString& targetDir,
                             QString* errorOut) {
    QString blockedReason;
    if (!requestPublish(QStringLiteral("Раскладка по папкам"), &blockedReason)) {
        if (errorOut) *errorOut = blockedReason;
        return false;
    }
    if (closing_ || !hasOpenProfile() || isBackgroundTaskRunning()) {
        return false;
    }
    const QStringList sources = config_.sources;
    const QString appDir = core::winParentPath(store_->path());
    return runBackgroundTask(
        QStringLiteral("Раскладка по папкам…"),
        [entries, sources, targetDir, appDir](
            core::Store&,
            const ProgressFn& progress,
            const CheckCancelFn& check) -> std::any {
            core::OrganizeOptions opts;
            opts.progress = progress;
            opts.check = check;
            return core::organizeEditions(entries, sources, targetDir, appDir, opts);
        },
        [this](const std::any& res) {
            if (!res.has_value()) return;
            const auto& out = std::any_cast<const core::OrganizeResult&>(res);
            if (toastBar_) {
                toastBar_->showMessage(
                    QStringLiteral("Раскладка завершена: скопировано %1, пропущено %2")
                        .arg(out.copied.size())
                        .arg(out.skipped.size()),
                    {}, 5000);
            }
        },
        QStringLiteral("Раскладка завершена"));
}

QStringList MainWindow::allowedManagedRoots() const {
    QStringList roots = config_.sources;
    if (!config_.target.trimmed().isEmpty()) {
        roots.append(config_.target);
    }
    return roots;
}

bool MainWindow::revealPathInExplorer(const QString& path) {
    return core::revealInExplorer(path, explorerHook_);
}

std::optional<core::Item> MainWindow::renameLibraryItem(const core::Item& item,
                                                        const QString& newName,
                                                        QString* errorOut) {
    if (closing_ || !hasOpenProfile()) {
        if (errorOut) *errorOut = QStringLiteral("Профиль не открыт.");
        return std::nullopt;
    }
    try {
        const core::Item updated = core::renameItemInStore(*store_, item, newName, allowedManagedRoots());
        refreshFromStore();
        return updated;
    } catch (const std::exception& exc) {
        const QString msg = QString::fromUtf8(exc.what());
        if (errorOut) *errorOut = msg;
        lastWorkerError_ = msg;
        emit workerErrorOccurred(msg);
        return std::nullopt;
    }
}

bool MainWindow::deleteLibraryItems(const std::vector<core::Item>& targetItems, QString* errorOut) {
    if (closing_ || !hasOpenProfile() || targetItems.empty()) {
        return false;
    }

    QStringList paths;
    QStringList uids;
    QSet<QString> uidSet;
    for (const core::Item& it : targetItems) {
        paths.append(it.path);
        uids.append(it.uid);
        uidSet.insert(it.uid);
    }

    const QString title = (targetItems.size() == 1)
                              ? QStringLiteral("Переместить в Корзину?")
                              : QStringLiteral("Переместить в Корзину (%1 шт.)?").arg(targetItems.size());
    const QString details = paths.join(QLatin1Char('\n')) +
                            QStringLiteral("\n\nФайлы будут отправлены в Корзину Windows (без окончательного удаления).");

    bool confirmed = false;
    if (deleteConfirmHook_) {
        confirmed = deleteConfirmHook_(title, details);
    } else {
        QMessageBox box(this);
        box.setWindowTitle(QStringLiteral("Manga Manager AI"));
        box.setTextFormat(Qt::PlainText);
        box.setText(title);
        box.setInformativeText(details);
        QPushButton* okBtn = box.addButton(QStringLiteral("В Корзину"), QMessageBox::AcceptRole);
        QPushButton* cancelBtn = box.addButton(QStringLiteral("Отмена"), QMessageBox::RejectRole);
        box.setDefaultButton(cancelBtn);
        box.exec();
        confirmed = (box.clickedButton() == okBtn);
    }
    if (!confirmed) {
        return false;
    }

    try {
        (void)core::moveToTrash(paths, allowedManagedRoots(), recycleHook_);
        store_->removeItems(uids);
        if (graphView_ != nullptr) {
        graphView_->setData(items_, series_, store_->listEdges(), store_->listMissingNodes(),
                            static_cast<int>(store_->listProposals().size()));
    }
    if (builderView_ != nullptr) {
            builderView_->removeUids(uidSet);
        }
        refreshFromStore();
        return true;
    } catch (const std::exception& exc) {
        const QString msg = QString::fromUtf8(exc.what());
        if (errorOut) *errorOut = msg;
        lastWorkerError_ = msg;
        emit workerErrorOccurred(msg);
        return false;
    }
}

bool MainWindow::deleteReadyPlan(const core::JsonObject& plan, QString* errorOut) {
    if (closing_ || !hasOpenProfile()) {
        return false;
    }
    const QString dest = core::normalizeWinPath(plan.value(QStringLiteral("dest")).toString());
    if (dest.isEmpty()) {
        return false;
    }
    QStringList paths;
    if (core::tryLstatWin(dest).has_value()) {
        paths.append(dest);
    }
    const QString ext = plan.value(QStringLiteral("archive")).toString();
    if (!ext.isEmpty()) {
        const QString arc = core::archivePath(dest, ext);
        if (core::tryLstatWin(arc).has_value()) {
            paths.append(arc);
        }
    }
    if (paths.isEmpty()) {
        return false;
    }

    const QString title = QStringLiteral("Удалить сборник «%1» в Корзину?")
                              .arg(plan.value(QStringLiteral("title")).toString());
    const QString details = paths.join(QLatin1Char('\n')) +
                            QStringLiteral("\n\nИсходные главы библиотеки останутся нетронутыми.");

    bool confirmed = false;
    if (deleteConfirmHook_) {
        confirmed = deleteConfirmHook_(title, details);
    } else {
        QMessageBox box(this);
        box.setWindowTitle(QStringLiteral("Manga Manager AI"));
        box.setTextFormat(Qt::PlainText);
        box.setText(title);
        box.setInformativeText(details);
        QPushButton* okBtn = box.addButton(QStringLiteral("В Корзину"), QMessageBox::AcceptRole);
        QPushButton* cancelBtn = box.addButton(QStringLiteral("Отмена"), QMessageBox::RejectRole);
        box.setDefaultButton(cancelBtn);
        box.exec();
        confirmed = (box.clickedButton() == okBtn);
    }
    if (!confirmed) {
        return false;
    }

    try {
        (void)core::moveToTrash(paths, allowedManagedRoots(), recycleHook_);
        store_->forget(plan.value(QStringLiteral("series")).toString());
        refreshFromStore();
        return true;
    } catch (const std::exception& exc) {
        const QString msg = QString::fromUtf8(exc.what());
        if (errorOut) *errorOut = msg;
        lastWorkerError_ = msg;
        emit workerErrorOccurred(msg);
        return false;
    }
}

void MainWindow::closeEvent(QCloseEvent* event) {
    persistLibraryUiState();
    closing_ = true;
    ++profileGeneration_;
    emit phoneAccessPolicyChanged();
    stopAndDetachWorkers(true);
    if (store_) {
        store_->close();
        store_.reset();
    }
    QMainWindow::closeEvent(event);
}

void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event != nullptr && event->type() == QEvent::ActivationChange) {
        if (closing_ || !hasOpenProfile()) {
            return;
        }
        if (isActiveWindow()) {
            updateConflictingCommands();
        }
    }
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event != nullptr && event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
        return;
    }
    QMainWindow::dragEnterEvent(event);
}

void MainWindow::dragMoveEvent(QDragMoveEvent* event) {
    if (event != nullptr && event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
        return;
    }
    QMainWindow::dragMoveEvent(event);
}

void MainWindow::dropEvent(QDropEvent* event) {
    if (event != nullptr && event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
        QStringList paths;
        for (const QUrl& u : event->mimeData()->urls()) {
            if (u.isLocalFile()) {
                paths.append(u.toLocalFile());
            }
        }
        if (!paths.isEmpty()) {
            onExternalDrop(paths);
        }
        event->acceptProposedAction();
        return;
    }
    QMainWindow::dropEvent(event);
}

}  // namespace mma::ui
