#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QList>
#include <QString>

#include <functional>
#include <memory>

namespace mma::core {

struct PhoneNetwork {
    QString label;
    QHostAddress address;
    int prefixLength = -1;
    int interfaceIndex = 0;
    bool operator==(const PhoneNetwork&) const = default;
};

bool isPhoneNetwork(const PhoneNetwork& network);
bool phonePeerAllowed(const PhoneNetwork& network, const QHostAddress& peer);

class PhoneTransport {
public:
    // One header-only HTTP request per connection. Reply on the same event
    // loop with the complete HTTP response. Late replies after stop are inert.
    using Reply = std::function<void(QByteArray)>;
    using Handler = std::function<void(QHostAddress, QByteArray, Reply)>;

    virtual ~PhoneTransport() = default;
    virtual QList<PhoneNetwork> networks() const = 0;
    virtual quint16 listen(const PhoneNetwork& network, Handler handler) = 0;
    virtual void stop() = 0;
};

std::unique_ptr<PhoneTransport> makePhoneTransport();

}  // namespace mma::core
