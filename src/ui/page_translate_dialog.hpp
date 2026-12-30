#pragma once

#include "core/models.hpp"
#include "core/page_translate.hpp"
#include "core/storage.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>

namespace mma::ui {

/// Interactive full-page translation dialog (J09):
/// tries Miko first, falls back to local comic-text-detector + manga-ocr + local LLM,
/// displays bubbles in reading order, lets the user correct OCR and re-translate a single bubble,
/// and renders translations strictly inside each speech bubble's bounds.
class PageTranslateDialog : public QDialog {
    Q_OBJECT

public:
    PageTranslateDialog(core::Store& store,
                        const QString& moduleDir,
                        const core::Item& item,
                        int pageIndex,
                        core::FullPageTranslateOptions options = {},
                        core::LocalPagePipelineFns localFns = {},
                        QWidget* parent = nullptr);

    /// Execute full-page translation (Miko first -> local fallback) and update preview & bubble list.
    bool runFullTranslation(bool forceRefresh = false);

    /// Apply corrected OCR text for the currently selected bubble, re-translate it, and refresh overlay.
    bool applySelectedOcrCorrection();

    const core::FullPageTranslationResult& result() const noexcept { return result_; }
    const QImage& originalPageImage() const noexcept { return originalImage_; }
    const QImage& renderedOverlayImage() const noexcept { return renderedImage_; }

    QLabel* statusLabel() const noexcept { return statusLabel_; }
    QLabel* previewLabel() const noexcept { return previewLabel_; }
    QComboBox* langCombo() const noexcept { return langCombo_; }
    QComboBox* orderCombo() const noexcept { return orderCombo_; }
    QCheckBox* showOverlayCheck() const noexcept { return showOverlayCheck_; }
    QListWidget* bubblesList() const noexcept { return bubblesList_; }
    QPlainTextEdit* ocrEdit() const noexcept { return ocrEdit_; }
    QPlainTextEdit* translationView() const noexcept { return translationView_; }
    QPushButton* translateButton() const noexcept { return translateBtn_; }
    QPushButton* retranslateBubbleButton() const noexcept { return retranslateBubbleBtn_; }

private:
    void loadOriginalPage();
    void refreshUiFromResult();
    void refreshPreviewPixmap();
    void onBubbleRowChanged(int row);

    core::Store& store_;
    QString moduleDir_;
    core::Item item_;
    int pageIndex_ = 0;
    core::FullPageTranslateOptions options_;
    core::LocalPagePipelineFns localFns_;
    core::FullPageTranslationResult result_;
    QImage originalImage_;
    QImage renderedImage_;

    QLabel* statusLabel_ = nullptr;
    QLabel* previewLabel_ = nullptr;
    QComboBox* langCombo_ = nullptr;
    QComboBox* orderCombo_ = nullptr;
    QCheckBox* showOverlayCheck_ = nullptr;
    QListWidget* bubblesList_ = nullptr;
    QPlainTextEdit* ocrEdit_ = nullptr;
    QPlainTextEdit* translationView_ = nullptr;
    QPushButton* translateBtn_ = nullptr;
    QPushButton* retranslateBubbleBtn_ = nullptr;
};

/// Open the full-page translation dialog for a page in PageViewer.
void showFullPageTranslateDialog(QWidget* parent, core::Store* store, const core::Item& item, int pageIndex);

}  // namespace mma::ui
