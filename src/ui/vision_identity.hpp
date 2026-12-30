#pragma once

class QWidget;
namespace mma::core { struct Item; }
namespace mma::ui {
class MainWindow;
void showCoverIdentity(MainWindow& window, const core::Item& item, QWidget* parent);
}  // namespace mma::ui
