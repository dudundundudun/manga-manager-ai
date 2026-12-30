#include "core/research.hpp"

#include "core/chronology.hpp"
#include "core/diagnostics.hpp"
#include "core/parser.hpp"
#include "core/win_paths.hpp"

#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <random>
#include <tuple>

namespace mma::core {

namespace {

constexpr auto kRxUnicodeCI =
    QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption;

bool isAsciiDecimal(QStringView s) noexcept {
    if (s.isEmpty()) return false;
    for (QChar c : s) {
        if (c < QLatin1Char('0') || c > QLatin1Char('9')) return false;
    }
    return true;
}

QPair<QString, QString> splitTrailingDigits(const QString& title) {
    static const QRegularExpression re(QStringLiteral(R"(\A(.+?)([0-9]+)?\z)"));
    const QString c = canonicalChronologyKey(title);
    const QRegularExpressionMatch m = re.match(c);
    if (!m.hasMatch()) {
        return {QString(), QString()};
    }
    return {m.captured(1), m.captured(2)};
}

}  // namespace

int ResearchResult::found() const noexcept {
    int cnt = 0;
    for (const auto& row : rows) {
        if (!row.empty()) {
            ++cnt;
        }
    }
    return cnt;
}

JsonObject ResearchResult::buildStory(const std::vector<std::optional<ResearchCandidate>>& choices) const {
    if (choices.size() != rows.size()) {
        throw mma::diag::AppError("Изменилась длина оглавления.", "ValueError");
    }

    JsonArray entries;
    JsonArray positions;
    JsonArray reasons;
    QSet<QString> usedUids;
    QSet<QString> usedDigests;

    for (std::size_t idx = 0; idx < rows.size(); ++idx) {
        if (!choices[idx].has_value()) {
            continue;
        }
        const ResearchCandidate& choice = *choices[idx];
        const auto& row = rows[idx];
        const bool inRow = std::any_of(row.begin(), row.end(), [&](const ResearchCandidate& c) {
            return c == choice;
        });
        if (!inRow || choice.item.offline || !choice.item.conflicts.isEmpty()) {
            throw mma::diag::AppError("Проверьте состав изданий.", "ValueError");
        }
        if (usedUids.contains(choice.item.uid) || usedDigests.contains(choice.item.digest)) {
            throw mma::diag::AppError("Одно издание или его копия выбраны дважды.", "ValueError");
        }
        usedUids.insert(choice.item.uid);
        usedDigests.insert(choice.item.digest);

        entries.emplace_back(toJsonArray({choice.item.uid, choice.item.digest}));
        positions.emplace_back(static_cast<int>(idx + 1));
        reasons.emplace_back(choice.reason);
    }

    if (entries.size() < 2) {
        throw mma::diag::AppError("Для сборника нужны как минимум две позиции.", "ValueError");
    }

    JsonObject evidence;
    evidence.insert(QStringLiteral("source"), catalog.source);
    evidence.insert(QStringLiteral("checked"), catalog.checked);
    evidence.insert(QStringLiteral("unit"), catalog.unit);
    evidence.insert(QStringLiteral("count"), static_cast<int>(catalog.titles.size()));
    evidence.insert(QStringLiteral("reasons"), std::move(reasons));
    evidence.insert(QStringLiteral("model"), modelName);
    evidence.insert(QStringLiteral("engine"), engine);

    JsonObject story;
    story.insert(QStringLiteral("title"), catalog.title);
    story.insert(QStringLiteral("author"), catalog.authors.isEmpty() ? QString() : catalog.authors.first());
    story.insert(QStringLiteral("entries"), std::move(entries));
    story.insert(QStringLiteral("positions"), std::move(positions));
    story.insert(QStringLiteral("evidence"), std::move(evidence));
    return story;
}

std::vector<Item> availableForResearch(const std::vector<Item>& items,
                                       const std::vector<Series>& series,
                                       const DecisionsMap& decisions,
                                       const QString& sid) {
    QSet<QString> allowed;
    for (const Series& s : series) {
        if (s.hidden) {
            continue;
        }
        if (s.sid != sid && decisions.contains({QStringLiteral("story"), s.sid})) {
            continue;
        }
        for (const Slot& sl : s.slotList) {
            if (sl.excluded || sl.stale) {
                continue;
            }
            for (const Item& it : sl.options) {
                if (it.conflicts.isEmpty() && !it.offline) {
                    allowed.insert(it.uid);
                }
            }
        }
    }

    std::vector<Item> result;
    for (Item item : items) {
        if (!allowed.contains(item.uid) ||
            decisions.value({QStringLiteral("split"), item.uid}).toBool(false)) {
            continue;
        }
        const auto editIt = decisions.constFind({QStringLiteral("edit"), item.uid});
        if (editIt != decisions.constEnd() && editIt->isObject()) {
            const JsonObject& editObj = editIt->asObject();
            if (editObj.value(QStringLiteral("digest")).toString() != item.digest) {
                continue;
            }
            if (const JsonValue* fv = editObj.find(QStringLiteral("fields"));
                fv != nullptr && fv->isObject()) {
                applyEditFields(item, fv->asObject());
                item.conflicts.clear();
            }
        }
        const QString resolvedAuthor = resolveAuthorAlias(item.author, decisions);
        if (resolvedAuthor != item.author) {
            item.author = resolvedAuthor;
        }
        result.push_back(std::move(item));
    }
    return result;
}

ResearchCandidate describeCandidate(const Item& item) {
    static const QRegularExpression reConv(
        QStringLiteral(R"(\A\((?:C\d+|COMITIA\s*\d+|同人誌)\)\s*)"), kRxUnicodeCI);
    static const QRegularExpression reCurly(QStringLiteral(R"(\{[^{}]*\})"));
    static const QRegularExpression reMultiSpace(QStringLiteral(R"(\s+)"));

    Parsed p = item.parsed;
    QString clean = p.raw;
    clean.remove(reConv);
    const bool reparsed = (clean != p.raw);
    if (reparsed) {
        p = parse(clean);
    }

    QString title = item.title;
    const bool hasXmlSeries = !item.xml.value(QStringLiteral("Series")).toString().isEmpty();
    if (!hasXmlSeries &&
        (item.warnings.contains(QStringLiteral("Номер предположен по соседним папкам")) || reparsed)) {
        if (!p.title.isEmpty()) {
            title = p.title;
        }
    }
    title.remove(reCurly);
    title = norm(title);
    title.replace(reMultiSpace, QStringLiteral(" "));
    title = title.trimmed();

    ResearchCandidate c;
    c.item = item;
    c.title = std::move(title);
    c.author = !item.author.isEmpty() ? item.author : p.author;
    return c;
}

bool safeResearchTitle(const QString& title) {
    if (title.isEmpty() || title.size() > 400 || canonicalChronologyKey(title).isEmpty()) {
        return false;
    }
    static const QRegularExpression reUnsafe(
        QStringLiteral(R"(\\|(?:^|\s)(?:[a-z]:)?/|://|www\.|[\x00-\x1f])"),
        QRegularExpression::CaseInsensitiveOption);
    return !reUnsafe.match(title).hasMatch();
}

std::vector<ResearchCandidate> compatibleCandidates(const std::vector<Item>& items,
                                                    const Catalog& catalog) {
    std::vector<ResearchCandidate> out;
    for (const Item& item : items) {
        if (!item.conflicts.isEmpty() || item.offline) {
            continue;
        }
        const bool hasXmlSeries = !item.xml.value(QStringLiteral("Series")).toString().isEmpty();
        if (item.parsed.title.isEmpty() && !hasXmlSeries &&
            (item.title == winFileName(item.root) || item.title == winFileName(item.path))) {
            continue;
        }
        ResearchCandidate c = describeCandidate(item);
        if (!c.author.isEmpty() && !catalog.authors.isEmpty() && !catalog.recognizes(c.author)) {
            continue;
        }
        if (!canonicalChronologyKey(c.title).isEmpty()) {
            out.push_back(std::move(c));
        }
    }
    return out;
}

std::vector<QMap<QString, int>> catalogBatches(const Catalog& catalog) {
    std::vector<int> numbers;
    numbers.reserve(static_cast<std::size_t>(catalog.titles.size()));
    for (int i = 1; i <= catalog.titles.size(); ++i) {
        numbers.push_back(i);
    }
    std::mt19937 rng(631);
    std::shuffle(numbers.begin(), numbers.end(), rng);

    std::vector<QMap<QString, int>> out;
    QMap<QString, int> group;
    qsizetype byteLen = 0;
    for (int n : numbers) {
        const QString& value = catalog.titles[n - 1];
        const qsizetype valBytes = value.toUtf8().size();
        if (group.size() == 24 || byteLen + valBytes > 2600) {
            out.push_back(std::move(group));
            group.clear();
            byteLen = 0;
        }
        group.insert(QString(QLatin1Char(static_cast<char>('A' + group.size()))), n);
        byteLen += valBytes;
    }
    if (!group.isEmpty()) {
        out.push_back(std::move(group));
    }
    return out;
}

int suffixPosition(const QStringList& titles,
                   int proposed,
                   const QString& query,
                   const QStringList& localTitles) {
    if (proposed < 1 || proposed > titles.size()) {
        return proposed;
    }
    const auto [base, digit] = splitTrailingDigits(query);
    const auto [root, _unused] = splitTrailingDigits(titles[proposed - 1]);

    std::vector<QPair<int, QString>> family;
    QSet<QString> familyDigits;
    for (int idx = 0; idx < titles.size(); ++idx) {
        const auto [tBase, tDig] = splitTrailingDigits(titles[idx]);
        if (tBase == root) {
            family.emplace_back(idx + 1, tDig);
            familyDigits.insert(tDig);
        }
    }
    if (family.size() < 2) {
        return proposed;
    }

    QSet<QString> siblings;
    for (const QString& local : localTitles) {
        const auto [lBase, lDig] = splitTrailingDigits(local);
        if (lBase == base) {
            siblings.insert(lDig);
        }
    }
    if (siblings.size() < 2) {
        return proposed;
    }
    for (const QString& s : siblings) {
        if (!familyDigits.contains(s)) {
            return proposed;
        }
    }

    std::vector<int> matches;
    for (const auto& [n, d] : family) {
        if (d == digit) {
            matches.push_back(n);
        }
    }
    return matches.size() == 1 ? matches.front() : proposed;
}

QString explicitNumber(const Item& item, const QString& unit) {
    if (unit == QStringLiteral("Том")) {
        return item.volume;
    }
    if (!item.warnings.contains(QStringLiteral("Номер предположен по соседним папкам"))) {
        return item.number;
    }
    return {};
}

ResearchResult investigateOffline(const std::vector<Item>& items,
                                  const Catalog& catalog,
                                  const std::function<void(int, int, const QString&)>& progress,
                                  const std::function<void()>& check) {
    return investigateWithModel(items, catalog, std::nullopt, nullptr, progress, check);
}

ResearchResult investigateWithModel(const std::vector<Item>& items,
                                    const Catalog& catalog,
                                    const std::optional<LocalModel>& model,
                                    Store* store,
                                    const std::function<void(int, int, const QString&)>& progress,
                                    const std::function<void()>& check,
                                    const LocalSessionOptions& sessionOpts) {
    auto checkCancel = [&]() {
        if (check) check();
    };
    auto reportProgress = [&](int done, int total, const QString& msg) {
        if (progress) progress(done, total, msg);
    };

    ResearchResult result;
    result.catalog = catalog;
    result.rows.resize(static_cast<std::size_t>(catalog.titles.size()));
    if (model.has_value()) {
        const ModelProfile& prof = model->profile();
        result.modelName = prof.name;
        result.engine = prof.engine();
    }

    QStringList titleOrder;
    QHash<QString, std::vector<ResearchCandidate>> byTitle;
    const QString catTitleCanon = canonicalChronologyKey(catalog.title);

    for (const ResearchCandidate& candidate : compatibleCandidates(items, catalog)) {
        checkCancel();
        result.considered += 1;
        const QString num = explicitNumber(candidate.item, catalog.unit);
        if (!num.isEmpty() && canonicalChronologyKey(candidate.title) == catTitleCanon) {
            if (isAsciiDecimal(num)) {
                const int n = num.toInt();
                if (n > 0 && n <= static_cast<int>(result.rows.size())) {
                    ResearchCandidate hit = candidate;
                    hit.reason = QStringLiteral("Серия и номер");
                    result.rows[static_cast<std::size_t>(n - 1)].push_back(std::move(hit));
                    continue;
                }
            }
            result.unanswered += 1;
            continue;
        }
        if (!byTitle.contains(candidate.title)) {
            titleOrder.append(candidate.title);
        }
        byTitle[candidate.title].push_back(candidate);
    }

    mma::diag::info(QStringLiteral("Сверка с оглавлением | titles=%1 candidates=%2 model=%3 engine=%4")
                        .arg(catalog.titles.size())
                        .arg(result.considered)
                        .arg(result.modelName.isEmpty() ? QStringLiteral("off") : result.modelName)
                        .arg(result.engine.isEmpty() ? QStringLiteral("off") : result.engine));

    QHash<QString, std::vector<int>> exact;
    for (int i = 0; i < catalog.titles.size(); ++i) {
        exact[canonicalChronologyKey(catalog.titles[i])].push_back(i + 1);
    }

    const auto packs = catalogBatches(catalog);
    bool safeCatalog = true;
    for (const QString& t : catalog.titles) {
        if (!safeResearchTitle(t)) {
            safeCatalog = false;
            break;
        }
    }

    std::optional<JsonValue> identity;
    LocalAiSession activeSession;

    auto ask = [&](const JsonValue& optionsVal,
                   const QStringList& validCodes,
                   const QString& query,
                   bool verify) -> QString {
        checkCancel();
        if (!identity.has_value()) {
            identity = modelFingerprint(*model, sessionOpts.homeDir);
        }
        const QString prompt = verify ? localVerifyPrompt() : localMatchPrompt();
        const QString token =
            QStringLiteral("ai/") +
            identifier(JsonArray{QStringLiteral("titles-v1"), prompt, *identity, optionsVal, query});
        if (store != nullptr) {
            const auto cached = store->get(token);
            if (cached.has_value() && cached->isString() &&
                validCodes.contains(cached->toString())) {
                result.cached += 1;
                return cached->toString();
            }
        }
        if (!activeSession.isOpen()) {
            reportProgress(0, 0, QStringLiteral("Подготовка %1 · %2").arg(result.modelName, result.engine));
            activeSession = LocalAiSession::open(*model, check, sessionOpts);
        }
        checkCancel();
        result.requests += 1;
        const QString code = activeSession.predict(optionsVal, query, verify);
        if (!validCodes.contains(code)) {
            throw ModelError(QStringLiteral("Неизвестный код ответа модели."));
        }
        if (store != nullptr) {
            store->set(token, JsonValue(code));
        }
        mma::diag::info(QStringLiteral("Ответ модели | model=%1 query=%2 verify=%3 code=%4")
                            .arg(result.modelName, token.mid(3, 12))
                            .arg(verify ? QStringLiteral("true") : QStringLiteral("false"))
                            .arg(code));
        return code;
    };

    const int totalTitles = static_cast<int>(titleOrder.size());
    for (int idx = 0; idx < totalTitles; ++idx) {
        checkCancel();
        reportProgress(idx, totalTitles, QStringLiteral("Сверка названий"));
        const QString& title = titleOrder[idx];
        const auto& copies = byTitle[title];

        std::vector<int> hits;
        const auto exactIt = exact.constFind(canonicalChronologyKey(title));
        if (exactIt != exact.constEnd()) {
            hits = exactIt.value();
        }
        QString reason = QStringLiteral("Совпало название");

        if (hits.empty() && model.has_value() && result.failure.isEmpty()) {
            bool skipStoreRow = false;
            try {
                if (!safeCatalog) {
                    throw ModelError(
                        QStringLiteral("В оглавлении есть длинный заголовок, ссылка или путь."));
                }
                if (!safeResearchTitle(title)) {
                    result.unanswered += 1;
                    continue;
                }
                reason = result.modelName;
                for (const QMap<QString, int>& pack : packs) {
                    JsonObject optionsObj;
                    QStringList validCodes;
                    for (auto it = pack.constBegin(); it != pack.constEnd(); ++it) {
                        optionsObj.insert(it.key(), catalog.titles[it.value() - 1]);
                        validCodes.append(it.key());
                    }
                    validCodes.append(QStringLiteral("NONE"));
                    const QString code = ask(JsonValue(std::move(optionsObj)), validCodes, title, false);
                    if (code != QStringLiteral("NONE")) {
                        hits.push_back(pack.value(code));
                    }
                }
                if (hits.size() > 1) {
                    result.unanswered += 1;
                    continue;
                }
                if (hits.size() == 1) {
                    result.proposed.insert(title, hits.front());
                    const int chosen = suffixPosition(catalog.titles, hits.front(), title, titleOrder);
                    if (chosen != hits.front()) {
                        mma::diag::info(
                            QStringLiteral("Различены номера в подзаголовках | previous=%1 proposed=%2")
                                .arg(hits.front())
                                .arg(chosen));
                        hits = {chosen};
                        reason += QStringLiteral(" + номер");
                    }
                    const bool anyHasAuthor = std::any_of(
                        copies.begin(), copies.end(),
                        [](const ResearchCandidate& c) { return !c.author.isEmpty(); });
                    if (!anyHasAuthor) {
                        const QStringList verifyCodes = {
                            QStringLiteral("YES"), QStringLiteral("NO"), QStringLiteral("UNKNOWN")};
                        const QString verdict = ask(
                            JsonValue(catalog.titles[chosen - 1]), verifyCodes, title, true);
                        if (verdict != QStringLiteral("YES")) {
                            result.rejected += 1;
                            if (verdict == QStringLiteral("UNKNOWN")) {
                                result.unanswered += 1;
                            }
                            skipStoreRow = true;
                        }
                    }
                }
            } catch (const ModelError& exc) {
                mma::diag::fault(QStringLiteral("Локальная модель недоступна"), exc, true);
                result.failure = QString::fromUtf8(exc.what());
                hits.clear();
            } catch (const mma::diag::AppError& exc) {
                mma::diag::fault(QStringLiteral("Локальная модель недоступна"), exc, true);
                result.failure = QStringLiteral(
                    "Ошибка запуска %1. Проверьте установку и доступ к файлам.").arg(result.engine);
                hits.clear();
            }
            if (skipStoreRow) {
                continue;
            }
        }

        if (!hits.empty()) {
            for (const ResearchCandidate& candidate : copies) {
                const QString num = explicitNumber(candidate.item, catalog.unit);
                int pos = 0;
                if (!num.isEmpty()) {
                    if (!isAsciiDecimal(num)) {
                        result.unanswered += 1;
                        continue;
                    }
                    const int n = num.toInt();
                    if (std::find(hits.begin(), hits.end(), n) == hits.end()) {
                        result.unanswered += 1;
                        continue;
                    }
                    pos = n;
                } else if (hits.size() == 1) {
                    pos = hits.front();
                } else {
                    result.unanswered += 1;
                    continue;
                }
                ResearchCandidate matched = candidate;
                matched.reason = reason;
                result.rows[static_cast<std::size_t>(pos - 1)].push_back(std::move(matched));
            }
        } else if (!model.has_value() || !result.failure.isEmpty()) {
            result.unanswered += 1;
        } else {
            result.unmatched += 1;
        }
    }

    activeSession.close();
    checkCancel();

    const QSet<QString> primary =
        catalog.authors.isEmpty() ? QSet<QString>{} : catalogAuthorNames(catalog.authors.first());
    auto intersectsPrimary = [&](const QString& author) {
        const QSet<QString> ns = catalogAuthorNames(author);
        for (const QString& tok : ns) {
            if (primary.contains(tok)) return true;
        }
        return false;
    };

    for (auto& row : result.rows) {
        std::sort(row.begin(), row.end(), [&](const ResearchCandidate& a, const ResearchCandidate& b) {
            auto rank = [&](const ResearchCandidate& c) {
                const bool notPrimary = !intersectsPrimary(c.author);
                const bool noAuthor = c.author.isEmpty();
                const bool notExact = (c.reason != QStringLiteral("Совпало название") &&
                                       c.reason != QStringLiteral("Серия и номер"));
                const bool noLang = c.item.lang.isEmpty();
                const qsizetype negPages = -static_cast<qsizetype>(c.item.pages.size());
                return std::tuple{notPrimary, noAuthor, notExact, noLang, negPages};
            };
            const auto ra = rank(a);
            const auto rb = rank(b);
            if (ra != rb) return ra < rb;
            return compareCodePoints(casefold(a.item.path), casefold(b.item.path)) < 0;
        });
    }

    reportProgress(totalTitles, totalTitles, QStringLiteral("Сверка завершена"));
    int totalEditions = 0;
    for (const auto& row : result.rows) {
        totalEditions += static_cast<int>(row.size());
    }
    mma::diag::info(QStringLiteral("Сверка завершена | found=%1 editions=%2 requests=%3 cached=%4 unanswered=%5")
                        .arg(result.found())
                        .arg(totalEditions)
                        .arg(result.requests)
                        .arg(result.cached)
                        .arg(result.unanswered));
    return result;
}

}  // namespace mma::core
