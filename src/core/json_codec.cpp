#include "core/json_codec.hpp"

#include "core/parser.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <string>

namespace mma::core {

JsonObject::JsonObject(std::initializer_list<Entry> init) {
    entries_.reserve(init.size());
    for (const auto& kv : init) {
        insert(kv.first, kv.second);
    }
}

bool JsonObject::contains(QStringView key) const noexcept {
    return find(key) != nullptr;
}

const JsonValue* JsonObject::find(QStringView key) const noexcept {
    for (const auto& [k, v] : entries_) {
        if (k == key) {
            return &v;
        }
    }
    return nullptr;
}

JsonValue* JsonObject::find(QStringView key) noexcept {
    for (auto& [k, v] : entries_) {
        if (k == key) {
            return &v;
        }
    }
    return nullptr;
}

JsonValue JsonObject::value(QStringView key) const {
    if (const JsonValue* ptr = find(key)) {
        return *ptr;
    }
    return {};
}

void JsonObject::insert(QString key, JsonValue val) {
    if (JsonValue* existing = find(key)) {
        *existing = std::move(val);
        return;
    }
    entries_.emplace_back(std::move(key), std::move(val));
}

bool JsonObject::remove(QStringView key) {
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->first == key) {
            entries_.erase(it);
            return true;
        }
    }
    return false;
}

bool JsonObject::operator==(const JsonObject& other) const {
    if (entries_.size() != other.entries_.size()) {
        return false;
    }
    for (const auto& [k, v] : entries_) {
        const JsonValue* ov = other.find(k);
        if (ov == nullptr || *ov != v) {
            return false;
        }
    }
    return true;
}

JsonValue::Type JsonValue::type() const noexcept {
    return static_cast<Type>(data_.index());
}

bool JsonValue::toBool(bool fallback) const noexcept {
    if (const auto* b = std::get_if<bool>(&data_)) {
        return *b;
    }
    return fallback;
}

qint64 JsonValue::toInt64(qint64 fallback) const noexcept {
    if (const auto* v = std::get_if<qint64>(&data_)) {
        return *v;
    }
    if (const auto* u = std::get_if<quint64>(&data_)) {
        if (*u <= static_cast<quint64>(std::numeric_limits<qint64>::max())) {
            return static_cast<qint64>(*u);
        }
    }
    if (const auto* d = std::get_if<double>(&data_)) {
        return static_cast<qint64>(*d);
    }
    return fallback;
}

quint64 JsonValue::toUInt64(quint64 fallback) const noexcept {
    if (const auto* u = std::get_if<quint64>(&data_)) {
        return *u;
    }
    if (const auto* v = std::get_if<qint64>(&data_)) {
        if (*v >= 0) {
            return static_cast<quint64>(*v);
        }
    }
    if (const auto* d = std::get_if<double>(&data_)) {
        if (*d >= 0.0) {
            return static_cast<quint64>(*d);
        }
    }
    return fallback;
}

double JsonValue::toDouble(double fallback) const noexcept {
    if (const auto* d = std::get_if<double>(&data_)) {
        return *d;
    }
    if (const auto* v = std::get_if<qint64>(&data_)) {
        return static_cast<double>(*v);
    }
    if (const auto* u = std::get_if<quint64>(&data_)) {
        return static_cast<double>(*u);
    }
    return fallback;
}

QString JsonValue::toString(const QString& fallback) const {
    if (const auto* s = std::get_if<QString>(&data_)) {
        return *s;
    }
    return fallback;
}

const JsonArray& JsonValue::asArray() const & {
    static const JsonArray empty;
    if (const auto* a = std::get_if<JsonArray>(&data_)) {
        return *a;
    }
    return empty;
}

const JsonObject& JsonValue::asObject() const & {
    static const JsonObject empty;
    if (const auto* o = std::get_if<JsonObject>(&data_)) {
        return *o;
    }
    return empty;
}

JsonArray JsonValue::asArray() && {
    if (auto* a = std::get_if<JsonArray>(&data_)) {
        return std::move(*a);
    }
    return {};
}

JsonObject JsonValue::asObject() && {
    if (auto* o = std::get_if<JsonObject>(&data_)) {
        return std::move(*o);
    }
    return {};
}

