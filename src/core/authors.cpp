#include "core/authors.hpp"

#include "core/diagnostics.hpp"
#include "core/parser.hpp"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QSqlQuery>

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

namespace mma::core {

namespace {

constexpr auto kRxUnicode = QRegularExpression::UseUnicodePropertiesOption;
constexpr auto kRxUnicodeCI =
    QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption;

QString alnumKey(const QString& value) {
    static const QRegularExpression reNonWord(QStringLiteral(R"([\W_]+)"), kRxUnicode);
    QString out = key(value);
    out.remove(reNonWord);
    return out;
}

QString circlePart(const QString& author) {
    static const QRegularExpression rePair(QStringLiteral(R"(\A(.+?)\s*\(([^()]+)\)\z)"));
    const QRegularExpressionMatch m = rePair.match(norm(author));
    return m.hasMatch() ? m.captured(1).trimmed() : QString();
}

QSet<QString> authorTokens(const QString& author) {
    const QString text = norm(author);
    if (text.isEmpty()) {
        return {};
    }
    static const QRegularExpression reSep(QStringLiteral(R"([(),|×/]+)"));
    QSet<QString> out;
    for (const QString& part : text.split(reSep, Qt::SkipEmptyParts)) {
        const QString k = key(part);
        if (k.size() >= 3) {
            out.insert(k);
        }
        const QString ak = alnumKey(part);
        if (ak.size() >= 4) {
            out.insert(ak);
        }
    }
    return out;
}

bool hasUpperChar(const QString& s) {
    for (QChar c : s) {
        if (c.isUpper()) {
            return true;
        }
    }
    return false;
}

bool hasLatinOrCyrillic(const QString& s) {
    static const QRegularExpression re(QStringLiteral(R"([a-zа-яё])"), kRxUnicodeCI);
    return re.match(s).hasMatch();
}

QString pickPairWinner(const QString& nameA, int countA, const QString& nameB, int countB) {
    auto score = [](const QString& name, int count) {
        const bool hasParens = name.contains(QLatin1Char('(')) && name.contains(QLatin1Char(')'));
        const bool noCollab = !name.contains(QChar(0x00D7)) &&  // ×
                              !name.contains(QChar(0x2715)) &&  // ✕
                              !name.contains(QChar(0x2716));    // ✖
        const bool noCommaPipe = !name.contains(QLatin1Char(',')) && !name.contains(QLatin1Char('|'));
        const bool hasCaps = hasUpperChar(name);
        return std::tuple{hasParens && noCollab, count, noCollab, noCommaPipe, hasCaps, -name.size()};
    };
    return score(nameA, countA) >= score(nameB, countB) ? nameA : nameB;
}

const QSet<QString>& titleStopWords() {
    static const QSet<QString> words = {
        QStringLiteral("the"),         QStringLiteral("and"),          QStringLiteral("for"),
        QStringLiteral("with"),        QStringLiteral("from"),         QStringLiteral("that"),
        QStringLiteral("this"),        QStringLiteral("into"),         QStringLiteral("your"),
        QStringLiteral("his"),         QStringLiteral("her"),          QStringLiteral("our"),
        QStringLiteral("was"),         QStringLiteral("were"),         QStringLiteral("are"),
        QStringLiteral("not"),         QStringLiteral("but"),          QStringLiteral("all"),
        QStringLiteral("one"),         QStringLiteral("two"),          QStringLiteral("part"),
        QStringLiteral("vol"),         QStringLiteral("volume"),       QStringLiteral("ch"),
        QStringLiteral("chap"),        QStringLiteral("chapter"),      QStringLiteral("chapters"),
        QStringLiteral("side"),        QStringLiteral("story"),        QStringLiteral("stories"),
        QStringLiteral("extra"),       QStringLiteral("omake"),        QStringLiteral("bangai"),
        QStringLiteral("bangaihen"),   QStringLiteral("special"),      QStringLiteral("bonus"),
        QStringLiteral("compilation"), QStringLiteral("soushuuhen"),   QStringLiteral("kanketsuhen"),
        QStringLiteral("final"),       QStringLiteral("epilogue"),     QStringLiteral("prologue"),
        QStringLiteral("digital"),     QStringLiteral("english"),      QStringLiteral("russian"),
        QStringLiteral("japanese"),    QStringLiteral("mtl"),          QStringLiteral("raw"),
        QStringLiteral("decensored"),  QStringLiteral("uncensored"),   QStringLiteral("censored"),
        QStringLiteral("full"),        QStringLiteral("color"),        QStringLiteral("comic"),
        QStringLiteral("anthology"),   QStringLiteral("doujinshi"),    QStringLiteral("manga"),
        QStringLiteral("original"),    QStringLiteral("zenpen"),       QStringLiteral("chuhen"),
        QStringLiteral("kouhen"),      QStringLiteral("zoku"),         QStringLiteral("hen"),
        QStringLiteral("edition"),     QStringLiteral("no"),           QStringLiteral("ga"),
        QStringLiteral("wa"),          QStringLiteral("wo"),           QStringLiteral("ni"),
        QStringLiteral("de"),          QStringLiteral("to"),           QStringLiteral("mo"),
        QStringLiteral("kara"),        QStringLiteral("made"),         QStringLiteral("shita"),
        QStringLiteral("suru"),        QStringLiteral("iru"),          QStringLiteral("aru"),
        QStringLiteral("naru"),        QStringLiteral("koto"),         QStringLiteral("mono"),
        QStringLiteral("hito"),        QStringLiteral("boku"),         QStringLiteral("ore"),
        QStringLiteral("watashi"),     QStringLiteral("kimi"),         QStringLiteral("kanojo"),
        QStringLiteral("tsuma"),       QStringLiteral("haha"),         QStringLiteral("mama"),
        QStringLiteral("ane"),         QStringLiteral("imouto"),       QStringLiteral("sensei"),
        QStringLiteral("shoujo"),      QStringLiteral("otoko"),        QStringLiteral("onna"),
        QStringLiteral("sex"),         QStringLiteral("hentai"),       QStringLiteral("netorare"),
        QStringLiteral("ntr"),         QStringLiteral("love"),         QStringLiteral("girl"),
        QStringLiteral("girls"),       QStringLiteral("boy"),          QStringLiteral("boys"),
        QStringLiteral("wife"),        QStringLiteral("mother"),       QStringLiteral("sister"),
        QStringLiteral("brother"),     QStringLiteral("school"),       QStringLiteral("class"),
        QStringLiteral("summer"),      QStringLiteral("winter"),       QStringLiteral("night"),
        QStringLiteral("morning"),     QStringLiteral("эпилог"),       QStringLiteral("пролог"),
        QStringLiteral("глава"),       QStringLiteral("том"),          QStringLiteral("часть"),
        QStringLiteral("бонус"),       QStringLiteral("экстра"),       QStringLiteral("история"),
        QStringLiteral("манга"),
    };
    return words;
}

const QSet<QString>& genericUnassignedTitles() {
    static const QSet<QString> set = {
        QStringLiteral("original"),
        QStringLiteral("extra"),
        QStringLiteral("omake"),
        QStringLiteral("bonus"),
        QStringLiteral("untitled"),
        QStringLiteral("manga"),
        QStringLiteral("doujinshi"),
        QStringLiteral("anthology"),
        QStringLiteral("манга"),
        QStringLiteral("разное"),
        QStringLiteral("новое"),
        QStringLiteral("без названия"),
        QStringLiteral("сборник"),
    };
    return set;
}

bool isAllDigits(QStringView s) noexcept {
    if (s.isEmpty()) return false;
    for (QChar c : s) {
        if (!c.isDigit()) return false;
    }
    return true;
}

QSet<QString> titleTokens(const QString& title) {
    const QString s = casefold(norm(title));
    if (s.isEmpty()) {
        return {};
    }
    QSet<QString> out;
    static const QRegularExpression reCompound(QStringLiteral(R"([a-zа-яё]{3,}-[a-zа-яё]{2,})"), kRxUnicode);
    static const QRegularExpression reWord(
        QStringLiteral(R"([a-zа-яё]{3,}|[\x{3040}-\x{30ff}\x{4e00}-\x{9fff}]{3,})"), kRxUnicode);

    auto itComp = reCompound.globalMatch(s);
    while (itComp.hasNext()) {
        const QString comp = itComp.next().captured(0);
        if (!titleStopWords().contains(comp)) {
            out.insert(comp);
        }
    }
    auto itWord = reWord.globalMatch(s);
    while (itWord.hasNext()) {
        const QString word = itWord.next().captured(0);
        if (!titleStopWords().contains(word) && !isAllDigits(word)) {
            out.insert(word);
        }
    }
    return out;
}

}  // namespace

void applyEditFields(Item& item, const JsonObject& fields) {
    if (const JsonValue* v = fields.find(QStringLiteral("title"))) item.title = v->toString();
    if (const JsonValue* v = fields.find(QStringLiteral("author"))) item.author = v->toString();
    if (const JsonValue* v = fields.find(QStringLiteral("number"))) item.number = v->toString();
    if (const JsonValue* v = fields.find(QStringLiteral("volume"))) item.volume = v->toString();
    if (const JsonValue* v = fields.find(QStringLiteral("lang"))) item.lang = v->toString();
    if (const JsonValue* v = fields.find(QStringLiteral("translator"))) item.translator = v->toString();
    if (const JsonValue* v = fields.find(QStringLiteral("marker"))) item.marker = v->toString();
    if (const JsonValue* v = fields.find(QStringLiteral("release_source"))) {
        item.releaseSource = v->toString();
    }
}

QString preferredAuthorDisplay(const QStringList& variants) {
    QHash<QString, int> counts;
    QStringList order;
    for (const QString& v : variants) {
        const QString clean = cleanAuthorName(v);
        if (clean.isEmpty()) {
            continue;
        }
        if (!counts.contains(clean)) {
            order.append(clean);
        }
        counts[clean] += 1;
    }
    if (order.isEmpty()) {
        return {};
    }

    auto rank = [&](const QString& name) {
        const bool hasParens = name.contains(QLatin1Char('(')) && name.contains(QLatin1Char(')'));
        const bool noCommaPipe = !name.contains(QLatin1Char(',')) && !name.contains(QLatin1Char('|'));
        const bool hasCaps = hasUpperChar(name);
        return std::tuple{hasParens, noCommaPipe, hasCaps, counts.value(name), name.size()};
    };

    QString best = order.first();
    auto bestRank = rank(best);
    for (qsizetype i = 1; i < order.size(); ++i) {
        const auto curRank = rank(order[i]);
        if (curRank > bestRank) {
            best = order[i];
            bestRank = curRank;
        }
    }
    return best;
}

QMap<QString, QString> buildAuthorDisplayMap(const std::vector<Item>& items) {
    QMap<QString, QStringList> buckets;
    for (const Item& it : items) {
        if (!it.author.isEmpty()) {
            const QString ak = canonicalAuthorKey(it.author);
            if (!ak.isEmpty()) {
                buckets[ak].append(it.author);
            }
        }
    }
    QMap<QString, QString> out;
    for (auto it = buckets.constBegin(); it != buckets.constEnd(); ++it) {
        out.insert(it.key(), preferredAuthorDisplay(it.value()));
    }
    return out;
}

QString resolveAuthorAlias(const QString& author, const DecisionsMap& decisions) {
    QString current = cleanAuthorName(author);
    if (current.isEmpty() || decisions.isEmpty()) {
        return current;
    }
    QSet<QString> visited;
    for (int step = 0; step < 12; ++step) {
        const QString rawK = key(current);
        const QString canK = canonicalAuthorKey(current);
        if (visited.contains(rawK)) {
            break;
        }
        visited.insert(rawK);

        auto it = decisions.constFind({QStringLiteral("alias"), rawK});
        if (it == decisions.constEnd() && !canK.isEmpty() && canK != rawK) {
            it = decisions.constFind({QStringLiteral("alias"), canK});
        }
        if (it == decisions.constEnd() || it->isNull()) {
            break;
        }
        const QString nxtRaw = it->toString();
        if (nxtRaw.isEmpty()) {
            break;
        }
        const QString nxtClean = cleanAuthorName(nxtRaw);
        if (nxtClean.isEmpty() || key(nxtClean) == rawK) {
            break;
        }
        current = nxtClean;
    }
    return current;
}

std::vector<Item> applyEffectiveItems(const std::vector<Item>& items, const DecisionsMap& decisions) {
    std::vector<Item> result;
    result.reserve(items.size());
    for (Item it : items) {
        const auto editIt = decisions.constFind({QStringLiteral("edit"), it.uid});
        if (editIt != decisions.constEnd() && editIt->isObject()) {
            const JsonObject& editObj = editIt->asObject();
            if (editObj.value(QStringLiteral("digest")).toString() == it.digest) {
                if (const JsonValue* fv = editObj.find(QStringLiteral("fields"));
                    fv != nullptr && fv->isObject()) {
                    applyEditFields(it, fv->asObject());
                    it.conflicts.clear();
                }
            }
        }
        if (!it.author.isEmpty()) {
            const QString resolved = resolveAuthorAlias(it.author, decisions);
            if (resolved != it.author) {
                it.author = resolved;
            }
        }
        result.push_back(std::move(it));
    }
    return result;
}

QString matchExistingAuthor(const QString& candidate, const QMap<QString, QString>& existingDisplayMap) {
    const QString clean = cleanAuthorName(candidate);
    if (clean.isEmpty() || existingDisplayMap.isEmpty()) {
        return clean;
    }
    const QString canK = canonicalAuthorKey(clean);
    if (!canK.isEmpty() && existingDisplayMap.contains(canK)) {
        return existingDisplayMap.value(canK);
    }
    const QString candAlnum = alnumKey(!canK.isEmpty() ? canK : clean);
    if (candAlnum.size() >= 4) {
        for (auto it = existingDisplayMap.constBegin(); it != existingDisplayMap.constEnd(); ++it) {
            if (alnumKey(it.key()) == candAlnum || alnumKey(it.value()) == candAlnum) {
                return it.value();
            }
        }
    }
    return clean;
}

MergeAuthorsResult mergeAuthorsInStore(Store& store,
                                       const std::vector<Item>& rawItems,
                                       const DecisionsMap& decisions,
                                       const QStringList& sourceKeys,
                                       const QString& targetName) {
    const QString target = cleanAuthorName(targetName);
    if (target.isEmpty()) {
        throw mma::diag::AppError("Имя автора не может быть пустым.", "ValueError");
    }

    QSet<QString> srcSet;
    for (const QString& k : sourceKeys) {
        if (!k.isEmpty() && k != QLatin1String("__all__") && k != QLatin1String("__none__")) {
            srcSet.insert(k);
        }
    }
    if (srcSet.isEmpty()) {
        return {};
    }

    const QString targetRawK = key(target);
    const QString targetCanK = canonicalAuthorKey(target);

    QMap<QString, QString> rawVariants;  // subject_key -> human label
    int affectedItems = 0;

    for (const Item& it : rawItems) {
        QString baseAuthor = it.author;
        const auto editIt = decisions.constFind({QStringLiteral("edit"), it.uid});
        if (editIt != decisions.constEnd() && editIt->isObject()) {
            const JsonObject& editObj = editIt->asObject();
            if (editObj.value(QStringLiteral("digest")).toString() == it.digest) {
                if (const JsonValue* fv = editObj.find(QStringLiteral("fields"));
                    fv != nullptr && fv->isObject()) {
                    baseAuthor = fv->asObject().value(QStringLiteral("author")).toString();
                }
            }
        }
        if (baseAuthor.isEmpty()) {
            continue;
        }
        const QString effective = resolveAuthorAlias(baseAuthor, decisions);
        const QString effK = canonicalAuthorKey(effective);
        if (srcSet.contains(effK)) {
            ++affectedItems;
            for (const QString& cand : {baseAuthor, effective}) {
                const QString rk = key(cand);
                if (!rk.isEmpty() && !rawVariants.contains(rk)) {
                    rawVariants.insert(rk, cand);
                }
            }
        }
    }

    // Re-point any existing alias entries that currently resolve into srcSet
    for (auto it = decisions.constBegin(); it != decisions.constEnd(); ++it) {
        const QString& kind = it.key().first;
        const QString& subj = it.key().second;
        if (kind != QLatin1String("alias") || subj.isEmpty() || it->isNull()) {
            continue;
        }
        const QString valStr = it->toString();
        if (valStr.isEmpty()) {
            continue;
        }
        const QString resolvedVal = resolveAuthorAlias(valStr, decisions);
        if (srcSet.contains(canonicalAuthorKey(resolvedVal)) || srcSet.contains(subj)) {
            if (!rawVariants.contains(subj)) {
                rawVariants.insert(subj, valStr);
            }
        }
    }

    for (const QString& sk : srcSet) {
        if (!rawVariants.contains(sk)) {
            rawVariants.insert(sk, sk);
        }
    }

    // Clear any old alias on the target itself so we never create a cycle
    if (decisions.contains({QStringLiteral("alias"), targetRawK})) {
        store.decide(QStringLiteral("alias"), targetRawK, std::nullopt);
    }
    if (!targetCanK.isEmpty() && targetCanK != targetRawK &&
        decisions.contains({QStringLiteral("alias"), targetCanK})) {
        const QString curTargetVal = decisions.value({QStringLiteral("alias"), targetCanK}).toString();
        if (srcSet.contains(targetCanK) || key(curTargetVal) != targetRawK) {
            store.decide(QStringLiteral("alias"), targetCanK, std::nullopt);
        }
    }

    int written = 0;
    for (auto it = rawVariants.constBegin(); it != rawVariants.constEnd(); ++it) {
        const QString& subjK = it.key();
        const QString& label = it.value();
        if (subjK == targetRawK) {
            continue;
        }
        if (subjK == targetCanK && key(target) == targetCanK) {
            continue;
        }
        store.decide(QStringLiteral("alias"), subjK, JsonValue(target), label);
        ++written;
    }

    return {affectedItems, written};
}

std::vector<AuthorAliasEntry> aliasesForAuthor(const QString& authorKey,
                                               const QString& displayName,
                                               const Store& store) {
    if (authorKey.isEmpty() || authorKey == QLatin1String("__all__") ||
        authorKey == QLatin1String("__none__") || store.isClosed()) {
        return {};
    }
    const DecisionsMap decs = store.decisions();
    QSqlQuery q = store.exec(
        QStringLiteral("SELECT subject, label, value FROM decisions WHERE kind='alias' ORDER BY subject"));
    std::vector<AuthorAliasEntry> out;
    const QString dispKey = key(displayName);
    while (q.next()) {
        const QString subj = q.value(0).toString();
        const QString rawLabel = q.value(1).toString();
        const QString rawVal = decs.value({QStringLiteral("alias"), subj}).toString();
        const QString val = resolveAuthorAlias(rawVal, decs);
        if (canonicalAuthorKey(val) == authorKey) {
            const QString labelTxt = (!rawLabel.trimmed().isEmpty() ? rawLabel : subj).trimmed();
            if (key(labelTxt) == dispKey) {
                continue;
            }
            out.push_back({subj, labelTxt, val});
        }
    }
    return out;
}

int unmergeAuthorAliases(Store& store, const QStringList& subjects) {
    int removed = 0;
    for (const QString& subj : subjects) {
        if (!subj.isEmpty()) {
            store.decide(QStringLiteral("alias"), subj, std::nullopt);
            ++removed;
        }
    }
    return removed;
}

std::vector<DuplicateAuthorPair> findDuplicateAuthorCandidates(
    const std::vector<Item>& items,
    const QMap<QString, QString>* displayMap) {
    QMap<QString, QString> ownedMap;
    if (displayMap == nullptr) {
        ownedMap = buildAuthorDisplayMap(items);
        displayMap = &ownedMap;
    }

    QMap<QString, int> counts;
    for (const Item& it : items) {
        if (!it.author.isEmpty()) {
            const QString ak = canonicalAuthorKey(it.author);
            if (!ak.isEmpty()) {
                counts[ak] += 1;
            }
        }
    }

    struct Entry {
        QString ak;
        QString disp;
        int count = 0;
        QString al;
        QString dal;
        QString circ;
        QSet<QString> tokens;
    };

    std::vector<Entry> entries;
    entries.reserve(static_cast<std::size_t>(counts.size()));
    for (auto it = counts.constBegin(); it != counts.constEnd(); ++it) {
        const QString& ak = it.key();
        const QString disp = displayMap->value(ak, ak);
        entries.push_back({
            ak,
            disp,
            it.value(),
            alnumKey(ak),
            alnumKey(disp),
            alnumKey(circlePart(disp)),
            authorTokens(disp),
        });
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        return natural(a.disp) < natural(b.disp);
    });

