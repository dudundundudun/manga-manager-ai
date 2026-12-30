#pragma once

#include "core/builder.hpp"
#include "core/phone_opds.hpp"
#include "core/phone_transport.hpp"
#include "core/reading_state.hpp"

#include <QElapsedTimer>
#include <QMap>
#include <QObject>
#include <QThreadPool>
#include <QTimer>

#include <vector>

namespace mma::core {

struct PhoneSessionOptions {
    bool enableOpds = false;
};

struct PhoneProgressState {
    int page = 0;          ///< 1-based page index (0 = unread)
    qint64 updatedTs = 0;  ///< Unix seconds
    qint64 syncRev = 0;
};

struct PhoneProgressHooks {
    std::function<PhoneProgressState(const QString& seriesId, const Item& item)> load;
    std::function<ReadingSyncResult(const QString& seriesId,
                                    const Item& item,
                                    int pageIndexZeroBased,
                                    qint64 baseSyncRev,
                                    bool force,
                                    qint64 nowSec)> save;
};

/// Build Store-backed progress hooks using `reading_state_v1` (`ready:<series>`).
PhoneProgressHooks makeStorePhoneProgressHooks(Store& store);

/// Explicitly selected published collections, one private network, one paired
/// browser device (and optional OPDS client with ephemeral Basic credentials).
/// Everything lives strictly for the lifetime of this session.
class PhoneSession final : public QObject {
    Q_OBJECT
public:
    using Guard = std::function<bool()>;
    using Clock = std::function<qint64()>;

    PhoneSession(std::unique_ptr<PhoneTransport> transport, Guard allowed, Clock clock = {});
    ~PhoneSession() override;

    void setProgressHooks(PhoneProgressHooks hooks) { progressHooks_ = std::move(hooks); }

    QList<PhoneNetwork> networks() const;
    void start(const JsonObject& plan, const PhoneNetwork& network, int minutes);
    void start(const std::vector<JsonObject>& plans,
               const PhoneNetwork& network,
               int minutes,
               const PhoneSessionOptions& options = {});
    void stop();

    bool active() const { return port_ != 0; }
    bool paired() const { return active() && !keyHash_.isEmpty(); }
    bool opdsEnabled() const { return active() && opdsEnabled_; }
    bool opdsClientConnected() const { return active() && !opdsPhone_.isNull(); }
    bool opdsOnlyClientSeen() const { return active() && opdsClientSeen_ && !opdsSyncApiUsed_; }
    bool progressSyncSeen() const { return active() && syncClientSeen_; }
    QString lastSyncSummary() const { return active() ? lastSyncSummary_ : QString(); }
    int sharedBookCount() const { return active() ? static_cast<int>(books_.size()) : 0; }
    QByteArray invitation() const;
    QByteArray opdsUrl() const;
    QByteArray opdsUsername() const;
    QByteArray opdsPassword() const;
    int remainingSeconds() const;

signals:
    void stateChanged();
    void progressSynced(const QString& seriesId, int pageOneBased);

private:
    struct SharedBook {
        PhoneBookSummary summary;
        Item item;
        FileIdentity owner;
    };

    bool permitted() const;
    bool live();
    void handle(const QHostAddress& peer, const QByteArray& wire, PhoneTransport::Reply reply);
    void handleOpds(const QHostAddress& peer,
                    const QByteArray& verb,
                    const QByteArray& target,
                    const QByteArray& auth,
                    PhoneTransport::Reply reply);
    void handleProgress(int bookIndex,
                        const QByteArray& verb,
                        const QList<QByteArray>& parts,
                        bool fromOpds,
                        PhoneTransport::Reply reply);
    PhoneProgressState readBookProgress(const SharedBook& book) const;
    ReadingSyncResult writeBookProgress(const SharedBook& book,
                                        int pageIndexZeroBased,
                                        qint64 baseSyncRev,
                                        bool force);
    void loadImage(int bookIndex, int pageIndex, int maxSide, PhoneTransport::Reply reply);
    void loadCbz(int bookIndex, bool headOnly, PhoneTransport::Reply reply);
    QByteArray booksJson() const;

    std::unique_ptr<PhoneTransport> transport_;
    Guard allowed_;
    Clock now_;
    PhoneProgressHooks progressHooks_;
    QMap<QString, PhoneProgressState> fallbackProgress_;
    QElapsedTimer elapsed_;
    QTimer timer_;
    qint64 deadline_ = 0;
    int durationMs_ = 0;
    quint64 generation_ = 0;
    PhoneNetwork network_;
    quint16 port_ = 0;
    QByteArray host_, code_, keyHash_;
    QHostAddress phone_;
    bool opdsEnabled_ = false;
    bool opdsClientSeen_ = false;
    bool opdsSyncApiUsed_ = false;
    bool syncClientSeen_ = false;
    QString lastSyncSummary_;
    QByteArray opdsPassword_, opdsAuthHash_;
    QHostAddress opdsPhone_;
    QString updatedIso_;
    std::vector<SharedBook> books_;
    QThreadPool workers_;
    int pending_ = 0;
};

}  // namespace mma::core