bool JsonValue::operator==(const JsonValue& other) const {
    if (isInteger() && other.isInteger()) {
        if (isInt64() && other.isInt64()) {
            return std::get<qint64>(data_) == std::get<qint64>(other.data_);
        }
        if (isUInt64() && other.isUInt64()) {
            return std::get<quint64>(data_) == std::get<quint64>(other.data_);
        }
        if (isInt64()) {
            const qint64 a = std::get<qint64>(data_);
            return a >= 0 && static_cast<quint64>(a) == std::get<quint64>(other.data_);
        }
        const qint64 b = std::get<qint64>(other.data_);
        return b >= 0 && std::get<quint64>(data_) == static_cast<quint64>(b);
    }
    return data_ == other.data_;
}

namespace {

constexpr int kMaxJsonDepth = 256;

class Parser {
public:
    explicit Parser(QByteArrayView src) : src_(src) {}

    std::optional<JsonValue> parseRoot(QString* err) {
        skipWs();
        auto val = parseValue(0, err);
        if (!val.has_value()) {
            return std::nullopt;
        }
        skipWs();
        if (pos_ != src_.size()) {
            if (err) {
                *err = QStringLiteral("Trailing characters at byte %1").arg(pos_);
            }
            return std::nullopt;
        }
        return val;
    }

private:
    bool eof() const noexcept { return pos_ >= src_.size(); }
    char peek() const noexcept { return src_[pos_]; }

