#pragma once

#include "core/models.hpp"
#include "core/reading_state.hpp"
#include "core/storage.hpp"
#include "ui/reader_session.hpp"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFrame>
#include <QHash>
#include <QImage>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QRect>
#include <QScrollArea>
#include <QSet>
#include <QSize>
#include <QSpinBox>
#include <QStackedWidget>
#include <QString>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace mma::ui {

inline constexpr int kSlideshowMinSec = 1;
inline constexpr int kSlideshowMaxSec = 600;
inline constexpr double kZoomMin = 0.5;
inline constexpr double kZoomMax = 4.0;
inline constexpr double kZoomStep = 0.25;
inline constexpr double kWideAspectThreshold = 1.15;

enum class ReaderMode {
    SinglePage = 0,
    TwoPageRtl = 1,
    WebtoonStrip = 2,
};

/// Compute reversible crop rectangle trimming uniform white or black outer borders in memory
/// (never touches files on disk; falls back to full rect if borders are non-uniform or artwork would be over-cropped).
QRect computeBorderCropRect(const QImage& image);
QImage applyBorderCrop(const QImage& image);

struct SpreadPair {
    int rightPage = -1;  ///< Earlier page in RTL manga reading order (displayed on the RIGHT).
    int leftPage = -1;   ///< Later page in RTL manga reading order (displayed on the LEFT), or -1 if solo.

    bool isTwoPage() const noexcept { return rightPage >= 0 && leftPage >= 0; }
    bool contains(int pageIndex) const noexcept { return pageIndex == rightPage || pageIndex == leftPage; }
    bool operator==(const SpreadPair& other) const = default;
};

/// Partition `0..pageCount-1` into RTL manga spreads, keeping cover solo (if enabled),
/// landscape wide scans (`width > height * 1.15`) solo, and any odd trailing page solo.
std::vector<SpreadPair> buildRtlSpreads(int pageCount,
                                        bool coverSolo,
                                        const std::function<bool(int)>& isWidePage);

/// Find the index in `spreads` containing `pageIndex` (or 0 if empty).
int findSpreadIndexForPage(const std::vector<SpreadPair>& spreads, int pageIndex) noexcept;

/// Fast manga page reader powered by `ReaderSession`:
/// - Single open archive per session, bounded LRU cache, background neighbor preloading, stale-frame guard (D05)
/// - Full keyboard/mouse navigation (F11/F/dblclick fullscreen, H hide chrome, Esc layered unwind,
///   PageUp/PageDown, arrows, Space, Home/End, mouse wheel) and slideshow 1..600s + loop + persistence (D06).
class PageViewer : public QDialog {
    Q_OBJECT

public:
    /// Pass `startIndex < 0` to automatically restore last saved position by UID & page identifier (D08).
    PageViewer(const core::Item& item,
               core::Store* store = nullptr,
               int startIndex = 0,
               QWidget* parent = nullptr);
    ~PageViewer() override;

    int currentIndex() const noexcept { return index_; }
    int pageCount() const noexcept { return static_cast<int>(item_.pages.size()); }
    quint64 renderGeneration() const noexcept { return renderGeneration_; }
    int staleFramesIgnored() const noexcept { return staleFramesIgnored_; }
    bool lastPageLoadedOk() const noexcept { return lastFrameOk_; }
    QString lastErrorText() const { return lastErrorText_; }
    const QImage& displayedImage() const noexcept { return displayedImage_; }
    QSize displayedOriginalSize() const noexcept { return displayedOriginalSize_; }

    ReaderSession* session() const noexcept { return session_.get(); }

    void go(int pageIndex);
    void step(int delta);
    void reloadCurrentPage();

    /// Fullscreen & chrome bar visibility controls (D06).
    void toggleFullscreen();
    void toggleChrome();
    bool isChromeHidden() const noexcept { return chromeHidden_; }

    /// Slideshow controls & persistence (1..600 seconds + loop).
    int slideshowDelaySeconds() const;
    void setSlideshowDelaySeconds(int seconds);
    void startSlideshow();
    void stopSlideshow(bool finished = false);
    void toggleSlideshow();
    void onSlideshowTick();
    bool isSlideshowActive() const noexcept { return slideshowActive_; }
    int slideshowTimerIntervalMs() const noexcept { return slideTimer_ ? slideTimer_->interval() : 0; }

    /// Reading progress, bookmarks, favorite & next chapter controls (D08).
    bool isFavorite() const noexcept { return readingState_.favorite; }
    void toggleFavorite();
    bool isCurrentPageBookmarked() const;
    bool toggleBookmarkOnCurrentPage(const QString& label = {});
    const std::vector<core::BookmarkEntry>& bookmarks() const noexcept { return readingState_.bookmarks; }
    std::vector<int> resolvedBookmarkPageIndices() const;
    bool jumpToBookmark(int bookmarkIdx);

