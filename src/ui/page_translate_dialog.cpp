#include "ui/page_translate_dialog.hpp"

#include "core/image_analysis.hpp"
#include "core/scanner.hpp"
#include "core/smart_vision.hpp"
#include "core/win_paths.hpp"
#include "ui/style.hpp"

#include <QHBoxLayout>
#include <QPixmap>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QVBoxLayout>

namespace mma::ui {

PageTranslateDialog::PageTranslateDialog(core::Store& store,
                                         const QString& moduleDir,
                                         const core::Item& item,
                                         int pageIndex,
                                         core::FullPageTranslateOptions options,
                                         core::LocalPagePipelineFns localFns,
                                         QWidget* parent)
    : QDialog(parent),
      store_(store),
      moduleDir_(moduleDir),
      item_(item),
      pageIndex_(pageIndex),
      options_(std::move(options)),
      localFns_(std::move(localFns)) {
    setWindowTitle(QStringLiteral("Перевод страницы целиком · стр. %1").arg(pageIndex_ + 1));
    resize(1040, 700);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    auto* topRow = new QHBoxLayout();
    topRow->setSpacing(8);
    topRow->addWidget(makeLabel(QStringLiteral("Язык оригинала:"), QStringLiteral("muted"), false, this));
    langCombo_ = new QComboBox(this);
    langCombo_->addItem(QStringLiteral("Японский (JA)"), QStringLiteral("ja"));
    langCombo_->addItem(QStringLiteral("Английский (EN)"), QStringLiteral("en"));
    const int langIdx = langCombo_->findData(options_.sourceLang);
    if (langIdx >= 0) langCombo_->setCurrentIndex(langIdx);
    topRow->addWidget(langCombo_);

    topRow->addWidget(makeLabel(QStringLiteral("Порядок чтения:"), QStringLiteral("muted"), false, this));
    orderCombo_ = new QComboBox(this);
    orderCombo_->addItem(QStringLiteral("Справа налево (манга)"), true);
    orderCombo_->addItem(QStringLiteral("Слева направо"), false);
    orderCombo_->setCurrentIndex(options_.rightToLeft ? 0 : 1);
    topRow->addWidget(orderCombo_);

    showOverlayCheck_ = new QCheckBox(QStringLiteral("Показать перевод в облачках"), this);
    showOverlayCheck_->setChecked(true);
    topRow->addWidget(showOverlayCheck_);

    topRow->addStretch(1);
    translateBtn_ = makeButton(
        QStringLiteral("Перевести страницу"),
        [this]() { (void)runFullTranslation(/*forceRefresh=*/false); },
        QStringLiteral("sparkle"), QStringLiteral("primary"), {}, this);
    topRow->addWidget(translateBtn_);
    root->addLayout(topRow);

    statusLabel_ = makeLabel(
        QStringLiteral("Сначала проверяется Miko, при отсутствии нужных функций — локальный конвейер. Оригинал на диске не меняется."),
        QStringLiteral("muted"), true, this);
    statusLabel_->setTextFormat(Qt::PlainText);
    root->addWidget(statusLabel_);

    auto* splitter = new QSplitter(Qt::Horizontal, this);

    // Left pane: page image with translated speech-bubble overlay
    auto* previewScroll = new QScrollArea(splitter);
    previewScroll->setWidgetResizable(true);
    previewScroll->setAlignment(Qt::AlignCenter);
    previewLabel_ = new QLabel(previewScroll);
    previewLabel_->setAlignment(Qt::AlignCenter);
    previewLabel_->setMinimumSize(360, 480);
    previewScroll->setWidget(previewLabel_);
    splitter->addWidget(previewScroll);

    // Right pane: ordered bubbles + editable OCR + Russian translation
    auto* rightPane = new QWidget(splitter);
    auto* rightL = new QVBoxLayout(rightPane);
    rightL->setContentsMargins(6, 0, 0, 0);
    rightL->setSpacing(8);

    rightL->addWidget(makeLabel(QStringLiteral("Найденные реплики (в порядке чтения)"), QStringLiteral("section"), false, rightPane));
    bubblesList_ = new QListWidget(rightPane);
    rightL->addWidget(bubblesList_, 2);

    rightL->addWidget(makeLabel(QStringLiteral("Распознанный текст (можно исправить):"), QStringLiteral("muted"), false, rightPane));
    ocrEdit_ = new QPlainTextEdit(rightPane);
    ocrEdit_->setFixedHeight(86);
    rightL->addWidget(ocrEdit_);

    retranslateBubbleBtn_ = makeButton(
        QStringLiteral("Исправить распознавание и переперевести"),
        [this]() { (void)applySelectedOcrCorrection(); },
        QStringLiteral("edit"), QStringLiteral("flat"), {}, rightPane);
    retranslateBubbleBtn_->setEnabled(false);
    rightL->addWidget(retranslateBubbleBtn_, 0, Qt::AlignLeft);

    rightL->addWidget(makeLabel(QStringLiteral("Перевод на русский (в границах облачка):"), QStringLiteral("muted"), false, rightPane));
    translationView_ = new QPlainTextEdit(rightPane);
    translationView_->setReadOnly(true);
    translationView_->setFixedHeight(86);
    rightL->addWidget(translationView_);

    splitter->addWidget(rightPane);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);

