#pragma once
#include "ui/style.hpp"
#include "ui/task_runner.hpp"
#include <QComboBox>
#include <QDialog>
#include <QVBoxLayout>

namespace mma::ui {
// BackgroundTask owns its SQLite connection. No GUI references cross into work.
class VisionWork : public QDialog {
public:
    VisionWork(QWidget* parent, core::Store& store, const QString& title);
    ~VisionWork() override;
    void run(const QString& name, TaskWorkFn work, std::function<void(const std::any&)> done);
    QVBoxLayout* body;
    QLabel* status;
    QComboBox* profiles();
    bool busy() const { return worker_ != nullptr; }
    void cancel();
private:
    QString db_;
    BackgroundTask* worker_ = nullptr;
    QPushButton* cancel_;
};
}  // namespace mma::ui
