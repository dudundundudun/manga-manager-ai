#pragma once
#include "core/storage.hpp"
class QWidget;
namespace mma::ui {
void showRegionDialog(QWidget* parent, core::Store* store, const core::Item& item, int page, const QRect& region);
}
