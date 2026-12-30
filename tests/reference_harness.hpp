#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#ifdef QT_GUI_LIB
#include <QColor>
#include <QImage>
#endif
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

namespace mma::test {

inline QJsonObject loadReferenceSnapshot(const QString& path, QString* errorOut = nullptr) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open fixture: %1").arg(path);
        return {};
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid JSON in %1: %2").arg(path, err.errorString());
        return {};
    }
    return doc.object();
}

inline void compareJsonValues(const QJsonValue& expected,
                              const QJsonValue& actual,
                              const QString& path,
                              QStringList& diffs) {
    if (expected.type() != actual.type()) {
        diffs << QStringLiteral("%1: type mismatch (%2 vs %3)")
                     .arg(path)
                     .arg(static_cast<int>(expected.type()))
                     .arg(static_cast<int>(actual.type()));
        return;
    }
    if (expected.isObject()) {
        const QJsonObject eo = expected.toObject();
        const QJsonObject ao = actual.toObject();
        QStringList keys = eo.keys();
        for (const QString& k : ao.keys()) {
            if (!eo.contains(k)) keys.append(k);
        }
        keys.sort();
        for (const QString& k : keys) {
            const QString child = path.isEmpty() ? k : QStringLiteral("%1.%2").arg(path, k);
            if (!eo.contains(k)) {
                diffs << QStringLiteral("%1: unexpected key in actual").arg(child);
            } else if (!ao.contains(k)) {
                diffs << QStringLiteral("%1: missing key in actual").arg(child);
            } else {
                compareJsonValues(eo.value(k), ao.value(k), child, diffs);
            }
        }
        return;
    }
    if (expected.isArray()) {
        const QJsonArray ea = expected.toArray();
        const QJsonArray aa = actual.toArray();
        if (ea.size() != aa.size()) {
            diffs << QStringLiteral("%1: array length mismatch (expected %2, got %3)")
                         .arg(path)
                         .arg(ea.size())
                         .arg(aa.size());
        }
        const int n = qMin(ea.size(), aa.size());
        for (int i = 0; i < n; ++i) {
            compareJsonValues(ea.at(i), aa.at(i), QStringLiteral("%1[%2]").arg(path).arg(i), diffs);
        }
        return;
    }
    if (expected != actual) {
        diffs << QStringLiteral("%1: value mismatch (expected %2, got %3)")
                     .arg(path, expected.toVariant().toString(), actual.toVariant().toString());
    }
}

inline QStringList compareSnapshots(const QJsonObject& expected, const QJsonObject& actual) {
    QStringList diffs;
    compareJsonValues(expected, actual, QString(), diffs);
    return diffs;
}

#ifdef QT_GUI_LIB
inline bool writeSyntheticPng(const QString& filePath, const QColor& color = QColor(120, 80, 200)) {
    QFileInfo fi(filePath);
    if (!QDir().mkpath(fi.absolutePath())) {
        return false;
    }
    QImage img(24, 32, QImage::Format_RGB888);
    img.fill(color);
    return img.save(filePath, "PNG");
}

inline bool createRuJpTempFixtureTree(const QString& rootDir) {
    const QStringList relFiles = {
        QStringLiteral("После дождя/Глава 1 [RU]/cover.png"),
        QStringLiteral("После дождя/Глава 1 [RU]/01.png"),
        QStringLiteral("[真・聖堂☆本舗 (聖☆司)] 日本語の物語 前編 [JP]/表紙.png"),
        QStringLiteral("[真・聖堂☆本舗 (聖☆司)] 日本語の物語 前編 [JP]/01.png"),
    };
    for (const QString& rel : relFiles) {
        if (!writeSyntheticPng(QDir(rootDir).filePath(rel))) {
            return false;
        }
    }
    QFile xml(QDir(rootDir).filePath(QStringLiteral("После дождя/Глава 1 [RU]/ComicInfo.xml")));
    if (!xml.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    xml.write("<ComicInfo><Writer>Аки Мори</Writer><Translator>Команда Сова</Translator></ComicInfo>");
    return true;
}
#endif

}  // namespace mma::test
