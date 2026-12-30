#pragma once

#include "core/models.hpp"
#include "core/storage.hpp"
#include "core/style_search.hpp"

#include <QDialog>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>

#include <optional>
#include <vector>

namespace mma::ui {

/// Ranked visual style similarity results dialog (J07, SigLIP 2 internal pages)
/// showing decoded page thumbnails, cosine similarity, and excluding copies of the query work.
class StyleSearchDialog : public QDialog {
    Q_OBJECT

public:
    StyleSearchDialog(core::Store& store,
                      const QString& moduleDir,
                      const core::Item& queryItem,
                      const std::vector<core::Item>& libraryItems,
                      core::SiglipEmbedPageFn embedFn = {},
                      QWidget* parent = nullptr);

    /// Run offline SigLIP 2 indexing (reusing fresh features / recomputing stale ones) and populate ranked results.
    bool runSearch(bool forceRecompute = false);

    const core::StyleSearchResult& lastResult() const noexcept { return lastResult_; }
    std::optional<core::Item> selectedItemToOpen() const { return selectedToOpen_; }

    QLabel* statusLabel() const noexcept { return statusLabel_; }
    QListWidget* resultsList() const noexcept { return resultsList_; }
    QPushButton* openButton() const noexcept { return openBtn_; }
    QPushButton* reindexButton() const noexcept { return reindexBtn_; }

private:
    void populateResults();

    core::Store& store_;
    QString moduleDir_;
    core::Item queryItem_;
    std::vector<core::Item> libraryItems_;
    core::SiglipEmbedPageFn embedFn_;
    core::StyleSearchResult lastResult_;
    std::optional<core::Item> selectedToOpen_;

    QLabel* statusLabel_ = nullptr;
    QListWidget* resultsList_ = nullptr;
    QPushButton* openBtn_ = nullptr;
    QPushButton* reindexBtn_ = nullptr;
};

}  // namespace mma::ui
