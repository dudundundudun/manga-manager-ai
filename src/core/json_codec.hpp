#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace mma::core {

class JsonValue;

using JsonArray = std::vector<JsonValue>;

/// Insertion-order-preserving JSON object with exact key lookup.
class JsonObject {
public:
    using Entry = std::pair<QString, JsonValue>;

    JsonObject() = default;
    JsonObject(std::initializer_list<Entry> init);

    bool empty() const noexcept { return entries_.empty(); }
    std::size_t size() const noexcept { return entries_.size(); }

    bool contains(QStringView key) const noexcept;
    const JsonValue* find(QStringView key) const noexcept;
    JsonValue* find(QStringView key) noexcept;
    JsonValue value(QStringView key) const;

    void insert(QString key, JsonValue val);
    bool remove(QStringView key);
    void clear() noexcept { entries_.clear(); }

    const std::vector<Entry>& entries() const noexcept { return entries_; }
    std::vector<Entry>& entries() noexcept { return entries_; }

    bool operator==(const JsonObject& other) const;

private:
    std::vector<Entry> entries_;
};

/// Lossless JSON value supporting exact int64_t and uint64_t integers (for NTFS dev/ino/mtime_ns).
class JsonValue {
public:
    enum class Type {
        Null,
        Bool,
        Int64,
        UInt64,
        Double,
        String,
        Array,
        Object,
    };

    JsonValue() : data_(std::nullptr_t{}) {}
    JsonValue(std::nullptr_t) : data_(std::nullptr_t{}) {}
    JsonValue(bool v) : data_(v) {}
    JsonValue(int v) : data_(static_cast<qint64>(v)) {}
    JsonValue(qint64 v) : data_(v) {}
    JsonValue(quint64 v) : data_(v) {}
    JsonValue(double v) : data_(v) {}
    JsonValue(QString v) : data_(std::move(v)) {}
    JsonValue(const char* v) : data_(QString::fromUtf8(v)) {}
    JsonValue(JsonArray v) : data_(std::move(v)) {}
    JsonValue(JsonObject v) : data_(std::move(v)) {}

    Type type() const noexcept;
    bool isNull() const noexcept { return std::holds_alternative<std::nullptr_t>(data_); }
    bool isBool() const noexcept { return std::holds_alternative<bool>(data_); }
    bool isInt64() const noexcept { return std::holds_alternative<qint64>(data_); }
    bool isUInt64() const noexcept { return std::holds_alternative<quint64>(data_); }
    bool isInteger() const noexcept { return isInt64() || isUInt64(); }
    bool isDouble() const noexcept { return std::holds_alternative<double>(data_); }
    bool isNumber() const noexcept { return isInteger() || isDouble(); }
    bool isString() const noexcept { return std::holds_alternative<QString>(data_); }
    bool isArray() const noexcept { return std::holds_alternative<JsonArray>(data_); }
    bool isObject() const noexcept { return std::holds_alternative<JsonObject>(data_); }

    bool toBool(bool fallback = false) const noexcept;
    qint64 toInt64(qint64 fallback = 0) const noexcept;
    quint64 toUInt64(quint64 fallback = 0) const noexcept;
    double toDouble(double fallback = 0.0) const noexcept;
    QString toString(const QString& fallback = {}) const;
    const JsonArray& asArray() const &;
    const JsonObject& asObject() const &;
    JsonArray asArray() &&;
    JsonObject asObject() &&;

    bool operator==(const JsonValue& other) const;

private:
    using Variant = std::variant<std::nullptr_t, bool, qint64, quint64, double, QString, JsonArray, JsonObject>;
    Variant data_;
};

/// Parse UTF-8 JSON bytes into lossless JsonValue (preserving exact 64-bit signed/unsigned integers).
std::optional<JsonValue> parseJson(QByteArrayView utf8, QString* errorOut = nullptr);
std::optional<JsonValue> parseJson(const QByteArray& utf8, QString* errorOut = nullptr);
std::optional<JsonValue> parseJson(const QString& text, QString* errorOut = nullptr);

/// Canonical compact UTF-8 JSON matching Python storage.dump():
/// json.dumps(obj, ensure_ascii=False, separators=(",", ":"), sort_keys=True)
QByteArray dumpJsonUtf8(const JsonValue& value);
QString dumpJson(const JsonValue& value);

/// Python default JSON matching json.dumps(obj) (used by planner.identifier):
/// ensure_ascii=True, separators=(", ", ": "), sort_keys=False
QByteArray dumpPythonDefaultJsonUtf8(const JsonValue& value);
QString dumpPythonDefaultJson(const JsonValue& value);

/// Convert string list helpers.
JsonArray toJsonArray(const QStringList& list);
QStringList toStringList(const JsonValue& value);

}  // namespace mma::core
