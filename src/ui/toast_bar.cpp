#include "ui/toast_bar.hpp"

#include "ui/style.hpp"

#include <QHBoxLayout>

namespace mma::ui {

ToastBar::ToastBar(QWidget* parent) : QFrame(parent) {
    setObjectName(QStringLiteral("bar"));
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(20, 7, 20, 7);
    layout->setSpacing(10);

    textLabel_ = makeLabel({}, QStringLiteral("good"), false, this);
    undoBtn_ = makeButton(
        QStringLiteral("Отменить"),
        [this]() { triggerUndo(); },
        QStringLiteral("reset"),
        QStringLiteral("mini"),
        QStringLiteral("Отменить последнее действие"),
        this);
    closeBtn_ = makeButton(
        {},
        [this]() { dismiss(); },
        QStringLiteral("close"),
        QStringLiteral("mini"),
        QStringLiteral("Скрыть уведомление"),
        this);

    layout->addWidget(textLabel_, 1);
    layout->addWidget(undoBtn_);
    layout->addWidget(closeBtn_);

    hideTimer_ = new QTimer(this);
    hideTimer_->setSingleShot(true);
    connect(hideTimer_, &QTimer::timeout, this, &ToastBar::dismiss);

    hide();
}

void ToastBar::showMessage(const QString& text, std::function<void()> undoCallback, int autoHideMs) {
    hideTimer_->stop();
    textLabel_->setText(text);
    undoCallback_ = std::move(undoCallback);
    undoBtn_->setVisible(static_cast<bool>(undoCallback_));
    show();
    if (autoHideMs > 0) {
        hideTimer_->start(autoHideMs);
    }
}

void ToastBar::triggerUndo() {
    if (!undoCallback_) {
        return;
    }
    auto cb = std::move(undoCallback_);
    undoCallback_ = nullptr;
    hideTimer_->stop();
    hide();
    cb();
    emit undone();
}

void ToastBar::dismiss() {
    hideTimer_->stop();
    undoCallback_ = nullptr;
    if (isVisible()) {
        hide();
        emit dismissed();
    }
}

QString ToastBar::message() const {
    return textLabel_ ? textLabel_->text() : QString();
}

}  // namespace mma::ui
