#include "core/catalog.hpp"

#include "core/chronology.hpp"
#include "core/diagnostics.hpp"
#include "core/parser.hpp"

#include <QDate>
#include <QMap>
#include <QRegularExpression>

namespace mma::core {

namespace {

constexpr auto kRxUnicodeCI =
    QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption;

}  // namespace

QSet<QString> catalogAuthorNames(const QString& value) {
    const QString n = norm(value);
    QSet<QString> result;
    const QString cAll = canonicalChronologyKey(n);
    if (!cAll.isEmpty()) {
        result.insert(cAll);
    }
    static const QRegularExpression rePair(QStringLiteral(R"(\A(.+?)\s*\((.+)\)\z)"));
    const QRegularExpressionMatch pair = rePair.match(n);
    if (pair.hasMatch()) {
        for (int g : {1, 2}) {
            const QString cg = canonicalChronologyKey(pair.captured(g));
            if (!cg.isEmpty()) {
                result.insert(cg);
            }
        }
    }
    return result;
}

bool Catalog::recognizes(const QString& author) const {
    const QSet<QString> target = catalogAuthorNames(author);
    if (target.isEmpty()) {
        return false;
    }
    for (const QString& a : authors) {
        const QSet<QString> known = catalogAuthorNames(a);
        for (const QString& tok : known) {
            if (target.contains(tok)) {
                return true;
            }
        }
    }
    return false;
}

QString Catalog::numbered() const {
    QStringList lines;
    lines.reserve(titles.size());
    for (qsizetype i = 0; i < titles.size(); ++i) {
        lines.append(QStringLiteral("%1. %2").arg(i + 1).arg(titles[i]));
    }
    return lines.join(QLatin1Char('\n'));
}

Catalog Catalog::read(const QString& title,
                      const QString& authorsPipeSeparated,
                      const QString& source,
                      const QString& text,
                      const QString& unit,
                      const QString& checked) {
    if (canonicalChronologyKey(title).isEmpty()) {
        throw mma::diag::AppError("Укажите название серии.", "ValueError");
    }
    if (unit != QStringLiteral("Том") && unit != QStringLiteral("Глава") &&
        unit != QStringLiteral("Выпуск")) {
        throw mma::diag::AppError("Выберите вид нумерации.", "ValueError");
    }

    static const QRegularExpression reLine(
        QStringLiteral(R"(\A(?:№|#|том|глава|выпуск)?\s*([0-9]{1,4})(?:[.):、–—-]\s*|\s+)(.+)\z)"),
        kRxUnicodeCI);

    QMap<int, QString> found;
    const QStringList lines = text.split(QRegularExpression(QStringLiteral(R"(\r\n|\r|\n)")));
    for (const QString& rawLine : lines) {
        if (rawLine.trimmed().isEmpty()) {
            continue;
        }
        const QRegularExpressionMatch m = reLine.match(norm(rawLine));
        if (!m.hasMatch()) {
            throw mma::diag::AppError("Нужны строки вида «1. Название», от 1 до 500.", "ValueError");
        }
        const int number = m.captured(1).toInt();
        const QString itemTitle = m.captured(2).trimmed();
        if (canonicalChronologyKey(itemTitle).isEmpty() || number <= 0 || number > 500) {
            throw mma::diag::AppError("Нужны строки вида «1. Название», от 1 до 500.", "ValueError");
        }
        if (found.contains(number)) {
            const QString msg = QStringLiteral("Номер %1 указан дважды.").arg(number);
            throw mma::diag::AppError(msg.toStdString(), "ValueError");
        }
        found.insert(number, itemTitle);
    }

    if (found.size() < 2) {
        throw mma::diag::AppError("Вставьте хотя бы две пронумерованные строки.", "ValueError");
    }

    const int maxNum = found.lastKey();
    if (maxNum != found.size()) {
        int missing = 1;
        for (int i = 1; i < maxNum; ++i) {
            if (!found.contains(i)) {
                missing = i;
                break;
            }
        }
        const QString msg =
            QStringLiteral("В оглавлении пропущен номер %1. Проверьте источник.").arg(missing);
        throw mma::diag::AppError(msg.toStdString(), "ValueError");
    }

    QStringList aliases;
    for (const QString& a : authorsPipeSeparated.split(QLatin1Char('|'))) {
        if (!catalogAuthorNames(a).isEmpty()) {
            aliases.append(a.trimmed());
        }
    }

    QStringList orderedTitles;
    orderedTitles.reserve(found.size());
    for (auto it = found.constBegin(); it != found.constEnd(); ++it) {
        orderedTitles.append(it.value());
    }

    Catalog cat;
    cat.title = title.trimmed();
    cat.authors = std::move(aliases);
    cat.source = source.trimmed().isEmpty() ? QStringLiteral("Введено вручную") : source.trimmed();
    cat.checked = checked.isEmpty() ? QDate::currentDate().toString(Qt::ISODate) : checked;
    cat.titles = std::move(orderedTitles);
    cat.unit = unit;
    return cat;
}

const Catalog& koboCatalog() {
    static const Catalog kobo{
        QStringLiteral("Hな義姉シリーズ"),
        {
            QStringLiteral("Shin Hijiridou Honpo (Hijiri Tsukasa)"),
            QStringLiteral("真・聖堂☆本舗 (聖☆司)"),
            QStringLiteral("True Seido☆Honpo (Sei☆Shi)"),
        },
        QStringLiteral("https://www.kobo.com/jp/ja/ebook/JmvVldGfAjyS3H-HQYMnnw"),
        QStringLiteral("2026-12-28"),
        {
            QStringLiteral("弟の性欲処理は、姉がするものだと お義姉ちゃんは思っている。"),
            QStringLiteral("お姉ちゃんと、ママと、お風呂に入ろ"),
            QStringLiteral("友達が羨むHすぎる僕のママとお姉ちゃんは、ところかまわず僕を誘惑してきます。"),
            QStringLiteral("姉の性欲処理は、弟がするものだと、義弟は思いはじめている。"),
            QStringLiteral("新しくできたママがエロすぎる日常。"),
            QStringLiteral("いつもの弟の性欲処理を、今日はラブホでしたい姉。"),
            QStringLiteral("Hな風習がある義母の田舎で、初対面の従妹とHする話。"),
            QStringLiteral("Hな風習がある田舎で、従妹と義姉と一緒にお風呂に入る話。"),
            QStringLiteral("Hな風習がある田舎の親戚が、全員スケベすぎる話。"),
            QStringLiteral("Hな風習がある我が家の、エロすぎる日常。"),
            QStringLiteral("Hな風習がある田舎の親戚が、全員スケベすぎる話。2"),
            QStringLiteral("Hな風習がある田舎からきた私は、都会のほうがHだと思った。"),
        },
        QStringLiteral("Том"),
    };
    return kobo;
}

const std::vector<Catalog>& builtinCatalogs() {
    static const std::vector<Catalog> list = {koboCatalog()};
    return list;
}

QStringList parseFlexibleToc(const QString& text) {
    static const QRegularExpression reLinePrefix(
        QStringLiteral(
            R"(\A\s*(?:№|#|vol\.?|volume|том|глава|выпуск|часть|ch\.?|part|ep\.?|episode)?\s*)"
            R"((?:\d{1,4}(?:[.,]\d{1,2})?)\s*(?:[.):、–—-]\s*|\s+))"),
        kRxUnicodeCI);
    static const QRegularExpression reMultiSpace(QStringLiteral(R"(\s+)"));

    QStringList titles;
    const QStringList lines = text.split(QRegularExpression(QStringLiteral(R"(\r\n|\r|\n)")));
    for (const QString& raw : lines) {
        QString line = norm(raw);
        line.replace(reMultiSpace, QStringLiteral(" "));
        line = line.trimmed();
        if (line.isEmpty()) {
            continue;
        }
        QString stripped = line;
        stripped.remove(reLinePrefix);
        stripped = stripChars(stripped, QStringView(u" -–—•·\t"));
        const QString value =
            (!stripped.isEmpty() && !canonicalTitle(stripped).isEmpty()) ? stripped : line;
        if (!canonicalTitle(value).isEmpty()) {
            titles.append(value);
        }
    }
    return titles;
}

std::vector<std::vector<Item>> matchTocToItems(const QStringList& tocTitles,
                                               const std::vector<Item>& items,
                                               const QString& authorHint) {
    const QString authorKey = authorHint.isEmpty() ? QString() : canonicalAuthorKey(authorHint);
    std::vector<const Item*> candidates;
    candidates.reserve(items.size());
    for (const Item& it : items) {
        if (it.offline) {
            continue;
        }
        if (!authorKey.isEmpty() && !it.author.isEmpty() &&
            canonicalAuthorKey(it.author) != authorKey) {
            continue;
        }
        candidates.push_back(&it);
    }

    std::vector<std::vector<Item>> rows;
    rows.reserve(static_cast<std::size_t>(tocTitles.size()));
    for (const QString& target : tocTitles) {
        const QString ct = canonicalTitle(target);
        std::vector<Item> matched;
        for (const Item* it : candidates) {
            QStringList localNames;
            localNames.append(it->title);
            localNames.append(it->parsed.variants);
            bool hit = false;
            for (const QString& n : localNames) {
                if (!n.isEmpty() && (canonicalTitle(n) == ct || similarTitles(n, target))) {
                    hit = true;
                    break;
                }
            }
            if (hit) {
                matched.push_back(*it);
            }
        }
        rows.push_back(std::move(matched));
    }
    return rows;
}

}  // namespace mma::core