    auto* footer = new QHBoxLayout();
    footer->addStretch(1);
    footer->addWidget(makeButton(
        QStringLiteral("Закрыть"), [this]() { accept(); }, {}, QStringLiteral("flat"), {}, this));
    root->addLayout(footer);

    connect(bubblesList_, &QListWidget::currentRowChanged, this, [this](int row) { onBubbleRowChanged(row); });
    connect(showOverlayCheck_, &QCheckBox::toggled, this, [this](bool) { refreshPreviewPixmap(); });

    loadOriginalPage();
    refreshPreviewPixmap();
}

void PageTranslateDialog::loadOriginalPage() {
    if (item_.offline || pageIndex_ < 0 || static_cast<std::size_t>(pageIndex_) >= item_.pages.size()) return;
    try {
        const QByteArray raw =
            core::readPageBytes(item_.path, item_.pages[static_cast<std::size_t>(pageIndex_)].name, item_.isArchive);
        const auto dec = core::decodeImageBytes(raw, 4096);
        if (dec.ok && !dec.image.isNull()) {
            originalImage_ = dec.image;
        }
    } catch (...) {
    }
}

bool PageTranslateDialog::runFullTranslation(bool forceRefresh) {
    options_.sourceLang = langCombo_->currentData().toString();
    options_.rightToLeft = orderCombo_->currentData().toBool();
    options_.forceRefresh = forceRefresh;

    result_ = core::translatePageFull(store_, moduleDir_, item_, pageIndex_, options_, localFns_);
    if (!result_.ok) {
        statusLabel_->setText(QStringLiteral("Перевод страницы недоступен: %1").arg(result_.error));
        return false;
    }
    refreshUiFromResult();
    return true;
}

bool PageTranslateDialog::applySelectedOcrCorrection() {
    const int row = bubblesList_->currentRow();
    if (row < 0 || static_cast<std::size_t>(row) >= result_.bubbles.size()) return false;
    QString err;
    const bool ok = core::editBubbleOcrAndRetranslate(
        store_, item_, pageIndex_, options_, result_, row, ocrEdit_->toPlainText(), localFns_, {}, &err);
    if (!ok) {
        statusLabel_->setText(QStringLiteral("Не удалось переперевести реплику: %1").arg(err));
        return false;
    }
    refreshUiFromResult();
    bubblesList_->setCurrentRow(row);
    statusLabel_->setText(
        QStringLiteral("Распознавание реплики #%1 исправлено и перепереведено; наложение в облачке обновлено.")
            .arg(row + 1));
    return true;
}

void PageTranslateDialog::refreshUiFromResult() {
    const QSignalBlocker b(bubblesList_);
    bubblesList_->clear();
    for (const auto& bubble : result_.bubbles) {
        const QString badge = bubble.ocrEditedByUser ? QStringLiteral(" [исправлено]") : QString();
        bubblesList_->addItem(
            QStringLiteral("#%1  %2  →  %3%4")
                .arg(bubble.order)
                .arg(bubble.ocrText.left(32), bubble.translatedText.left(40), badge));
    }

    if (!originalImage_.isNull()) {
        renderedImage_ = core::renderTranslatedPageOverlay(originalImage_, result_.bubbles, /*drawOrderBadges=*/true);
    }
    refreshPreviewPixmap();

    statusLabel_->setText(
        QStringLiteral("Готово (%1%2) · реплик: %3 · время: %4 мс")
            .arg(result_.backendUsed,
                 result_.cached ? QStringLiteral(", из кеша") : QString())
            .arg(result_.bubbles.size())
            .arg(result_.timings.totalMs, 0, 'f', 1));

    if (!result_.bubbles.empty()) {
        bubblesList_->setCurrentRow(0);
        onBubbleRowChanged(0);
    } else {
        ocrEdit_->clear();
        translationView_->clear();
        retranslateBubbleBtn_->setEnabled(false);
    }
}

void PageTranslateDialog::refreshPreviewPixmap() {
    const QImage& shown = (showOverlayCheck_->isChecked() && !renderedImage_.isNull())
                              ? renderedImage_
                              : originalImage_;
    if (shown.isNull()) {
        previewLabel_->setText(QStringLiteral("Страница недоступна."));
        return;
    }
    const QPixmap pm = QPixmap::fromImage(shown).scaled(
        520, 620, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    previewLabel_->setPixmap(pm);
}

void PageTranslateDialog::onBubbleRowChanged(int row) {
    if (row < 0 || static_cast<std::size_t>(row) >= result_.bubbles.size()) {
        retranslateBubbleBtn_->setEnabled(false);
        return;
    }
    const auto& b = result_.bubbles[static_cast<std::size_t>(row)];
    ocrEdit_->setPlainText(b.ocrText);
    translationView_->setPlainText(b.translatedText);
    retranslateBubbleBtn_->setEnabled(true);
}

void showFullPageTranslateDialog(QWidget* parent, core::Store* store, const core::Item& item, int pageIndex) {
    if (!store || store->isClosed() || item.offline || item.pages.empty()) return;
    const QString profileDir = core::winParentPath(store->path());
    const QString modDir = core::smartVisionModuleDir(profileDir);
    core::FullPageTranslateOptions opts;
    opts.mikoPort = 8000;
    PageTranslateDialog dlg(*store, modDir, item, pageIndex, opts, {}, parent);
    (void)dlg.runFullTranslation(false);
    dlg.exec();
}

}  // namespace mma::ui
