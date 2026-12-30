#pragma once

#include <QLockFile>
#include <QString>

#include <memory>

namespace mma::core {

/// Single-instance profile lock (`<homeDir>/app.lock`) blocking a second instance
/// from opening the same profile simultaneously. Matches Python `__main__.py`.
class ProfileLock {
public:
    explicit ProfileLock(const QString& homeDir);
    ~ProfileLock();

    ProfileLock(const ProfileLock&) = delete;
    ProfileLock& operator=(const ProfileLock&) = delete;

    /// Non-blocking lock attempt (`tryLock(0)`). Returns true if acquired, false if already held.
    bool tryAcquire();
    void release();
    bool isLocked() const noexcept { return locked_; }
    QString lockFilePath() const { return lockPath_; }

private:
    QString lockPath_;
    std::unique_ptr<QLockFile> lock_;
    bool locked_ = false;
};

}  // namespace mma::core
