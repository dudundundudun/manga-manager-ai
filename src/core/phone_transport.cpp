#include "core/phone_transport.hpp"

#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QPointer>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include <utility>

namespace mma::core {
namespace {

constexpr int maxClients = 8;
constexpr qsizetype maxHeader = 8192;

bool usableHost(quint32 address, int prefix) {
    const quint32 mask = (quint32{1} << (32 - prefix)) - 1;
    return (address & mask) != 0 && (address & mask) != mask;
}

bool eligible(const QNetworkInterface& adapter) {
    const auto flags = adapter.flags();
    return adapter.isValid() && flags.testFlag(QNetworkInterface::IsUp)
        && flags.testFlag(QNetworkInterface::IsRunning)
        && !flags.testFlag(QNetworkInterface::IsLoopBack)
        && !flags.testFlag(QNetworkInterface::IsPointToPoint)
        && (adapter.type() == QNetworkInterface::Wifi || adapter.type() == QNetworkInterface::Ethernet);
}

bool stillAssigned(const PhoneNetwork& network) {
    const auto adapter = QNetworkInterface::interfaceFromIndex(network.interfaceIndex);
    if (!eligible(adapter) || adapter.humanReadableName() != network.label) return false;
    for (const auto& entry : adapter.addressEntries()) {
        if (entry.ip() == network.address && entry.prefixLength() == network.prefixLength) return true;
    }
    return false;
}

bool hasBody(const QByteArray& header) {
    for (const auto& line : header.split('\n')) {
        const auto split = line.indexOf(':');
        if (split < 0) continue;
        const auto key = line.first(split).trimmed().toLower();
        if (key == "transfer-encoding" || key == "expect" ||
            (key == "content-length" && line.sliced(split + 1).trimmed() != "0")) return true;
    }
    return false;
}

class Request final : public QObject {
public:
    Request(QTcpSocket* socket, const PhoneNetwork& network, PhoneTransport::Handler handler)
        : QObject(socket), socket_(socket), network_(network), handler_(std::move(handler)) {
        socket_->setReadBufferSize(maxHeader + 1);
        deadline_.setSingleShot(true);
        connect(&deadline_, &QTimer::timeout, socket_, &QTcpSocket::abort);
        deadline_.start(5000);
        connect(socket_, &QTcpSocket::readyRead, this, &Request::receive);
        if (socket_->bytesAvailable()) receive();
    }

private:
    void receive() {
        if (!handler_ || socket_->bytesAvailable() > maxHeader - header_.size()) {
            socket_->abort();
            return;
        }
        header_ += socket_->readAll();
        const auto end = header_.indexOf("\r\n\r\n");
        if (end < 0) return;
        if (end + 4 != header_.size() || hasBody(header_) || !stillAssigned(network_)) {
            socket_->abort();
            return;
        }
        deadline_.start(30000);
        auto dispatch = std::exchange(handler_, {});
        dispatch(socket_->peerAddress(), std::move(header_),
                 [client = QPointer<QTcpSocket>(socket_), network = network_](QByteArray response) {
            if (!client || client->state() != QAbstractSocket::ConnectedState) return;
            if (client->bytesAvailable() || !stillAssigned(network) || response.isEmpty()
                || client->write(response) != response.size()) {
                client->abort();
                return;
            }
            client->disconnectFromHost();
        });
    }

    QTcpSocket* socket_;
    PhoneNetwork network_;
    PhoneTransport::Handler handler_;
    QTimer deadline_;
    QByteArray header_;
};

class LocalPhoneTransport final : public PhoneTransport {
public:
    LocalPhoneTransport() {
        server_.setProxy(QNetworkProxy::NoProxy);
        server_.setMaxPendingConnections(maxClients);
        QObject::connect(&server_, &QTcpServer::newConnection, &server_, [this] {
            while (auto* socket = server_.nextPendingConnection()) {
                if (!handler_ || clients_.size() >= maxClients || socket->localAddress() != network_.address
                    || !phonePeerAllowed(network_, socket->peerAddress())) {
                    socket->abort();
                    socket->deleteLater();
                    continue;
                }
                clients_.insert(socket);
                QObject::connect(socket, &QTcpSocket::disconnected, &server_, [this, socket] {
                    clients_.remove(socket);
                    socket->deleteLater();
                });
                new Request(socket, network_, handler_);
            }
        });
    }

    ~LocalPhoneTransport() override { stop(); }

    QList<PhoneNetwork> networks() const override {
        QList<PhoneNetwork> result;
        for (const auto& adapter : QNetworkInterface::allInterfaces()) {
            if (!eligible(adapter)) continue;
            for (const auto& entry : adapter.addressEntries()) {
                PhoneNetwork network{adapter.humanReadableName(), entry.ip(), entry.prefixLength(), adapter.index()};
                if (isPhoneNetwork(network)) result.append(network);
            }
        }
        return result;
    }

    quint16 listen(const PhoneNetwork& network, Handler handler) override {
        stop();
        if (!handler || !isPhoneNetwork(network) || !stillAssigned(network)) return 0;
        if (!server_.listen(network.address, 0)) return 0;
        network_ = network;
        handler_ = std::move(handler);
        return server_.serverPort();
    }

    void stop() override {
        handler_ = {};
        server_.close();
        // abort() can synchronously emit disconnected, which changes clients_.
        const auto clients = std::exchange(clients_, {});
        for (auto* socket : clients) {
            socket->abort();
            socket->deleteLater();
        }
        network_ = {};
    }

private:
    PhoneNetwork network_;
    Handler handler_;
    QSet<QTcpSocket*> clients_;
    QTcpServer server_;
};

}  // namespace

bool isPhoneNetwork(const PhoneNetwork& network) {
    if (network.interfaceIndex <= 0 || network.address.protocol() != QAbstractSocket::IPv4Protocol) return false;
    const quint32 ip = network.address.toIPv4Address();
    // The entire subnet must fit within one RFC 1918 range.
    const int minPrefix = (ip >> 24) == 10 ? 8 : (ip >> 20) == 0xac1 ? 12 : (ip >> 16) == 0xc0a8 ? 16 : 33;
    const auto prefix = network.prefixLength;
    return prefix >= minPrefix && prefix <= 30 && usableHost(ip, prefix);
}

bool phonePeerAllowed(const PhoneNetwork& network, const QHostAddress& peer) {
    return isPhoneNetwork(network) && peer.protocol() == QAbstractSocket::IPv4Protocol
        && peer != network.address && peer.isInSubnet(network.address, network.prefixLength)
        && usableHost(peer.toIPv4Address(), network.prefixLength);
}

std::unique_ptr<PhoneTransport> makePhoneTransport() {
    return std::make_unique<LocalPhoneTransport>();
}

}  // namespace mma::core
