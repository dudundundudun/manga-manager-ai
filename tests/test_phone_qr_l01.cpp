#include "core/phone_qr.hpp"

#include <QCryptographicHash>
#include <QtTest>

class PhoneQrL01 : public QObject {
    Q_OBJECT

private slots:
    void referenceMatrix_data() {
        QTest::addColumn<QByteArray>("payload");
        QTest::addColumn<QByteArray>("sha256");
        // Independent reference: ReportLab 4.4.9 QRCode(5, M), QR8bitByte,
        // makeImpl(False, mask), row-major matrix, one byte per module (black = 1).
        QTest::newRow("phone link, mask 2")
            << QByteArray("http://192.168.254.254:65535/#abcdefghijklmnopqrstuvwxyz0123456789ABCDEFG")
            << QByteArray("bda8e89ba810c665a82010e27a205cc90a6b5c281efa32b7ec1e56df3f674851");
        QTest::newRow("full capacity, mask 0")
            << QByteArray(84, 'x')
            << QByteArray("2c48155288b7fa80c534e4c78efd7b8e0a3a0f328d4fa17e7dfd48f3bd6beb87");
        QTest::newRow("one byte, mask 2")
            << QByteArray("a")
            << QByteArray("ddaa0416c539f994f025e069fe7d65a0039719f167a6fa55de95858f3e9ac7c5");
    }

    void referenceMatrix() {
        QFETCH(QByteArray, payload);
        QFETCH(QByteArray, sha256);
        const auto image = mma::core::phoneQr(payload);
        QCOMPARE(image.size(), QSize(270, 270));
        QByteArray modules;
        for (int y = 0; y < 45; ++y) {
            for (int x = 0; x < 45; ++x) {
                const auto color = image.pixel(6 * x, 6 * y);
                QVERIFY(color == qRgb(0, 0, 0) || color == qRgb(255, 255, 255));
                if (x < 4 || y < 4 || x >= 41 || y >= 41)
                    QCOMPARE(color, qRgb(255, 255, 255));
                else
                    modules.append(color == qRgb(0, 0, 0) ? '\1' : '\0');
                for (int dy = 0; dy < 6; ++dy)
                    for (int dx = 0; dx < 6; ++dx)
                        QCOMPARE(image.pixel(6 * x + dx, 6 * y + dy), color);
            }
        }
        QCOMPARE(QCryptographicHash::hash(modules, QCryptographicHash::Sha256).toHex(), sha256);
    }

    void rejectInvalidLength() {
        QVERIFY(mma::core::phoneQr({}).isNull());
        QVERIFY(mma::core::phoneQr(QByteArray(85, 'x')).isNull());
    }
};

QTEST_GUILESS_MAIN(PhoneQrL01)
#include "test_phone_qr_l01.moc"
