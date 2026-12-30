#pragma once

#include "core/image_analysis.hpp"
#include "core/models.hpp"
#include "core/storage.hpp"
#include "core/visual_similarity.hpp"

#include <QDialog>
#include <QLabel>
#include <QMap>
#include <QPushButton>
#include <QString>
#include <QStringList>

#include <optional>
#include <vector>

namespace mma::ui {

struct VersionStackGroup {
    QString groupKey;
    QString displayTitle;
    std::vector<core::Item> versions;
    core::VersionRankingResult ranking;
    core::Item representative;
    QStringList languages;
    bool isPinned = false;
};

/// Build deterministic version-stack groups (2+ competing editions of the same work/chapter).
/// Respects `decisions[{"split_stack", groupKey}]`, `decisions[{"split", uid}]`, and `decisions[{"pin_version", groupKey}]`.
std::vector<VersionStackGroup> buildVersionStacks(
    const std::vector<core::Item>& items,
    const core::DecisionsMap& decisions,
    const QMap<QString, core::WorkMeta>* metaMap = nullptr,
    const QMap<QString, core::ScanQualityReport>* qualityMap = nullptr);

/// Comparison & management dialog for a collapsed Version Stack (D12):
/// shows covers, languages, page counts, quality/resolution, and C10 «Лучшая версия» reasons,
/// with actions to Open a specific edition, Pin as best, Expand in grid, or Split the group.
class VersionStackDialog : public QDialog {
    Q_OBJECT

public:
    enum class Action {
        None,
        OpenEdition,
        PinEdition,
        ExpandInGrid,
        SplitGroup,
    };

    struct EditionRowWidgets {
        QString uid;
        QLabel* badgeLabel = nullptr;
        QLabel* qualityLabel = nullptr;
        QLabel* reasonsLabel = nullptr;
        QPushButton* openBtn = nullptr;
        QPushButton* pinBtn = nullptr;
    };

    explicit VersionStackDialog(const VersionStackGroup& group, QWidget* parent = nullptr);

    Action chosenAction() const noexcept { return action_; }
    const std::optional<core::Item>& chosenEdition() const noexcept { return chosenEdition_; }
    const VersionStackGroup& group() const noexcept { return group_; }

    const std::vector<EditionRowWidgets>& editionRows() const noexcept { return rows_; }
    QPushButton* expandButton() const noexcept { return expandBtn_; }
    QPushButton* splitButton() const noexcept { return splitBtn_; }
    QPushButton* closeButton() const noexcept { return closeBtn_; }

private:
    VersionStackGroup group_;
    Action action_ = Action::None;
    std::optional<core::Item> chosenEdition_;
    std::vector<EditionRowWidgets> rows_;

    QPushButton* expandBtn_ = nullptr;
    QPushButton* splitBtn_ = nullptr;
    QPushButton* closeBtn_ = nullptr;
};

}  // namespace mma::ui
