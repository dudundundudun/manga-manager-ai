#pragma once

#include "core/models.hpp"

#include <QApplication>
#include <QFrame>
#include <QIcon>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QString>
#include <QStringList>

#include <functional>

namespace mma::ui {

inline constexpr const char* kColorBg = "#0f1117";
inline constexpr const char* kColorSurface = "#161923";
inline constexpr const char* kColorCard = "#1b1f2c";
inline constexpr const char* kColorCardHover = "#232839";
inline constexpr const char* kColorBorder = "#272d3f";
inline constexpr const char* kColorText = "#eef0f8";
inline constexpr const char* kColorMuted = "#8f98b2";
inline constexpr const char* kColorPurple = "#9f85ff";
inline constexpr const char* kColorPurpleHover = "#b59fff";
inline constexpr const char* kColorGold = "#f5be6b";
inline constexpr const char* kColorMint = "#64d8b4";
inline constexpr const char* kColorDanger = "#ef7d8a";

QString appStyleSheet();
QIcon appLogoIcon();
QIcon svgIcon(const QString& name, const QString& color = QStringLiteral("#d8ddf0"));
QStringList availableIconNames();
void applyAppTheme(QApplication& app);

/// Cached cover/page thumbnail loader for folders and ZIP/CBZ archives (bounded LRU cache).
QPixmap loadCoverPixmap(const core::Item& item, int width = 168, int height = 216, int pageIndex = 0);
void clearCoverCache();

/// Convenience styled widget helpers matching Python `ui/style.py`.
QLabel* makeLabel(const QString& text = {},
                  const QString& roleName = {},
                  bool wrap = false,
                  QWidget* parent = nullptr);

QFrame* makeCard(QWidget* parent = nullptr);

QPushButton* makeButton(const QString& text,
                        const std::function<void()>& onClick = {},
                        const QString& glyph = {},
                        const QString& role = {},
                        const QString& tip = {},
                        QWidget* parent = nullptr);

}  // namespace mma::ui