    void setNextChapter(const std::optional<core::Item>& nextItem);
    const std::optional<core::Item>& nextChapter() const noexcept { return nextChapter_; }
    const std::optional<core::Item>& pendingNextChapter() const noexcept { return pendingNextChapter_; }
    void openNextChapter();

    /// Optional published collection chapter map (E11: chapters & content-bound progress).
    void setChapterMap(const std::vector<core::PublishedChapterSpan>& chapters);
    const std::vector<core::PublishedChapterSpan>& chapterMap() const noexcept { return chapters_; }
    int currentChapterIndex() const noexcept;
    QComboBox* chapterComboBox() const noexcept { return chapterCombo_; }

    /// Zoom & reading mode controls (D09: Ctrl+wheel single-page zoom, RTL two-page spread;
    /// D10: vertical Webtoon strip with lazy loading + reversible auto-crop in View menu).
    ReaderMode readerMode() const noexcept { return readerMode_; }
    void setReaderMode(ReaderMode mode);
    bool coverSolo() const noexcept { return coverSolo_; }
    void setCoverSolo(bool solo);
    bool isAutoCropEnabled() const noexcept { return autoCropEnabled_; }
    void setAutoCropEnabled(bool enabled);
    double zoomFactor() const noexcept { return zoomFactor_; }
    void setZoomFactor(double factor);
    void adjustZoom(double delta);
    void resetZoom();
    bool isPageWide(int pageIndex);
    std::vector<SpreadPair> computeSpreads();
    SpreadPair currentSpread();

    /// Webtoon strip inspection helpers (D10).
    QSet<int> webtoonLoadedPages() const { return webtoonLoadedPages_; }
    int webtoonDecodedCount() const noexcept { return webtoonDecodedCount_; }
    void scrollWebtoonToPage(int pageIndex);

    /// Test helper: simulate a late async frame delivery with an explicit generation.
    bool deliverFrame(const LoadedPageFrame& frame);

    QWidget* topBar() const noexcept { return topBar_; }
    QWidget* bottomBar() const noexcept { return bottomBar_; }
    QStackedWidget* viewStack() const noexcept { return viewStack_; }
    QScrollArea* canvasScrollArea() const noexcept { return canvasScroll_; }
    QScrollArea* webtoonScrollArea() const noexcept { return webtoonScroll_; }
    QLabel* canvasLabel() const noexcept { return canvas_; }
    QLabel* counterLabel() const noexcept { return counter_; }
    QLabel* fileHintLabel() const noexcept { return fileHint_; }
    QLabel* slideBadgeLabel() const noexcept { return slideBadge_; }
    QComboBox* modeComboBox() const noexcept { return modeCombo_; }
    QCheckBox* coverSoloCheckBox() const noexcept { return coverSoloCheck_; }
    QPushButton* viewMenuButton() const noexcept { return btnViewMenu_; }
    QAction* autoCropAction() const noexcept { return autoCropAction_; }
    QPushButton* zoomResetButton() const noexcept { return btnZoomReset_; }
    QComboBox* delayPresetCombo() const noexcept { return delayPreset_; }
    QSpinBox* delaySpinBox() const noexcept { return delaySpin_; }
    QCheckBox* loopCheckBox() const noexcept { return loopCheck_; }
    QPushButton* slideshowButton() const noexcept { return btnSlideshow_; }
    QPushButton* fullscreenButton() const noexcept { return btnFullscreen_; }
    QPushButton* hideBarsButton() const noexcept { return btnHideBars_; }
    QPushButton* favoriteButton() const noexcept { return btnFavorite_; }
    QPushButton* bookmarkButton() const noexcept { return btnBookmark_; }
    QPushButton* bookmarksListButton() const noexcept { return btnBookmarksList_; }
    QFrame* nextChapterBanner() const noexcept { return nextChapterBanner_; }
    QPushButton* nextChapterButton() const noexcept { return btnNextChapter_; }

signals:
    void readingStateChanged(const QString& uid);
    void nextChapterRequested(const core::Item& nextItem);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    int currentDecodeSide() const;
    QSize probePageSize(int pageIndex);
    QImage maybeCrop(const QImage& img) const;
    void renderCurrentPage(bool asyncLoad = false);
    void renderSpreadPage();
    void ensureWebtoonBuilt();
    void relayoutWebtoonForWidth();
    void updateWebtoonVisiblePages();
    void clearWebtoonLoadedPixmaps();
    void applyScaledPixmap();
    void syncZoomUi();
    void syncViewMenuUi();
    void syncFullscreenUi();
    void savePrefs();
    void persistReadingPosition();
    void syncReadingStateUi();
    void showBookmarksMenu();
    void applyDelayChange();
    void showCanvasContextMenu(const QPoint& pos);

