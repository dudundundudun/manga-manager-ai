#include "ui/style_search_dialog.hpp"

#include "core/image_analysis.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QHBoxLayout>
#include <QIcon>
#include <QPixmap>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace mma::ui {
namespace {

QIcon buildStyleThumbnail(const core::Item& item, int pageIndex) {
    const int idx = std::clamp(pageIndex, 0, std::max(0, static_cast<int>(item.pages.size()) - 1));
    const core::DecodedPageImage decoded = core::decodePageImage(item, idx, 180);
    if (!decoded.ok || decoded.image.isNull()) {
        return svgIcon(QStringLiteral("book"));
    }
    const QPixmap scaled = QPixmap::fromImage(decoded.image)
                               .scaled(88, 124, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return QIcon(scaled);
}

}  // namespace

StyleSearchDialog::StyleSearchDialog(core::Store& store,
                                     const QString& moduleDir,
                                     const core::Item& queryItem,
                                     const std::vector<core::Item>& libraryItems,
                                     core::SiglipEmbedPageFn embedFn,
                                     QWidget* parent)
    : QDialog(parent),
      store_(store),
      moduleDir_(moduleDir),
      queryItem_(queryItem),
      libraryItems_(libraryItems),
      embedFn_(std::move(embedFn)) {
    const QString title = queryItem_.title.isEmpty() ? core::winFileName(queryItem_.path) : queryItem_.title;
    setWindowTitle(QStringLiteral("Похожая рисовка · %1").arg(title));
    resize(780, 580);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);

    layout->addWidget(makeLabel(
        QStringLiteral("Найти похожую рисовку: %1").arg(title), QStringLiteral("title"), false, this));

    statusLabel_ = makeLabel(
        QStringLiteral("SigLIP 2 сравнивает внутренние страницы и исключает копии текущей работы."),
        QStringLiteral("muted"), true, this);
    statusLabel_->setTextFormat(Qt::PlainText);
    layout->addWidget(statusLabel_);

    resultsList_ = new QListWidget(this);
    resultsList_->setViewMode(QListView::ListMode);
    resultsList_->setIconSize(QSize(88, 124));
    resultsList_->setSpacing(6);
    resultsList_->setUniformItemSizes(false);
    resultsList_->setWordWrap(true);
    layout->addWidget(resultsList_, 1);

    auto* btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    reindexBtn_ = makeButton(
        QStringLiteral("Пересчитать признаки"),
        [this]() { (void)runSearch(/*forceRecompute=*/true); },
        QStringLiteral("scan"), QStringLiteral("flat"),
        QStringLiteral("Переиндексировать внутренние страницы всех работ"), this);
    btnRow->addWidget(reindexBtn_);
    btnRow->addStretch(1);

    openBtn_ = makeButton(
        QStringLiteral("Открыть в читалке"),
        [this]() {
            const int row = resultsList_->currentRow();
            if (row >= 0 && static_cast<std::size_t>(row) < lastResult_.hits.size()) {
                selectedToOpen_ = lastResult_.hits[static_cast<std::size_t>(row)].item;
                accept();
            }
        },
        QStringLiteral("book"), QStringLiteral("primary"), {}, this);
    openBtn_->setEnabled(false);
    btnRow->addWidget(openBtn_);

    btnRow->addWidget(makeButton(
        QStringLiteral("Закрыть"), [this]() { reject(); }, {}, QStringLiteral("flat"), {}, this));
    layout->addLayout(btnRow);

    connect(resultsList_, &QListWidget::currentRowChanged, this, [this](int row) {
        openBtn_->setEnabled(row >= 0 && static_cast<std::size_t>(row) < lastResult_.hits.size());
    });
    connect(resultsList_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        if (openBtn_->isEnabled()) openBtn_->click();
    });
}

bool StyleSearchDialog::runSearch(bool forceRecompute) {
    core::StyleSearchOptions opts;
    opts.forceRecompute = forceRecompute;
    lastResult_ = core::findSimilarStyleWorks(store_, moduleDir_, queryItem_, libraryItems_, opts, {}, embedFn_);
    populateResults();
    return lastResult_.ok;
}

void StyleSearchDialog::populateResults() {
    resultsList_->clear();
    openBtn_->setEnabled(false);

    if (!lastResult_.ok) {
        statusLabel_->setText(QStringLiteral("Поиск похожей рисовки недоступен: %1").arg(lastResult_.error));
        return;
    }

    statusLabel_->setText(
        QStringLiteral("SigLIP 2 (%1) · найдено: %2 · исключено копий: %3 · новых: %4, пересчитано: %5, из кеша: %6")
            .arg(lastResult_.activeProvider.isEmpty() ? QStringLiteral("локально") : lastResult_.activeProvider)
            .arg(lastResult_.hits.size())
            .arg(lastResult_.excludedCopiesCount)
            .arg(lastResult_.stats.indexedNew)
            .arg(lastResult_.stats.recomputedStale)
            .arg(lastResult_.stats.reusedCached));

    if (lastResult_.hits.empty()) {
        resultsList_->addItem(QStringLiteral("Похожих работ в библиотеке не найдено."));
        return;
    }

    for (std::size_t i = 0; i < lastResult_.hits.size(); ++i) {
        const auto& hit = lastResult_.hits[i];
        const QString title = hit.item.title.isEmpty() ? core::winFileName(hit.item.path) : hit.item.title;
        const QString author = hit.item.author.isEmpty() ? QStringLiteral("Без автора") : hit.item.author;
        const QString text = QStringLiteral("#%1  %2\nАвтор: %3  ·  %4 стр.\n%5")
                                 .arg(i + 1)
                                 .arg(title, author)
                                 .arg(hit.item.pages.size())
                                 .arg(hit.reason);
        auto* li = new QListWidgetItem(buildStyleThumbnail(hit.item, hit.previewPageIndex), text);
        li->setData(Qt::UserRole, hit.item.uid);
        li->setSizeHint(QSize(0, 134));
        resultsList_->addItem(li);
    }
    resultsList_->setCurrentRow(0);
}

}  // namespace mma::ui