    std::vector<DuplicateAuthorPair> pairs;
    QSet<QPair<QString, QString>> seen;
    const std::size_t n = entries.size();

    for (std::size_t i = 0; i < n; ++i) {
        const Entry& a = entries[i];
        for (std::size_t j = i + 1; j < n; ++j) {
            const Entry& b = entries[j];
            const QPair<QString, QString> pairId{a.ak, b.ak};
            if (seen.contains(pairId)) {
                continue;
            }

            QString reason;
            QString confidence = QStringLiteral("medium");

            // 1. Exact alphanumeric match
            if (a.al.size() >= 4 && (a.al == b.al || (a.dal.size() >= 4 && a.dal == b.dal))) {
                reason = QStringLiteral("Отличаются только пробелами или знаками");
                confidence = QStringLiteral("high");
            }
            // 2. Same circle name in 'Circle (Artist)'
            else if (!a.circ.isEmpty() && !b.circ.isEmpty() && a.circ.size() >= 4 && a.circ == b.circ) {
                reason = QStringLiteral("Один и тот же кружок");
                confidence = QStringLiteral("high");
            }
            // 3. Collab / sub-brand suffix like "ANIM" vs "ANIM×ノーリミット"
            else {
                const QString ka = key(a.disp);
                const QString kb = key(b.disp);
                const QString& shortK = (ka.size() <= kb.size()) ? ka : kb;
                const QString& longK = (ka.size() <= kb.size()) ? kb : ka;
                if (shortK.size() >= 3 && longK.startsWith(shortK)) {
                    const QString rest = longK.mid(shortK.size()).trimmed();
                    if (!rest.isEmpty()) {
                        const QChar ch = rest.front();
                        if (ch == QChar(0x00D7) || ch == QChar(0x2715) || ch == QChar(0x2716) ||
                            ch == QLatin1Char('/') || ch == QLatin1Char('+') || ch == QLatin1Char('&') ||
                            ch == QChar(0x30FB) || ch == QLatin1Char('(')) {
                            reason = QStringLiteral("Похоже на совместный релиз / вариант имени");
                            confidence = QStringLiteral("high");
                        }
                    }
                }
            }

            // 4. Shared alias / circle token across '|' or ','
            if (reason.isEmpty()) {
                for (const QString& tok : a.tokens) {
                    if (tok.size() >= 5 && b.tokens.contains(tok)) {
                        reason = QStringLiteral("Совпадает часть имени или псевдоним");
                        confidence = QStringLiteral("medium");
                        break;
                    }
                }
            }

            // 5. Probable typo / minor romanization difference on Latin/Cyrillic names
            if (reason.isEmpty() && a.al.size() >= 6 && b.al.size() >= 6) {
                if (hasLatinOrCyrillic(a.al) && hasLatinOrCyrillic(b.al)) {
                    const qsizetype lenDiff = std::abs(a.al.size() - b.al.size());
                    if (lenDiff <= 2 && a.al.front() == b.al.front()) {
                        const double ratio = sequenceMatcherRatio(a.al, b.al);
                        if (ratio >= 0.87) {
                            reason = QStringLiteral("Очень похожие имена (возможна опечатка)");
                            confidence = (ratio >= 0.90) ? QStringLiteral("high") : QStringLiteral("medium");
                        }
                    }
                }
            }

            if (!reason.isEmpty()) {
                seen.insert(pairId);
                DuplicateAuthorPair p;
                p.keyA = a.ak;
                p.nameA = a.disp;
                p.countA = a.count;
                p.keyB = b.ak;
                p.nameB = b.disp;
                p.countB = b.count;
                p.suggestedName = pickPairWinner(a.disp, a.count, b.disp, b.count);
                p.reason = std::move(reason);
                p.confidence = std::move(confidence);
                pairs.push_back(std::move(p));
            }
        }
    }

