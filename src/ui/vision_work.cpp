#include "ui/vision_work.hpp"

namespace mma::ui {
VisionWork::VisionWork(QWidget* parent, core::Store& store, const QString& title)
    : QDialog(parent), db_(store.path()) {
    setWindowTitle(title);
    resize(600,420);
    auto* layout = new QVBoxLayout(this);
    body = new QVBoxLayout;
    layout->addLayout(body,1);
    status = makeLabel({}, "muted", true);
    status->setTextFormat(Qt::PlainText);
    layout->addWidget(status);
    auto* buttons = new QHBoxLayout;
    cancel_ = makeButton("Прервать", [this] { cancel(); });
    cancel_->hide();
    buttons->addWidget(cancel_);
    buttons->addStretch();
    buttons->addWidget(makeButton("Закрыть", [this] { reject(); }));
    layout->addLayout(buttons);
}

VisionWork::~VisionWork() {
    if (worker_) { worker_->requestInterruption(); worker_->wait(); }
}

void VisionWork::cancel() {
    if (worker_) worker_->requestInterruption();
}

QComboBox* VisionWork::profiles() {
    auto* combo = new QComboBox;
    combo->addItem("Qwen 35B · локально","qwen35");
    combo->addItem("Gemma 26B · локально","gemma26");
    body->addWidget(combo);
    return combo;
}

void VisionWork::run(const QString& name, TaskWorkFn work, std::function<void(const std::any&)> done) {
    if (busy()) return;
    status->setText(name);
    cancel_->show();
    worker_ = new BackgroundTask(db_, name, {}, 0, std::move(work), this);
    connect(worker_, &BackgroundTask::statusChanged, this, [this](int cur,int total,const QString& text) {
        status->setText(total > 0 ? QStringLiteral("%1 · %2 из %3").arg(text).arg(cur).arg(total) : text);
    });
    connect(worker_, &QThread::finished, this, [this, done = std::move(done)] {
        auto* task = worker_;
        worker_ = nullptr;
        task->deleteLater();
        cancel_->hide();
        if (task->wasCancelled()) status->setText("Операция прервана.");
        else if (task->hasError()) status->setText(task->errorMessage());
        else {
            status->clear();
            try { done(task->result()); }
            catch (const std::exception& e) { status->setText(QString::fromUtf8(e.what())); }
        }
    });
    worker_->start();
}
}  // namespace mma::ui
