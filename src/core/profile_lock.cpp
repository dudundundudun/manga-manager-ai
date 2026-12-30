#include "core/profile_lock.hpp"

#include <QDir>

namespace mma::core {

ProfileLock::ProfileLock(const QString& homeDir) {
    QDir().mkpath(homeDir);
    lockPath_ = QDir(homeDir).filePath(QStringLiteral("app.lock"));
    lock_ = std::make_unique<QLockFile>(lockPath_);
    lock_->setStaleLockTime(0);
}

ProfileLock::~ProfileLock() {
    release();
}

bool ProfileLock::tryAcquire() {
    if (locked_) {
        return true;
    }
    if (lock_ && lock_->tryLock(0)) {
        locked_ = true;
        return true;
    }
    return false;
}

void ProfileLock::release() {
    if (locked_ && lock_) {
        lock_->unlock();
        locked_ = false;
    }
}

}  // namespace mma::core