    std::sort(pairs.begin(), pairs.end(), [](const DuplicateAuthorPair& a, const DuplicateAuthorPair& b) {
        const int ca = (a.confidence == QLatin1String("high")) ? 0 : 1;
        const int cb = (b.confidence == QLatin1String("high")) ? 0 : 1;
        if (ca != cb) return ca < cb;
        const int sa = -(a.countA + a.countB);
        const int sb = -(b.countA + b.countB);
        if (sa != sb) return sa < sb;
        return natural(a.nameA) < natural(b.nameA);
    });
    return pairs;
}

QString baseSeriesTitle(const QString& title) {
    QString s = norm(title);
    if (s.isEmpty()) {
        return {};
    }
    static const QRegularExpression reBrackets(QStringLiteral(R"(\[[^\]]*\])"));
    static const QRegularExpression reNoise(
        QStringLiteral(
            R"(\s*(?:\([^()]*\)|~[^~]*~|～[^～]*～|\b(?:side\s+story|extra|omake|bangaihen|soushuu(?:hen)?|)"
            R"(kanketsuhen|compilation|vol(?:ume)?\.?\s*\d+|ch(?:ap(?:ter)?)?\.?\s*\d+(?:\s*[-–—]\s*\d+)?|)"
            R"(part\.?\s*\d+)\b)\s*)"),
        kRxUnicodeCI);
    static const QRegularExpression reUnderscore(QStringLiteral(R"((?:^|\s)_+|_+(?:\s|$))"));
    static const QRegularExpression reTrailingNum(QStringLiteral(R"([\s_-]+\d{1,3}\s*\z)"));
    static const QRegularExpression reMultiSpace(QStringLiteral(R"(\s+)"));

    s.replace(reBrackets, QStringLiteral(" "));
    s.replace(reNoise, QStringLiteral(" "));
    s.replace(reUnderscore, QStringLiteral(" "));
    s.remove(reTrailingNum);
    s.replace(reMultiSpace, QStringLiteral(" "));
    return stripChars(s.trimmed(), QStringView(u" ._-~|"));
}

