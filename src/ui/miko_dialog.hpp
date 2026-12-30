#pragma once

#include "core/models.hpp"
class QWidget;

namespace mma::ui {
class MainWindow;
void showMikoDialog(MainWindow& window, const core::Item& item, QWidget* parent);
}  // namespace mma::ui