    core::Item item_;
    core::Store* store_ = nullptr;
    core::ReadingProgress readingState_;
    std::vector<core::PublishedChapterSpan> chapters_;
    std::optional<core::Item> nextChapter_;
    std::optional<core::Item> pendingNextChapter_;
    int index_ = 0;
    ReaderMode readerMode_ = ReaderMode::SinglePage;
    bool coverSolo_ = true;
    bool autoCropEnabled_ = false;
    double zoomFactor_ = 1.0;
    QHash<int, QSize> pageSizeCache_;
    QHash<int, bool> widePageCache_;
    bool webtoonBuilt_ = false;
    bool webtoonUpdatingScroll_ = false;
    int webtoonLastWidth_ = 0;
    int webtoonDecodedCount_ = 0;
    QSet<int> webtoonLoadedPages_;
    std::vector<QLabel*> webtoonSlots_;
    bool closing_ = false;
    bool chromeHidden_ = false;
    bool slideshowActive_ = false;
    quint64 renderGeneration_ = 1;
    int staleFramesIgnored_ = 0;
    bool lastFrameOk_ = false;
    QString lastErrorText_;
    QImage displayedImage_;
    QSize displayedOriginalSize_;

    std::unique_ptr<ReaderSession> session_;
    QTimer* slideTimer_ = nullptr;

    QVBoxLayout* rootLayout_ = nullptr;
    QWidget* topBar_ = nullptr;
    QWidget* bottomBar_ = nullptr;
    QLabel* header_ = nullptr;
    QComboBox* chapterCombo_ = nullptr;
    QLabel* counter_ = nullptr;
    QLabel* slideBadge_ = nullptr;
    QStackedWidget* viewStack_ = nullptr;
    QScrollArea* canvasScroll_ = nullptr;
    QScrollArea* webtoonScroll_ = nullptr;
    QWidget* webtoonContainer_ = nullptr;
    QVBoxLayout* webtoonLayout_ = nullptr;
    QLabel* canvas_ = nullptr;
    QLabel* fileHint_ = nullptr;
    QComboBox* modeCombo_ = nullptr;
    QCheckBox* coverSoloCheck_ = nullptr;
    QPushButton* btnViewMenu_ = nullptr;
    QMenu* viewMenu_ = nullptr;
    QAction* autoCropAction_ = nullptr;
    QPushButton* btnZoomReset_ = nullptr;
    QPushButton* btnFullscreen_ = nullptr;
    QPushButton* btnHideBars_ = nullptr;
    QPushButton* btnFavorite_ = nullptr;
    QPushButton* btnBookmark_ = nullptr;
    QPushButton* btnBookmarksList_ = nullptr;
    QFrame* nextChapterBanner_ = nullptr;
    QLabel* nextChapterLabel_ = nullptr;
    QPushButton* btnNextChapter_ = nullptr;
    QPushButton* btnFirst_ = nullptr;
    QPushButton* btnPrev_ = nullptr;
    QPushButton* btnNext_ = nullptr;
    QPushButton* btnLast_ = nullptr;
    QPushButton* btnSlideshow_ = nullptr;
    QComboBox* delayPreset_ = nullptr;
    QSpinBox* delaySpin_ = nullptr;
    QCheckBox* loopCheck_ = nullptr;
};

/// Side-by-side Seam Viewer showing the last page of `firstItem` next to the first page of `secondItem`
/// with per-pane stepping so users can verify chapter transitions visually.
class SeamViewer : public QDialog {
    Q_OBJECT

public:
    SeamViewer(const core::Item& firstItem,
               const core::Item& secondItem,
               QWidget* parent = nullptr);

    void stepLeft(int delta);
    void stepRight(int delta);
    int leftIndex() const noexcept { return leftIdx_; }
    int rightIndex() const noexcept { return rightIdx_; }
    bool leftImageLoaded() const noexcept { return leftLoaded_; }
    bool rightImageLoaded() const noexcept { return rightLoaded_; }
    QLabel* leftTitleLabel() const noexcept { return leftTitle_; }
    QLabel* rightTitleLabel() const noexcept { return rightTitle_; }
    QLabel* leftCanvas() const noexcept { return leftCanvas_; }
    QLabel* rightCanvas() const noexcept { return rightCanvas_; }

private:
    void renderBoth();

    core::Item leftItem_;
    core::Item rightItem_;
    int leftIdx_ = 0;
    int rightIdx_ = 0;
    bool leftLoaded_ = false;
    bool rightLoaded_ = false;
    QLabel* leftTitle_ = nullptr;
    QLabel* rightTitle_ = nullptr;
    QLabel* leftMeta_ = nullptr;
    QLabel* rightMeta_ = nullptr;
    QLabel* leftCanvas_ = nullptr;
    QLabel* rightCanvas_ = nullptr;
};

}  // namespace mma::ui