std::vector<TitleAuthorSuggestion> suggestAuthorsFromLibrary(
    const std::vector<Item>& items,
    const QMap<QString, QString>* displayMap) {
    QMap<QString, QString> ownedMap;
    if (displayMap == nullptr) {
        ownedMap = buildAuthorDisplayMap(items);
        displayMap = &ownedMap;
    }

    std::vector<const Item*> assigned;
    std::vector<const Item*> unassigned;
    for (const Item& it : items) {
        if (!it.author.isEmpty()) {
            assigned.push_back(&it);
        } else if (!it.offline) {
            unassigned.push_back(&it);
        }
    }
    if (assigned.empty() || unassigned.empty()) {
        return {};
    }

    struct WorkEntry {
        const Item* item = nullptr;
        QString base;
        QString cBase;
        QSet<QString> toks;
    };

    QMap<QString, std::vector<WorkEntry>> authorWorks;
    QMap<QString, QMap<QString, QStringList>> exactIndex;  // canonicalTitle -> (ak -> titles)
    QMap<QString, QMap<QString, QStringList>> authorTokenWorks;  // ak -> (tok -> titles)
    QHash<QString, int> tokenAuthorDf;

    for (const Item* it : assigned) {
        const QString ak = canonicalAuthorKey(it->author);
        if (ak.isEmpty()) {
            continue;
        }
        const QString baseTmp = baseSeriesTitle(it->title);
        const QString base = baseTmp.isEmpty() ? it->title : baseTmp;
        const QString cBase = canonicalTitle(base);
        const QString cFull = canonicalTitle(it->title);
        QSet<QString> toks = titleTokens(base);
        toks.unite(titleTokens(it->title));

        authorWorks[ak].push_back({it, base, cBase, toks});
        if (cBase.size() >= 4) {
            exactIndex[cBase][ak].append(base);
        }
        if (cFull.size() >= 4 && cFull != cBase) {
            exactIndex[cFull][ak].append(it->title);
        }
        for (const QString& tok : toks) {
            authorTokenWorks[ak][tok].append(it->title);
        }
    }

    for (auto it = authorTokenWorks.constBegin(); it != authorTokenWorks.constEnd(); ++it) {
        for (auto tokIt = it.value().constBegin(); tokIt != it.value().constEnd(); ++tokIt) {
            tokenAuthorDf[tokIt.key()] += 1;
        }
    }

    std::vector<TitleAuthorSuggestion> suggestions;
    for (const Item* u : unassigned) {
        const QString uBaseTmp = baseSeriesTitle(u->title);
        const QString uBase = uBaseTmp.isEmpty() ? u->title : uBaseTmp;
        const QString cUBase = canonicalTitle(uBase);
        const QString cUFull = canonicalTitle(u->title);
        if (cUBase.size() < 4 || genericUnassignedTitles().contains(key(uBase))) {
            continue;
        }

        // --- Tier 1: Exact or similar title match in existing library ---
        QMap<QString, QStringList> exactByAuthor;
        QSet<QString> seenCk;
        for (const QString& ck : {cUBase, cUFull}) {
            if (!ck.isEmpty() && !seenCk.contains(ck) && exactIndex.contains(ck)) {
                seenCk.insert(ck);
                const auto& byAk = exactIndex[ck];
                for (auto akIt = byAk.constBegin(); akIt != byAk.constEnd(); ++akIt) {
                    exactByAuthor[akIt.key()].append(akIt.value());
                }
            }
        }

        if (exactByAuthor.isEmpty()) {
            for (auto akIt = authorWorks.constBegin(); akIt != authorWorks.constEnd(); ++akIt) {
                for (const WorkEntry& we : akIt.value()) {
                    if (similarTitles(uBase, we.base) || similarTitles(u->title, we.item->title)) {
                        exactByAuthor[akIt.key()].append(!we.base.isEmpty() ? we.base : we.item->title);
                    }
                }
            }
        }

        if (!exactByAuthor.isEmpty()) {
            std::vector<QPair<QString, QStringList>> ranked;
            ranked.reserve(static_cast<std::size_t>(exactByAuthor.size()));
            for (auto it = exactByAuthor.constBegin(); it != exactByAuthor.constEnd(); ++it) {
                ranked.emplace_back(it.key(), it.value());
            }
            std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
                return a.second.size() > b.second.size();
            });
            const QString& bestAk = ranked[0].first;
            const QStringList& bestTitles = ranked[0].second;
            if (ranked.size() == 1 || bestTitles.size() >= 3 * ranked[1].second.size()) {
                const QString sample = bestTitles.first();
                const QString disp = displayMap->value(bestAk, bestAk);
                const int cnt = static_cast<int>(bestTitles.size());
                TitleAuthorSuggestion s;
                s.item = *u;
                s.authorKey = bestAk;
                s.authorName = disp;
                s.confidence = QStringLiteral("exact");
                s.matchedTitle = sample;
                s.matchedCount = cnt;
                s.reason = QStringLiteral("Точное совпадение названия в библиотеке: «%1» (%2 раб.)")
                               .arg(sample)
                               .arg(cnt);
                suggestions.push_back(std::move(s));
                continue;
            }
        }

        // --- Tier 2: Distinctive series keyword / prefix match ---
        QSet<QString> uToks = titleTokens(uBase);
        uToks.unite(titleTokens(u->title));
        if (uToks.isEmpty()) {
            continue;
        }

        struct ScoredCand {
            double score = 0.0;
            QString ak;
            QStringList matchedTitles;
        };
        std::vector<ScoredCand> scored;

        for (auto akIt = authorTokenWorks.constBegin(); akIt != authorTokenWorks.constEnd(); ++akIt) {
            const QString& ak = akIt.key();
            const auto& tokMap = akIt.value();
            QStringList rare;
            for (const QString& t : uToks) {
                if (tokMap.contains(t) && tokenAuthorDf.value(t) <= 4) {
                    rare.append(t);
                }
            }
            if (rare.isEmpty()) {
                continue;
            }

            double score = 0.0;
            bool hasUniqueLong = false;
            QStringList matchedTitlesSet;
            for (const QString& t : rare) {
                const int df = tokenAuthorDf.value(t);
                double weight = 1.0 / static_cast<double>(df);
                if (t.contains(QLatin1Char('-')) && t.size() >= 6) {
                    weight += 1.8;
                    if (df == 1) hasUniqueLong = true;
                } else if (t.size() >= 7) {
                    weight += 1.0;
                    if (df == 1) hasUniqueLong = true;
                }
                score += weight;
                for (const QString& mt : tokMap.value(t)) {
                    if (!matchedTitlesSet.contains(mt)) {
                        matchedTitlesSet.append(mt);
                    }
                }
            }

            bool subHit = false;
            if (cUBase.size() >= 6) {
                for (const WorkEntry& we : authorWorks.value(ak)) {
                    if (!we.cBase.isEmpty() &&
                        (we.cBase.contains(cUBase) || (we.cBase.size() >= 6 && cUBase.contains(we.cBase)))) {
                        score += 1.5;
                        subHit = true;
                        if (!matchedTitlesSet.contains(we.base)) {
                            matchedTitlesSet.prepend(we.base);
                        }
                        break;
                    }
                }
            }

            bool hasLen5Rare = false;
            for (const QString& t : rare) {
                if (t.size() >= 5) {
                    hasLen5Rare = true;
                    break;
                }
            }
            if (hasUniqueLong || subHit || (rare.size() >= 2 && hasLen5Rare)) {
                scored.push_back({score, ak, std::move(matchedTitlesSet)});
            }
        }

        if (!scored.empty()) {
            std::sort(scored.begin(), scored.end(), [](const ScoredCand& a, const ScoredCand& b) {
                if (a.score != b.score) return a.score > b.score;
                return a.matchedTitles.size() > b.matchedTitles.size();
            });
            const double bestScore = scored[0].score;
            const double secondScore = (scored.size() > 1) ? scored[1].score : 0.0;
            if (bestScore >= 1.5 && (secondScore == 0.0 || bestScore >= 1.45 * secondScore)) {
                const QString& bestAk = scored[0].ak;
                const QString disp = displayMap->value(bestAk, bestAk);
                const QString sample = scored[0].matchedTitles.isEmpty() ? uBase : scored[0].matchedTitles.first();
                const int cnt = static_cast<int>(scored[0].matchedTitles.size());
                TitleAuthorSuggestion s;
                s.item = *u;
                s.authorKey = bestAk;
                s.authorName = disp;
                s.confidence = QStringLiteral("probable");
                s.matchedTitle = sample;
                s.matchedCount = cnt;
                s.reason = QStringLiteral("Похожее название уже есть у автора: «%1» (%2 раб.)")
                               .arg(sample.left(48))
                               .arg(cnt);
                suggestions.push_back(std::move(s));
            }
        }
    }

    std::sort(suggestions.begin(), suggestions.end(),
              [](const TitleAuthorSuggestion& a, const TitleAuthorSuggestion& b) {
                  const int ca = (a.confidence == QLatin1String("exact")) ? 0 : 1;
                  const int cb = (b.confidence == QLatin1String("exact")) ? 0 : 1;
                  if (ca != cb) return ca < cb;
                  if (a.matchedCount != b.matchedCount) return a.matchedCount > b.matchedCount;
                  return natural(a.item.title) < natural(b.item.title);
              });
    return suggestions;
}

}  // namespace mma::core
