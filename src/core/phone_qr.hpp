#pragma once

#include <QByteArray>
#include <QImage>

namespace mma::core {

/// Local QR Model 2, version 5-M. Empty image for URLs outside 1–84 bytes.
/// Includes a four-module quiet zone. Display at native size without smoothing.
QImage phoneQr(const QByteArray& url);

}  // namespace mma::core
