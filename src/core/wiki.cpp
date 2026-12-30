#include "core/wiki.hpp"

#include "core/diagnostics.hpp"
#include "core/parser.hpp"

#include <QMap>
#include <QRegularExpression>
#include <QUrl>

#include <vector>

namespace mma::core {

namespace {

QMap<QString, QString> parseHtmlAttrs(const QString& attrText) {
    QMap<QString, QString> attrs;
    static const QRegularExpression reAttr(
        QStringLiteral("([A-Za-z0-9_:-]+)\\s*(?:=\\s*(?:\"([^\"]*)\"|'([^']*)'|([^\\s\"'=<>`]+)))?"));
    auto it = reAttr.globalMatch(attrText);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString k = m.captured(1).toLower();
        QString v;
        if (!m.captured(2).isNull()) v = m.captured(2);
        else if (!m.captured(3).isNull()) v = m.captured(3);
        else if (!m.captured(4).isNull()) v = m.captured(4);
        attrs.insert(k, htmlUnescape(v));
    }
    return attrs;
}

bool isValidWikiNumber(const QString& s) {
    static const QRegularExpression reNum(QStringLiteral("\\A[1-9][0-9]{0,3}\\z"));
    return reNum.match(s).hasMatch();
}

}  // namespace

QString WikiLookup::route() const {
    const QString title = norm(name).simplified();
    static const QRegularExpression reHasAlnum(QStringLiteral("[A-Za-z0-9]"));
    static const QRegularExpression reBad(QStringLiteral("[/\\\\?#@]|://|[\\x00-\\x1f]"));
    if (title.isEmpty() || title.size() > 120 || !reHasAlnum.match(title).hasMatch() ||
        reBad.match(title).hasMatch()) {
        throw mma::diag::AppError("Введите английское название серии без ссылок и путей.", "ValueError");
    }
    QString underscored = title;
    underscored.replace(QLatin1Char(' '), QLatin1Char('_'));
    const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(underscored, "-_()"));
    return QStringLiteral("/wiki/List_of_%1_chapters").arg(encoded);
}

QString WikiLookup::url() const {
    return QStringLiteral("https://%1%2").arg(QString::fromUtf8(kWikiHost), route());
}

