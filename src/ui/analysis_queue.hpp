#pragma once

#include "core/models.hpp"

namespace mma::ui {
class MainWindow;
void showAnalysisQueue(MainWindow& window, const std::vector<core::Item>& selected);
}  // namespace mma::ui