    void skipWs() noexcept {
        while (!eof()) {
            const char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    std::optional<JsonValue> parseValue(int depth, QString* err) {
        if (depth > kMaxJsonDepth) {
            if (err) *err = QStringLiteral("JSON nesting limit exceeded");
            return std::nullopt;
        }
        skipWs();
        if (eof()) {
            if (err) *err = QStringLiteral("Unexpected end of JSON");
            return std::nullopt;
        }
        const char c = peek();
        if (c == '{') return parseObject(depth + 1, err);
        if (c == '[') return parseArray(depth + 1, err);
        if (c == '"') {
            auto s = parseString(err);
            if (!s) return std::nullopt;
            return JsonValue(std::move(*s));
        }
        if (c == 't') return parseLiteral("true", JsonValue(true), err);
        if (c == 'f') return parseLiteral("false", JsonValue(false), err);
        if (c == 'n') return parseLiteral("null", JsonValue(nullptr), err);
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber(err);

        if (err) *err = QStringLiteral("Unexpected byte '%1' at %2").arg(QChar::fromLatin1(c)).arg(pos_);
        return std::nullopt;
    }

    std::optional<JsonValue> parseLiteral(const char* lit, JsonValue val, QString* err) {
        const qsizetype len = static_cast<qsizetype>(std::char_traits<char>::length(lit));
        if (pos_ + len > src_.size() || src_.sliced(pos_, len) != QByteArrayView(lit, len)) {
            if (err) *err = QStringLiteral("Invalid literal at byte %1").arg(pos_);
            return std::nullopt;
        }
        pos_ += len;
        return val;
    }

    bool parseHex4(char16_t& out) {
        if (pos_ + 4 > src_.size()) {
            return false;
        }
        char16_t val = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = src_[pos_++];
            val <<= 4;
            if (c >= '0' && c <= '9') {
                val |= static_cast<char16_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                val |= static_cast<char16_t>(10 + (c - 'a'));
            } else if (c >= 'A' && c <= 'F') {
                val |= static_cast<char16_t>(10 + (c - 'A'));
            } else {
                return false;
            }
        }
        out = val;
        return true;
    }

    std::optional<QString> parseString(QString* err) {
        if (eof() || src_[pos_] != '"') {
            if (err) *err = QStringLiteral("Expected '\"' at byte %1").arg(pos_);
            return std::nullopt;
        }
        ++pos_;
        QString out;
        qsizetype chunkStart = pos_;

        auto flushRawUtf8 = [&]() {
            if (pos_ > chunkStart) {
                out.append(QString::fromUtf8(src_.sliced(chunkStart, pos_ - chunkStart)));
            }
        };

        while (!eof()) {
            const unsigned char uc = static_cast<unsigned char>(src_[pos_]);
            if (uc == '"') {
                flushRawUtf8();
                ++pos_;
                return out;
            }
            if (uc < 0x20) {
                if (err) *err = QStringLiteral("Unescaped control char in string at byte %1").arg(pos_);
                return std::nullopt;
            }
            if (uc == '\\') {
                flushRawUtf8();
                ++pos_;
                if (eof()) {
                    if (err) *err = QStringLiteral("Unterminated escape sequence");
                    return std::nullopt;
                }
                const char esc = src_[pos_++];
                switch (esc) {
                    case '"': out.append(QLatin1Char('"')); break;
                    case '\\': out.append(QLatin1Char('\\')); break;
                    case '/': out.append(QLatin1Char('/')); break;
                    case 'b': out.append(QLatin1Char('\b')); break;
                    case 'f': out.append(QLatin1Char('\f')); break;
                    case 'n': out.append(QLatin1Char('\n')); break;
                    case 'r': out.append(QLatin1Char('\r')); break;
                    case 't': out.append(QLatin1Char('\t')); break;
                    case 'u': {
                        char16_t u1 = 0;
                        if (!parseHex4(u1)) {
                            if (err) *err = QStringLiteral("Invalid \\u escape at byte %1").arg(pos_);
                            return std::nullopt;
                        }
                        out.append(QChar(u1));
                        break;
                    }
                    default:
                        if (err) *err = QStringLiteral("Unknown escape '\\%1'").arg(QChar::fromLatin1(esc));
                        return std::nullopt;
                }
                chunkStart = pos_;
                continue;
            }
            ++pos_;
        }

        if (err) *err = QStringLiteral("Unterminated string");
        return std::nullopt;
    }

    std::optional<JsonValue> parseNumber(QString* err) {
        const qsizetype start = pos_;
        bool negative = false;
        if (!eof() && src_[pos_] == '-') {
            negative = true;
            ++pos_;
        }
        if (eof()) {
            if (err) *err = QStringLiteral("Invalid number at byte %1").arg(start);
            return std::nullopt;
        }
        if (src_[pos_] == '0') {
            ++pos_;
            if (!eof() && src_[pos_] >= '0' && src_[pos_] <= '9') {
                if (err) *err = QStringLiteral("Leading zero in number at byte %1").arg(start);
                return std::nullopt;
            }
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (!eof() && src_[pos_] >= '0' && src_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            if (err) *err = QStringLiteral("Invalid number at byte %1").arg(start);
            return std::nullopt;
        }

        bool isFloat = false;
        if (!eof() && src_[pos_] == '.') {
            isFloat = true;
            ++pos_;
            if (eof() || src_[pos_] < '0' || src_[pos_] > '9') {
                if (err) *err = QStringLiteral("Invalid fraction at byte %1").arg(pos_);
                return std::nullopt;
            }
            while (!eof() && src_[pos_] >= '0' && src_[pos_] <= '9') {
                ++pos_;
            }
        }
        if (!eof() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            isFloat = true;
            ++pos_;
            if (!eof() && (src_[pos_] == '+' || src_[pos_] == '-')) {
                ++pos_;
            }
            if (eof() || src_[pos_] < '0' || src_[pos_] > '9') {
                if (err) *err = QStringLiteral("Invalid exponent at byte %1").arg(pos_);
                return std::nullopt;
            }
            while (!eof() && src_[pos_] >= '0' && src_[pos_] <= '9') {
                ++pos_;
            }
        }

        const char* first = src_.data() + start;
        const char* last = src_.data() + pos_;
        if (!isFloat) {
            if (negative) {
                qint64 signedVal = 0;
                const auto res = std::from_chars(first, last, signedVal);
                if (res.ec == std::errc{} && res.ptr == last) {
                    return JsonValue(signedVal);
                }
            } else {
                quint64 unsignedVal = 0;
                const auto res = std::from_chars(first, last, unsignedVal);
                if (res.ec == std::errc{} && res.ptr == last) {
                    if (unsignedVal <= static_cast<quint64>(std::numeric_limits<qint64>::max())) {
                        return JsonValue(static_cast<qint64>(unsignedVal));
                    }
                    return JsonValue(unsignedVal);
                }
            }
        }

        double dbl = 0.0;
        const auto res = std::from_chars(first, last, dbl);
        if (res.ec != std::errc{} || res.ptr != last) {
            if (err) *err = QStringLiteral("Number out of range at byte %1").arg(start);
            return std::nullopt;
        }
        return JsonValue(dbl);
    }

    std::optional<JsonValue> parseArray(int depth, QString* err) {
        ++pos_;  // '['
        JsonArray arr;
        skipWs();
        if (!eof() && peek() == ']') {
            ++pos_;
            return JsonValue(std::move(arr));
        }
        while (true) {
            auto item = parseValue(depth, err);
            if (!item) return std::nullopt;
            arr.push_back(std::move(*item));
            skipWs();
            if (eof()) {
                if (err) *err = QStringLiteral("Unterminated array");
                return std::nullopt;
            }
            if (peek() == ']') {
                ++pos_;
                return JsonValue(std::move(arr));
            }
            if (peek() != ',') {
                if (err) *err = QStringLiteral("Expected ',' or ']' at byte %1").arg(pos_);
                return std::nullopt;
            }
            ++pos_;
        }
    }

    std::optional<JsonValue> parseObject(int depth, QString* err) {
        ++pos_;  // '{'
        JsonObject obj;
        skipWs();
        if (!eof() && peek() == '}') {
            ++pos_;
            return JsonValue(std::move(obj));
        }
        while (true) {
            skipWs();
            auto k = parseString(err);
            if (!k) return std::nullopt;
            skipWs();
            if (eof() || peek() != ':') {
                if (err) *err = QStringLiteral("Expected ':' at byte %1").arg(pos_);
                return std::nullopt;
            }
            ++pos_;
            auto v = parseValue(depth, err);
            if (!v) return std::nullopt;
            obj.insert(std::move(*k), std::move(*v));
            skipWs();
            if (eof()) {
                if (err) *err = QStringLiteral("Unterminated object");
                return std::nullopt;
            }
            if (peek() == '}') {
                ++pos_;
                return JsonValue(std::move(obj));
            }
            if (peek() != ',') {
                if (err) *err = QStringLiteral("Expected ',' or '}' at byte %1").arg(pos_);
                return std::nullopt;
            }
            ++pos_;
        }
    }

    QByteArrayView src_;
    qsizetype pos_ = 0;
};

struct DumpOptions {
    bool ensureAscii = false;
    bool sortKeys = true;
    const char* itemSep = ",";
    const char* keySep = ":";
};

void appendHex4Lower(QByteArray& out, char16_t u) {
    static constexpr char kHex[] = "0123456789abcdef";
    out.append("\\u");
    out.append(kHex[(u >> 12) & 0xF]);
    out.append(kHex[(u >> 8) & 0xF]);
    out.append(kHex[(u >> 4) & 0xF]);
    out.append(kHex[u & 0xF]);
}

void writeJsonString(QByteArray& out, const QString& s, bool ensureAscii) {
    out.append('"');
    for (qsizetype i = 0; i < s.size(); ++i) {
        const char16_t u = s[i].unicode();
        switch (u) {
            case '"': out.append("\\\""); continue;
            case '\\': out.append("\\\\"); continue;
            case '\b': out.append("\\b"); continue;
            case '\f': out.append("\\f"); continue;
            case '\n': out.append("\\n"); continue;
            case '\r': out.append("\\r"); continue;
            case '\t': out.append("\\t"); continue;
            default: break;
        }
        if (u < 0x20) {
            appendHex4Lower(out, u);
        } else if (u < 0x80) {
            out.append(static_cast<char>(u));
        } else if (ensureAscii) {
            // UTF-16 code units >= 0x80 (including surrogate pairs) emit \uxxxx identically to Python json.dumps
            appendHex4Lower(out, u);
        } else {
            // Emit raw UTF-8 (handling surrogate pairs cleanly)
            if (QChar::isHighSurrogate(u) && i + 1 < s.size() && s[i + 1].isLowSurrogate()) {
                const QString pair = s.sliced(i, 2);
                out.append(pair.toUtf8());
                ++i;
            } else {
                out.append(s.sliced(i, 1).toUtf8());
            }
        }
    }
    out.append('"');
}

void writeDouble(QByteArray& out, double d) {
    if (std::isnan(d)) {
        out.append("NaN");
        return;
    }
    if (std::isinf(d)) {
        out.append(d < 0 ? "-Infinity" : "Infinity");
        return;
    }
    char buf[64];
    const auto res = std::to_chars(buf, buf + sizeof(buf), d);
    if (res.ec == std::errc{}) {
        const QByteArrayView view(buf, static_cast<qsizetype>(res.ptr - buf));
        out.append(view);
        if (!view.contains('.') && !view.contains('e') && !view.contains('E')) {
            out.append(".0");
        }
    } else {
        out.append(QByteArray::number(d, 'g', 17));
    }
}

void writeValue(QByteArray& out, const JsonValue& v, const DumpOptions& opt) {
    switch (v.type()) {
        case JsonValue::Type::Null:
            out.append("null");
            return;
        case JsonValue::Type::Bool:
            out.append(v.toBool() ? "true" : "false");
            return;
        case JsonValue::Type::Int64:
            out.append(QByteArray::number(v.toInt64()));
            return;
        case JsonValue::Type::UInt64:
            out.append(QByteArray::number(v.toUInt64()));
            return;
        case JsonValue::Type::Double:
            writeDouble(out, v.toDouble());
            return;
        case JsonValue::Type::String:
            writeJsonString(out, v.toString(), opt.ensureAscii);
            return;
        case JsonValue::Type::Array: {
            out.append('[');
            const auto& arr = v.asArray();
            for (std::size_t i = 0; i < arr.size(); ++i) {
                if (i > 0) out.append(opt.itemSep);
                writeValue(out, arr[i], opt);
            }
            out.append(']');
            return;
        }
        case JsonValue::Type::Object: {
            out.append('{');
            const auto& entries = v.asObject().entries();
            if (opt.sortKeys) {
                std::vector<const JsonObject::Entry*> sorted;
                sorted.reserve(entries.size());
                for (const auto& e : entries) {
                    sorted.push_back(&e);
                }
                std::sort(sorted.begin(), sorted.end(), [](const auto* a, const auto* b) {
                    return compareCodePoints(a->first, b->first) < 0;
                });
                for (std::size_t i = 0; i < sorted.size(); ++i) {
                    if (i > 0) out.append(opt.itemSep);
                    writeJsonString(out, sorted[i]->first, opt.ensureAscii);
                    out.append(opt.keySep);
                    writeValue(out, sorted[i]->second, opt);
                }
            } else {
                for (std::size_t i = 0; i < entries.size(); ++i) {
                    if (i > 0) out.append(opt.itemSep);
                    writeJsonString(out, entries[i].first, opt.ensureAscii);
                    out.append(opt.keySep);
                    writeValue(out, entries[i].second, opt);
                }
            }
            out.append('}');
            return;
        }
    }
}

}  // namespace

std::optional<JsonValue> parseJson(QByteArrayView utf8, QString* errorOut) {
    Parser parser(utf8);
    return parser.parseRoot(errorOut);
}

std::optional<JsonValue> parseJson(const QByteArray& utf8, QString* errorOut) {
    return parseJson(QByteArrayView(utf8), errorOut);
}

std::optional<JsonValue> parseJson(const QString& text, QString* errorOut) {
    const QByteArray bytes = text.toUtf8();
    return parseJson(QByteArrayView(bytes), errorOut);
}

QByteArray dumpJsonUtf8(const JsonValue& value) {
    QByteArray out;
    out.reserve(256);
    const DumpOptions opt{/*ensureAscii=*/false, /*sortKeys=*/true, ",", ":"};
    writeValue(out, value, opt);
    return out;
}

QString dumpJson(const JsonValue& value) {
    return QString::fromUtf8(dumpJsonUtf8(value));
}

QByteArray dumpPythonDefaultJsonUtf8(const JsonValue& value) {
    QByteArray out;
    out.reserve(256);
    const DumpOptions opt{/*ensureAscii=*/true, /*sortKeys=*/false, ", ", ": "};
    writeValue(out, value, opt);
    return out;
}

QString dumpPythonDefaultJson(const JsonValue& value) {
    return QString::fromUtf8(dumpPythonDefaultJsonUtf8(value));
}

JsonArray toJsonArray(const QStringList& list) {
    JsonArray arr;
    arr.reserve(static_cast<std::size_t>(list.size()));
    for (const QString& s : list) {
        arr.emplace_back(s);
    }
    return arr;
}

QStringList toStringList(const JsonValue& value) {
    QStringList out;
    if (!value.isArray()) {
        return out;
    }
    for (const JsonValue& elem : value.asArray()) {
        if (elem.isString()) {
            out.append(elem.toString());
        }
    }
    return out;
}

}  // namespace mma::core
