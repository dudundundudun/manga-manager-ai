#pragma once

#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QString>
#include <QTimer>

#include <functional>

namespace mma::ui {

/// Quiet, non-blocking toast notification bar with optional «Отменить» (Undo) button
/// for reversible actions. Never steals focus or blocks reading/searching.
class ToastBar : public QFrame {
    Q_OBJECT

public:
    explicit ToastBar(QWidget* parent = nullptr);

    void showMessage(const QString& text,
                     std::function<void()> undoCallback = {},
                     int autoHideMs = 6000);
    void dismiss();
    void triggerUndo();

    QString message() const;
    bool hasUndo() const noexcept { return static_cast<bool>(undoCallback_); }
    QPushButton* undoButton() const noexcept { return undoBtn_; }
    QPushButton* closeButton() const noexcept { return closeBtn_; }

signals:
    void undone();
    void dismissed();

private:
    QLabel* textLabel_ = nullptr;
    QPushButton* undoBtn_ = nullptr;
    QPushButton* closeBtn_ = nullptr;
    QTimer* hideTimer_ = nullptr;
    std::function<void()> undoCallback_;
};

}  // namespace mma::ui