Catalog parseWikiChapterHtml(const QString& html, const WikiLookup& query) {
    std::vector<bool> tables;
    std::vector<std::optional<int>> lists;
    std::optional<int> curNumber;
    QString words;
    QString latin;
    bool inLatin = false;
    QMap<int, QString> titles;

    auto anyWikitable = [&]() -> bool {
        for (bool b : tables) {
            if (b) return true;
        }
        return false;
    };

    auto finishLi = [&]() {
        if (!curNumber.has_value() || lists.empty() || !lists.back().has_value()) {
            curNumber.reset();
            return;
        }
        const int n = *curNumber;
        curNumber.reset();
        const QString text = words.simplified();
        static const QRegularExpression reQuoted(
            QStringLiteral("\\A[\"\\x{201C}](.+?)[\"\\x{201D}](?=\\s*(?:\\(|\\[|\\z))"));
        const auto m = reQuoted.match(text);
        if (!m.hasMatch() || n > 500) {
            throw mma::diag::AppError(
                "Оглавление содержит сложные позиции. Вставьте список вручную.", "ValueError");
        }
        QString title = query.romanized ? latin.trimmed() : QString();
        if (title.isEmpty()) {
            title = m.captured(1);
        }
        if (titles.contains(n) && titles.value(n) != title) {
            throw mma::diag::AppError(
                "В статье пересекаются списки глав. Уточните порядок вручную.", "ValueError");
        }
        titles.insert(n, title);
    };

    const qsizetype len = html.size();
    qsizetype pos = 0;
    while (pos < len) {
        const qsizetype lt = html.indexOf(QLatin1Char('<'), pos);
        if (lt < 0) {
            if (curNumber.has_value() && !lists.empty() && lists.back().has_value()) {
                const QString chunk = htmlUnescape(html.mid(pos));
                if (inLatin) latin.append(chunk);
                else words.append(chunk);
            }
            break;
        }
        if (lt > pos && curNumber.has_value() && !lists.empty() && lists.back().has_value()) {
            const QString chunk = htmlUnescape(html.mid(pos, lt - pos));
            if (inLatin) latin.append(chunk);
            else words.append(chunk);
        }

        // Skip HTML comments
        if (html.mid(lt, 4) == QLatin1String("<!--")) {
            const qsizetype endC = html.indexOf(QStringLiteral("-->"), lt + 4);
            pos = (endC >= 0) ? (endC + 3) : len;
            continue;
        }

        const qsizetype gt = html.indexOf(QLatin1Char('>'), lt + 1);
        if (gt < 0) break;
        const QString rawTag = html.mid(lt + 1, gt - lt - 1).trimmed();
        pos = gt + 1;
        if (rawTag.isEmpty() || rawTag.startsWith(QLatin1Char('!'))) continue;

        const bool isClosing = rawTag.startsWith(QLatin1Char('/'));
        const bool isSelfClosing = !isClosing && rawTag.endsWith(QLatin1Char('/'));
        QString body = isClosing ? rawTag.mid(1).trimmed() : rawTag;
        if (isSelfClosing) body.chop(1);

        qsizetype spaceIdx = 0;
        while (spaceIdx < body.size() && !body[spaceIdx].isSpace()) {
            ++spaceIdx;
        }
        const QString tagName = body.left(spaceIdx).toLower();
        const QString attrStr = body.mid(spaceIdx).trimmed();

        if (isClosing) {
            if (tagName == QLatin1String("table") && !tables.empty()) {
                tables.pop_back();
            } else if ((tagName == QLatin1String("ol") || tagName == QLatin1String("ul")) && !lists.empty()) {
                lists.pop_back();
            } else if (tagName == QLatin1String("i")) {
                inLatin = false;
            } else if (tagName == QLatin1String("li")) {
                finishLi();
            }
        } else {
            const QMap<QString, QString> props = parseHtmlAttrs(attrStr);
            if (tagName == QLatin1String("table")) {
                const QStringList classes = props.value(QStringLiteral("class")).split(
                    QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
                tables.push_back(classes.contains(QStringLiteral("wikitable")));
            } else if (tagName == QLatin1String("ol") || tagName == QLatin1String("ul")) {
                const QString start = props.value(QStringLiteral("start")).trimmed();
                if (tagName == QLatin1String("ol") && anyWikitable() && isValidWikiNumber(start)) {
                    lists.push_back(start.toInt());
                } else {
                    lists.push_back(std::nullopt);
                }
            } else if (tagName == QLatin1String("li") && !lists.empty() && lists.back().has_value()) {
                const QString value = props.value(QStringLiteral("value")).trimmed();
                if (!value.isEmpty() && !isValidWikiNumber(value)) {
                    throw mma::diag::AppError("Нестандартный номер главы в Wikipedia.", "ValueError");
                }
                const int num = !value.isEmpty() ? value.toInt() : *lists.back();
                curNumber = num;
                lists.back() = num + 1;
                words.clear();
                latin.clear();
            } else if (tagName == QLatin1String("i") && props.value(QStringLiteral("lang")) == QLatin1String("ja-Latn")) {
                inLatin = true;
            }
        }
    }

    if (titles.size() < 2) {
        throw mma::diag::AppError(
            "В статье нет подходящего нумерованного оглавления. Вставьте список вручную.", "ValueError");
    }

    QStringList lines;
    for (auto it = titles.constBegin(); it != titles.constEnd(); ++it) {
        lines.append(QStringLiteral("%1. %2").arg(it.key()).arg(it.value()));
    }
    return Catalog::read(query.name, query.authors, query.url(), lines.join(QLatin1Char('\n')),
                         QStringLiteral("Глава"));
}

Catalog fetchWikiCatalog(const WikiLookup& query,
                         const OnlineCancelCheck& check,
                         const HttpTransport& transport) {
    const QString fullUrl = query.url();
    if (check) check();
    mma::diag::info(QStringLiteral("Получение списка глав | provider=Wikipedia"));

    HttpFetchOptions opts;
    opts.headers.insert(QStringLiteral("User-Agent"),
                        QStringLiteral("MangaManagerAI/1.8 (bibliography; local Windows reader)"));
    opts.headers.insert(QStringLiteral("Accept"), QStringLiteral("text/html"));
    opts.headers.insert(QStringLiteral("Accept-Encoding"), QStringLiteral("identity"));
    opts.firstTimeoutMs = 15000;
    opts.retryTimeoutMs = 15000;
    opts.retryDelayMs = 0;
    opts.maxBodyBytes = kWikiMaxBodyBytes + 1;
    opts.check = check;
    opts.transport = transport;

    QByteArray raw;
    try {
        raw = httpFetchBytes(fullUrl, QStringLiteral("Wikipedia"), opts);
    } catch (const OnlineError& exc) {
        const QString msg = QString::fromUtf8(exc.what());
        if (msg.contains(QStringLiteral("404"))) {
            throw mma::diag::AppError(
                "Статьи с таким названием нет. Проверьте написание или вставьте оглавление вручную.",
                "ValueError");
        }
        if (msg.contains(QStringLiteral("HTTP "))) {
            throw mma::diag::AppError(
                QStringLiteral("Wikipedia • %1. Используйте ручной ввод.").arg(msg).toStdString(),
                "ValueError");
        }
        throw mma::diag::AppError(
            "Wikipedia недоступна. Проверьте подключение или вставьте список вручную.", "ValueError");
    }

    if (raw.size() > kWikiMaxBodyBytes) {
        throw mma::diag::AppError("Страница превышает 5 МиБ.", "ValueError");
    }
    if (check) check();

    const Catalog result = parseWikiChapterHtml(QString::fromUtf8(raw), query);
    mma::diag::info(QStringLiteral("Получено оглавление | provider=Wikipedia count=%1")
                        .arg(result.titles.size()));
    return result;
}

}  // namespace mma::core
