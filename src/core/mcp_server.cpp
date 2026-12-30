#include "core/mcp_server.hpp"

#include "core/authors.hpp"
#include "core/diagnostics.hpp"
#include "core/parser.hpp"
#include "core/relations.hpp"
#include "core/search.hpp"
#include "core/storage.hpp"
#include "core/version.hpp"
#include "core/win_paths.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QHash>
#include <QJsonDocument>
#include <QMap>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>
#include <cstdio>
#include <iostream>
#include <set>
#include <string>
#include <tuple>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mma::core {
namespace {

void mcpQuietQtMessageHandler(QtMsgType /*type*/,
                              const QMessageLogContext& /*ctx*/,
                              const QString& /*msg*/) {
    // Strictly keep stdout clean for JSON-RPC 2.0 protocol lines.
}

JsonObject makeProp(const QString& type, const QString& desc = {}) {
    JsonObject obj;
    obj.insert(QStringLiteral("type"), type);
    if (!desc.isEmpty()) {
        obj.insert(QStringLiteral("description"), desc);
    }
    return obj;
}

JsonObject makeEmptySchema() {
    JsonObject s;
    s.insert(QStringLiteral("type"), QStringLiteral("object"));
    s.insert(QStringLiteral("properties"), JsonObject{});
    s.insert(QStringLiteral("additionalProperties"), false);
    return s;
}

JsonObject makeToolDef(const QString& name, const QString& description, JsonObject inputSchema) {
    JsonObject t;
    t.insert(QStringLiteral("name"), name);
    t.insert(QStringLiteral("description"), description);
    t.insert(QStringLiteral("inputSchema"), std::move(inputSchema));
    return t;
}

QString prettyJsonText(const JsonObject& obj) {
    const QByteArray compact = dumpJsonUtf8(JsonValue(obj));
    const QJsonDocument doc = QJsonDocument::fromJson(compact);
    if (!doc.isNull()) {
        return QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
    }
    return QString::fromUtf8(compact);
}

bool writeAllStdout(const QByteArray& bytes) {
#ifdef Q_OS_WIN
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut != nullptr && hOut != INVALID_HANDLE_VALUE) {
        qsizetype offset = 0;
        while (offset < bytes.size()) {
            DWORD written = 0;
            const DWORD chunk = static_cast<DWORD>(bytes.size() - offset);
            if (!WriteFile(hOut, bytes.constData() + offset, chunk, &written, nullptr)) {
                return false;
            }
            if (written == 0) {
                return false;
            }
            offset += static_cast<qsizetype>(written);
        }
        return true;
    }
#endif
    std::cout.write(bytes.constData(), static_cast<std::streamsize>(bytes.size()));
    std::cout.flush();
    return std::cout.good();
}

}  // namespace

QString defaultMcpDbPath() {
    QString base = qEnvironmentVariable("LOCALAPPDATA").trimmed();
    if (base.isEmpty()) {
        base = QDir::homePath();
    }
    return normalizeWinPath(
        winJoinPath(winJoinPath(base, QString::fromUtf8(kAppName)), QStringLiteral("manga_manager_ai.db")));
}

JsonArray mcpToolsSchema() {
    JsonArray tools;

    // 1. list_authors
    tools.push_back(JsonValue(makeToolDef(
        QStringLiteral("list_authors"),
        QStringLiteral("List all authors/circles in the user's scanned Manga Manager AI library "
                       "with folder counts (includes '__none__' for manga folders without an author)."),
        makeEmptySchema())));

    // 2. list_works
    {
        JsonObject props;
        props.insert(QStringLiteral("author"),
                     makeProp(QStringLiteral("string"), QStringLiteral("Optional author name or '__none__'")));
        props.insert(QStringLiteral("query"),
                     makeProp(QStringLiteral("string"),
                              QStringLiteral("Optional smart search query (title, author, #tag, pages, etc.)")));
        props.insert(QStringLiteral("tag"),
                     makeProp(QStringLiteral("string"), QStringLiteral("Optional tag filter substring")));
        props.insert(QStringLiteral("min_pages"),
                     makeProp(QStringLiteral("integer"), QStringLiteral("Optional minimum page count")));
        props.insert(QStringLiteral("max_pages"),
                     makeProp(QStringLiteral("integer"), QStringLiteral("Optional maximum page count")));
        props.insert(QStringLiteral("only_unassigned"),
                     makeProp(QStringLiteral("boolean"), QStringLiteral("Return only works with no author")));
        props.insert(QStringLiteral("limit"),
                     makeProp(QStringLiteral("integer"),
                              QStringLiteral("Maximum items to return (default 80, max 200)")));

        JsonObject schema;
        schema.insert(QStringLiteral("type"), QStringLiteral("object"));
        schema.insert(QStringLiteral("properties"), std::move(props));
        schema.insert(QStringLiteral("additionalProperties"), false);

        tools.push_back(JsonValue(makeToolDef(
            QStringLiteral("list_works"),
            QStringLiteral("List scanned manga folders and archives in the library. "
                           "Filter by author name, search query, or only_unassigned=true for folders missing an author."),
            std::move(schema))));
    }

    // 3. get_relations
    {
        JsonObject props;
        props.insert(QStringLiteral("author"),
                     makeProp(QStringLiteral("string"), QStringLiteral("Optional author filter")));
        JsonObject schema;
        schema.insert(QStringLiteral("type"), QStringLiteral("object"));
        schema.insert(QStringLiteral("properties"), std::move(props));
        schema.insert(QStringLiteral("additionalProperties"), false);

        tools.push_back(JsonValue(makeToolDef(
            QStringLiteral("get_relations"),
            QStringLiteral("Return currently saved chapter relation edges and missing-chapter placeholders."),
            std::move(schema))));
    }

    // 4. propose_relations
    {
        JsonObject props;
        props.insert(QStringLiteral("source"),
                     makeProp(QStringLiteral("string"),
                              QStringLiteral("Name of the AI assistant (e.g. 'Antigravity', 'Codex')")));
        props.insert(QStringLiteral("series_title"),
                     makeProp(QStringLiteral("string"), QStringLiteral("Clean unified series name")));
        props.insert(QStringLiteral("summary"),
                     makeProp(QStringLiteral("string"),
                              QStringLiteral("Short Russian explanation of where the reading order came from")));

        auto makeStringMap = [](const QString& desc) {
            JsonObject o = makeProp(QStringLiteral("object"), desc);
            o.insert(QStringLiteral("additionalProperties"), makeProp(QStringLiteral("string")));
            return o;
        };
        props.insert(QStringLiteral("author_updates"),
                     makeStringMap(QStringLiteral("Map of work uid -> discovered author/circle name")));
        props.insert(QStringLiteral("title_updates"),
                     makeStringMap(QStringLiteral("Map of work uid -> cleaned title")));

        JsonObject metaUpdates = makeProp(
            QStringLiteral("object"),
            QStringLiteral("Map of work uid -> {title_jp, series, release_date, rj_code, source_url, note, tags}"));
        metaUpdates.insert(QStringLiteral("additionalProperties"), makeProp(QStringLiteral("object")));
        props.insert(QStringLiteral("meta_updates"), std::move(metaUpdates));

        JsonObject missingItemProps;
        missingItemProps.insert(QStringLiteral("id"), makeProp(QStringLiteral("string")));
        missingItemProps.insert(QStringLiteral("title"), makeProp(QStringLiteral("string")));
        missingItemProps.insert(QStringLiteral("author"), makeProp(QStringLiteral("string")));
        missingItemProps.insert(QStringLiteral("date"), makeProp(QStringLiteral("string")));
        missingItemProps.insert(QStringLiteral("note"), makeProp(QStringLiteral("string")));
        JsonObject missingItem;
        missingItem.insert(QStringLiteral("type"), QStringLiteral("object"));
        missingItem.insert(QStringLiteral("properties"), std::move(missingItemProps));
        missingItem.insert(QStringLiteral("required"),
                           toJsonArray({QStringLiteral("id"), QStringLiteral("title")}));
        JsonObject missingArr = makeProp(QStringLiteral("array"),
                                         QStringLiteral("Missing chapters not found on disk"));
        missingArr.insert(QStringLiteral("items"), std::move(missingItem));
        props.insert(QStringLiteral("missing"), std::move(missingArr));

        JsonObject kindProp = makeProp(QStringLiteral("string"));
        kindProp.insert(QStringLiteral("enum"),
                        toJsonArray({QStringLiteral("sequel"), QStringLiteral("extra"),
                                     QStringLiteral("alt"), QStringLiteral("related")}));
        JsonObject edgeItemProps;
        edgeItemProps.insert(QStringLiteral("from"),
                             makeProp(QStringLiteral("string"), QStringLiteral("Source work uid or missing id")));
        edgeItemProps.insert(QStringLiteral("to"),
                             makeProp(QStringLiteral("string"), QStringLiteral("Target work uid or missing id")));
        edgeItemProps.insert(QStringLiteral("kind"), std::move(kindProp));
        edgeItemProps.insert(QStringLiteral("note"), makeProp(QStringLiteral("string")));
        JsonObject edgeItem;
        edgeItem.insert(QStringLiteral("type"), QStringLiteral("object"));
        edgeItem.insert(QStringLiteral("properties"), std::move(edgeItemProps));
        edgeItem.insert(QStringLiteral("required"),
                        toJsonArray({QStringLiteral("from"), QStringLiteral("to"), QStringLiteral("kind")}));
        JsonObject edgesArr = makeProp(QStringLiteral("array"),
                                       QStringLiteral("Directed links between works (or missing ids)"));
        edgesArr.insert(QStringLiteral("items"), std::move(edgeItem));
        props.insert(QStringLiteral("edges"), std::move(edgesArr));

        JsonObject schema;
        schema.insert(QStringLiteral("type"), QStringLiteral("object"));
        schema.insert(QStringLiteral("properties"), std::move(props));
        schema.insert(QStringLiteral("required"), toJsonArray({QStringLiteral("edges")}));
        schema.insert(QStringLiteral("additionalProperties"), false);

        tools.push_back(JsonValue(makeToolDef(
            QStringLiteral("propose_relations"),
            QStringLiteral("Save a proposed AniDB-style relation graph (sequels, extras, alt versions, missing chapters, "
                           "and missing author/title fixes) into Manga Manager AI for visual user review. "
                           "When verifying chronological order, prioritize Japanese retail stores selling the manga "
                           "(DLsite, BookWalker JP, Rakuten Kobo JP, FANZA/DoujinLabo, Melonbooks — their release dates and series order). "
                           "Does not touch any files on disk until the user clicks Apply in the app."),
            std::move(schema))));
    }

    // 5. get_builder_queue
    tools.push_back(JsonValue(makeToolDef(
        QStringLiteral("get_builder_queue"),
        QStringLiteral("Return the chapters currently queued in the user's 'Сборка' (Collection Builder) tab "
                       "along with any automatic multi-site order findings and detected cross-site conflicts."),
        makeEmptySchema())));

    // 6. propose_builder_order
    {
        JsonObject props;
        props.insert(QStringLiteral("source"),
                     makeProp(QStringLiteral("string"),
                              QStringLiteral("Name of the AI assistant (e.g. 'Antigravity', 'Codex')")));
        props.insert(QStringLiteral("summary"),
                     makeProp(QStringLiteral("string"),
                              QStringLiteral("Short Russian summary explaining the verified reading order")));
        JsonObject warnArr = makeProp(
            QStringLiteral("array"),
            QStringLiteral("Plain-Russian warnings about site discrepancies, compilations, or mixed series"));
        warnArr.insert(QStringLiteral("items"), makeProp(QStringLiteral("string")));
        props.insert(QStringLiteral("warnings"), std::move(warnArr));

        JsonObject uidsArr = makeProp(QStringLiteral("array"));
        uidsArr.insert(QStringLiteral("items"), makeProp(QStringLiteral("string")));
        JsonObject grpProps;
        grpProps.insert(QStringLiteral("title"), makeProp(QStringLiteral("string")));
        grpProps.insert(QStringLiteral("author"), makeProp(QStringLiteral("string")));
        grpProps.insert(QStringLiteral("uids"), std::move(uidsArr));
        grpProps.insert(QStringLiteral("note"), makeProp(QStringLiteral("string")));
        JsonObject grpItem;
        grpItem.insert(QStringLiteral("type"), QStringLiteral("object"));
        grpItem.insert(QStringLiteral("properties"), std::move(grpProps));
        grpItem.insert(QStringLiteral("required"),
                       toJsonArray({QStringLiteral("title"), QStringLiteral("uids")}));
        JsonObject groupsArr = makeProp(
            QStringLiteral("array"),
            QStringLiteral("Ordered series groups (1 group for a single series, or multiple if queue had distinct stories)"));
        groupsArr.insert(QStringLiteral("items"), std::move(grpItem));
        props.insert(QStringLiteral("groups"), std::move(groupsArr));

        JsonObject schema;
        schema.insert(QStringLiteral("type"), QStringLiteral("object"));
        schema.insert(QStringLiteral("properties"), std::move(props));
        schema.insert(QStringLiteral("required"), toJsonArray({QStringLiteral("groups")}));
        schema.insert(QStringLiteral("additionalProperties"), false);

        tools.push_back(JsonValue(makeToolDef(
            QStringLiteral("propose_builder_order"),
            QStringLiteral("Submit a verified chronological reading order (single series or separated groups if mixed stories were queued) "
                           "directly into the user's 'Сборка' tab with conflict explanations and warnings. "
                           "Prioritize Japanese retail stores selling the manga (DLsite, BookWalker JP, Rakuten Kobo JP, FANZA/DoujinLabo, "
                           "Melonbooks — appearance/release date on the store and series listing order) over scanlation upload sites."),
            std::move(schema))));
    }

    return tools;
}

namespace {

std::optional<int> parseOptionalIntArg(const JsonObject& args, const QString& keyName) {
    const JsonValue* v = args.find(keyName);
    if (v == nullptr || v->isNull()) {
        return std::nullopt;
    }
    if (v->isInteger()) {
        return static_cast<int>(v->toInt64());
    }
    if (v->isDouble()) {
        return static_cast<int>(v->toDouble());
    }
    if (v->isString()) {
        bool ok = false;
        const int parsed = v->toString().trimmed().toInt(&ok);
        if (ok) {
            return parsed;
        }
    }
    throw mma::diag::AppError(
        QStringLiteral("Invalid integer argument '%1'").arg(keyName).toStdString(),
        "ValueError");
}

QString newShortHexId(qsizetype len) {
    return QUuid::createUuid().toString(QUuid::Id128).left(len);
}

}  // namespace

JsonObject handleMcpToolCall(const QString& dbPath,
                             const QString& toolName,
                             const JsonObject& arguments) {
    Store store(dbPath);
    const std::vector<Item> items = applyEffectiveItems(store.items(), store.decisions());

    if (toolName == QLatin1String("list_authors")) {
        QMap<QString, int> counts;
        int noAuthor = 0;
        for (const Item& it : items) {
            if (!it.author.isEmpty()) {
                counts[canonicalAuthorKey(it.author)] += 1;
            } else {
                ++noAuthor;
            }
        }
        const QMap<QString, QString> displayMap = buildAuthorDisplayMap(items);
        JsonArray authors;
        if (noAuthor > 0) {
            JsonObject noneObj;
            noneObj.insert(QStringLiteral("author"), QStringLiteral("__none__"));
            noneObj.insert(QStringLiteral("label"), QStringLiteral("Без автора"));
            noneObj.insert(QStringLiteral("count"), noAuthor);
            authors.push_back(JsonValue(std::move(noneObj)));
        }
        for (auto it = counts.constBegin(); it != counts.constEnd(); ++it) {
            JsonObject aObj;
            aObj.insert(QStringLiteral("author"), displayMap.value(it.key()));
            aObj.insert(QStringLiteral("count"), it.value());
            authors.push_back(JsonValue(std::move(aObj)));
        }

        JsonObject res;
        res.insert(QStringLiteral("total_works"), static_cast<qint64>(items.size()));
        res.insert(QStringLiteral("authors"), std::move(authors));
        return res;
    }

    if (toolName == QLatin1String("list_works")) {
        const QString authorFilter = arguments.value(QStringLiteral("author")).toString().trimmed();
        const QString queryRaw = arguments.value(QStringLiteral("query")).toString().trimmed();
        const QString tagFilter = arguments.value(QStringLiteral("tag")).toString().trimmed();
        const bool onlyUnassigned = arguments.value(QStringLiteral("only_unassigned")).toBool(false);
        const std::optional<int> minPages = parseOptionalIntArg(arguments, QStringLiteral("min_pages"));
        const std::optional<int> maxPages = parseOptionalIntArg(arguments, QStringLiteral("max_pages"));
        const std::optional<int> rawLimit = parseOptionalIntArg(arguments, QStringLiteral("limit"));
        const int limit = std::clamp(rawLimit.value_or(80), 1, 200);

        QString akFilter = QStringLiteral("__all__");
        if (onlyUnassigned || authorFilter == QLatin1String("__none__")) {
            akFilter = QStringLiteral("__none__");
        } else if (!authorFilter.isEmpty()) {
            akFilter = canonicalAuthorKey(authorFilter);
        }

        const QMap<QString, WorkMeta> metaMap = store.allWorkMeta();
        SearchFilter flt;
        flt.query = queryRaw;
        flt.authorKey = akFilter;
        flt.minPages = minPages;
        flt.maxPages = maxPages;
        if (!tagFilter.isEmpty()) {
            flt.includeTags.push_back(tagFilter);
        }

        const std::vector<Item> matched = filterAndSort(items, flt, &metaMap);
        JsonArray out;
        const std::size_t takeCount = std::min<std::size_t>(matched.size(), static_cast<std::size_t>(limit));
        out.reserve(takeCount);
        for (std::size_t i = 0; i < takeCount; ++i) {
            const Item& it = matched[i];
            const auto metaIt = metaMap.constFind(it.uid);
            const WorkMeta* metaPtr = (metaIt != metaMap.constEnd()) ? &metaIt.value() : nullptr;

            JsonObject entry;
            entry.insert(QStringLiteral("uid"), it.uid);
            entry.insert(QStringLiteral("folder"), winFileName(it.path));
            entry.insert(QStringLiteral("title"), it.title);
            entry.insert(QStringLiteral("author"), it.author);
            entry.insert(QStringLiteral("number"), it.number);
            entry.insert(QStringLiteral("pages"), static_cast<qint64>(it.pages.size()));
            entry.insert(QStringLiteral("lang"), it.lang);
            entry.insert(QStringLiteral("is_archive"), it.isArchive);
            entry.insert(QStringLiteral("codes"), toJsonArray(it.parsed.codes));

            const QStringList tags = itemTags(it, metaPtr);
            if (!tags.isEmpty()) {
                entry.insert(QStringLiteral("tags"), toJsonArray(tags));
            }
            if (metaPtr != nullptr) {
                if (!metaPtr->titleJp.isEmpty()) entry.insert(QStringLiteral("title_jp"), metaPtr->titleJp);
                if (!metaPtr->series.isEmpty()) entry.insert(QStringLiteral("series"), metaPtr->series);
                if (!metaPtr->releaseDate.isEmpty()) entry.insert(QStringLiteral("release_date"), metaPtr->releaseDate);
                if (!metaPtr->rjCode.isEmpty()) entry.insert(QStringLiteral("rj_code"), metaPtr->rjCode);
                if (!metaPtr->sourceUrl.isEmpty()) entry.insert(QStringLiteral("source_url"), metaPtr->sourceUrl);
                if (!metaPtr->note.isEmpty()) entry.insert(QStringLiteral("note"), metaPtr->note);
            }
            out.push_back(JsonValue(std::move(entry)));
        }

        JsonObject res;
        res.insert(QStringLiteral("count"), static_cast<qint64>(out.size()));
        res.insert(QStringLiteral("works"), std::move(out));
        return res;
    }

    if (toolName == QLatin1String("get_relations")) {
        const QString authorFilter = arguments.value(QStringLiteral("author")).toString().trimmed();
        const QString akFilter = authorFilter.isEmpty() ? QString() : canonicalAuthorKey(authorFilter);
        QSet<QString> validUids;
        for (const Item& it : items) {
            if (akFilter.isEmpty() || (!it.author.isEmpty() && canonicalAuthorKey(it.author) == akFilter)) {
                validUids.insert(it.uid);
            }
        }

        JsonArray edgesArr;
        for (const RelationEdge& e : store.listEdges()) {
            if (!akFilter.isEmpty() && !validUids.contains(e.src) && !validUids.contains(e.dst)) {
                continue;
            }
            JsonObject eo;
            eo.insert(QStringLiteral("src"), e.src);
            eo.insert(QStringLiteral("dst"), e.dst);
            eo.insert(QStringLiteral("kind"), e.kind);
            eo.insert(QStringLiteral("note"), e.note);
            eo.insert(QStringLiteral("origin"), e.origin);
            eo.insert(QStringLiteral("updated"), e.updated);
            edgesArr.push_back(JsonValue(std::move(eo)));
        }

        JsonArray missingArr;
        for (const MissingNode& m : store.listMissingNodes()) {
            JsonObject mo;
            mo.insert(QStringLiteral("id"), m.id);
            mo.insert(QStringLiteral("title"), m.title);
            mo.insert(QStringLiteral("author"), m.author);
            mo.insert(QStringLiteral("release_date"), m.releaseDate);
            mo.insert(QStringLiteral("note"), m.note);
            missingArr.push_back(JsonValue(std::move(mo)));
        }

        JsonObject res;
        res.insert(QStringLiteral("edges"), std::move(edgesArr));
        res.insert(QStringLiteral("missing"), std::move(missingArr));
        return res;
    }

    if (toolName == QLatin1String("propose_relations")) {
        QHash<QString, Item> byUid;
        for (const Item& it : items) {
            byUid.insert(it.uid, it);
        }

        QString source = arguments.value(QStringLiteral("source")).toString().trimmed();
        if (source.isEmpty()) {
            source = QStringLiteral("MCP ИИ");
        }
        source = source.left(80);

        QHash<QString, QString> missingMap;
        std::vector<GraphNode> missingNodes;
        if (const JsonValue* mv = arguments.find(QStringLiteral("missing")); mv != nullptr && mv->isArray()) {
            for (const JsonValue& rowVal : mv->asArray()) {
                if (!rowVal.isObject()) {
                    continue;
                }
                const JsonObject& mo = rowVal.asObject();
                const QString title = mo.value(QStringLiteral("title")).toString().trimmed().left(180);
                if (title.isEmpty()) {
                    throw mma::diag::AppError("Missing required 'title' in missing node", "ValueError");
                }
                QString rawId = mo.value(QStringLiteral("id")).toString().trimmed();
                if (rawId.isEmpty()) {
                    rawId = QStringLiteral("M%1").arg(missingNodes.size() + 1);
                }
                const QString nid = rawId.startsWith(QLatin1String("missing:"))
                                        ? rawId
                                        : QStringLiteral("missing:%1").arg(newShortHexId(8));
                missingMap.insert(rawId, nid);

                GraphNode gn;
                gn.id = nid;
                gn.title = title;
                gn.author = mo.value(QStringLiteral("author")).toString().trimmed().left(120);
                gn.date = mo.value(QStringLiteral("date")).toString().trimmed().left(32);
                gn.missing = true;
                gn.note = mo.value(QStringLiteral("note")).toString().trimmed().left(240);
                missingNodes.push_back(std::move(gn));
            }
        }

        auto resolveNode = [&](const QString& tok) -> QString {
            const QString t = tok.trimmed();
            if (byUid.contains(t)) {
                return t;
            }
            return missingMap.value(t);
        };

        std::vector<GraphEdge> edges;
        std::set<std::tuple<QString, QString, QString>> seen;
        if (const JsonValue* ev = arguments.find(QStringLiteral("edges")); ev != nullptr && ev->isArray()) {
            for (const JsonValue& rowVal : ev->asArray()) {
                if (!rowVal.isObject()) {
                    continue;
                }
                const JsonObject& eo = rowVal.asObject();
                const QString src = resolveNode(eo.value(QStringLiteral("from")).toString());
                const QString dst = resolveNode(eo.value(QStringLiteral("to")).toString());
                QString kind = eo.value(QStringLiteral("kind")).toString().trimmed().toLower();
                if (kind.isEmpty()) {
                    kind = QStringLiteral("sequel");
                }
                if (!isValidEdgeKind(kind)) {
                    kind = QStringLiteral("related");
                }
                if (src.isEmpty() || dst.isEmpty() || src == dst) {
                    continue;
                }
                if (kind == QLatin1String("sequel") && hasSequelCycle(edges, src, dst)) {
                    continue;
                }
                const auto triple = std::make_tuple(src, dst, kind);
                if (seen.insert(triple).second) {
                    edges.push_back(GraphEdge{
                        src,
                        dst,
                        kind,
                        eo.value(QStringLiteral("note")).toString().trimmed().left(180),
                        QStringLiteral("proposal"),
                    });
                }
            }
        }

        QMap<QString, QString> authorUpdates;
        if (const JsonValue* av = arguments.find(QStringLiteral("author_updates"));
            av != nullptr && av->isObject()) {
            for (const auto& [uid, val] : av->asObject().entries()) {
                const QString cleaned = val.toString().trimmed().left(160);
                if (byUid.contains(uid) && !cleaned.isEmpty()) {
                    authorUpdates.insert(uid, cleaned);
                }
            }
        }

        QMap<QString, QString> titleUpdates;
        if (const JsonValue* tv = arguments.find(QStringLiteral("title_updates"));
            tv != nullptr && tv->isObject()) {
            for (const auto& [uid, val] : tv->asObject().entries()) {
                const QString cleaned = val.toString().trimmed().left(200);
                if (byUid.contains(uid) && !cleaned.isEmpty()) {
                    titleUpdates.insert(uid, cleaned);
                }
            }
        }

        QMap<QString, JsonObject> metaUpdates;
        if (const JsonValue* mtv = arguments.find(QStringLiteral("meta_updates"));
            mtv != nullptr && mtv->isObject()) {
            for (const auto& [uid, val] : mtv->asObject().entries()) {
                if (byUid.contains(uid) && val.isObject()) {
                    metaUpdates.insert(uid, val.asObject());
                }
            }
        }

        ExternalProposal proposal;
        proposal.source = source;
        proposal.seriesTitle = arguments.value(QStringLiteral("series_title")).toString().trimmed().left(180);
        proposal.summary = arguments.value(QStringLiteral("summary")).toString().trimmed().left(500);
        proposal.edges = std::move(edges);
        proposal.missing = std::move(missingNodes);
        proposal.authorUpdates = std::move(authorUpdates);
        proposal.titleUpdates = std::move(titleUpdates);
        proposal.metaUpdates = std::move(metaUpdates);

        const QString pid = newShortHexId(12);
        const QString summaryText = !proposal.summary.isEmpty() ? proposal.summary : proposal.seriesTitle;
        store.saveProposal(pid, source, summaryText, JsonValue(proposal.toPayload()));

        JsonObject res;
        res.insert(QStringLiteral("saved"), true);
        res.insert(QStringLiteral("proposal_id"), pid);
        res.insert(QStringLiteral("edges_count"), static_cast<qint64>(proposal.edges.size()));
        res.insert(QStringLiteral("missing_count"), static_cast<qint64>(proposal.missing.size()));
        res.insert(QStringLiteral("author_updates_count"), static_cast<qint64>(proposal.authorUpdates.size()));
        res.insert(QStringLiteral("message"),
                   QStringLiteral("Предложение сохранено! Откройте вкладку «Связи» в Manga Manager AI, "
                                  "чтобы проверить и применить граф."));
        return res;
    }

    if (toolName == QLatin1String("get_builder_queue")) {
        const auto qVal = store.get(QStringLiteral("builder_queue"));
        const JsonObject qObj = (qVal.has_value() && qVal->isObject()) ? qVal->asObject() : JsonObject{};
        const QStringList queuedUids = toStringList(qObj.value(QStringLiteral("uids")));

        QHash<QString, Item> byUid;
        for (const Item& it : items) {
            byUid.insert(it.uid, it);
        }
        const QMap<QString, WorkMeta> metaMap = store.allWorkMeta();

        JsonArray chapters;
        int pos = 0;
        for (const QString& uid : queuedUids) {
            ++pos;
            const auto found = byUid.constFind(uid);
            if (found == byUid.constEnd()) {
                continue;
            }
            const Item& it = found.value();
            const WorkMeta meta = metaMap.value(uid);

            JsonObject ch;
            ch.insert(QStringLiteral("pos"), pos);
            ch.insert(QStringLiteral("uid"), it.uid);
            ch.insert(QStringLiteral("folder"), winFileName(it.path));
            ch.insert(QStringLiteral("title"), it.title);
            ch.insert(QStringLiteral("author"), it.author);
            ch.insert(QStringLiteral("pages"), static_cast<qint64>(it.pages.size()));
            ch.insert(QStringLiteral("lang"), it.lang);
            ch.insert(QStringLiteral("title_jp"), meta.titleJp);
            ch.insert(QStringLiteral("series"), meta.series);
            ch.insert(QStringLiteral("release_date"), meta.releaseDate);
            ch.insert(QStringLiteral("rj_code"), meta.rjCode);
            chapters.push_back(JsonValue(std::move(ch)));
        }

        const auto auditVal = store.get(QStringLiteral("builder_order_audit"));
        JsonObject res;
        res.insert(QStringLiteral("title"), qObj.value(QStringLiteral("title")).toString());
        res.insert(QStringLiteral("author"), qObj.value(QStringLiteral("author")).toString());
        res.insert(QStringLiteral("count"), static_cast<qint64>(chapters.size()));
        res.insert(QStringLiteral("chapters"), std::move(chapters));
        res.insert(QStringLiteral("latest_site_audit"),
                   (auditVal.has_value() && !auditVal->isNull()) ? *auditVal : JsonValue(nullptr));
        return res;
    }

    if (toolName == QLatin1String("propose_builder_order")) {
        QHash<QString, Item> byUid;
        for (const Item& it : items) {
            byUid.insert(it.uid, it);
        }

        QString source = arguments.value(QStringLiteral("source")).toString().trimmed();
        if (source.isEmpty()) {
            source = QStringLiteral("MCP ИИ");
        }
        source = source.left(80);

        const QString summary = arguments.value(QStringLiteral("summary")).toString().trimmed().left(600);
        JsonArray warningsArr;
        if (const JsonValue* wv = arguments.find(QStringLiteral("warnings")); wv != nullptr && wv->isArray()) {
            for (const JsonValue& itemVal : wv->asArray()) {
                const QString w = itemVal.toString().trimmed().left(400);
                if (!w.isEmpty()) {
                    warningsArr.push_back(JsonValue(w));
                    if (warningsArr.size() >= 12) {
                        break;
                    }
                }
            }
        }

        JsonArray groupsOut;
        qint64 chaptersCount = 0;
        if (const JsonValue* gv = arguments.find(QStringLiteral("groups")); gv != nullptr && gv->isArray()) {
            for (const JsonValue& grpVal : gv->asArray()) {
                if (!grpVal.isObject()) {
                    continue;
                }
                const JsonObject& grp = grpVal.asObject();
                QStringList uids;
                QSet<QString> seen;
                if (const JsonValue* uv = grp.find(QStringLiteral("uids")); uv != nullptr && uv->isArray()) {
                    for (const JsonValue& uVal : uv->asArray()) {
                        const QString uStr = uVal.toString().trimmed();
                        if (byUid.contains(uStr) && !seen.contains(uStr)) {
                            seen.insert(uStr);
                            uids.push_back(uStr);
                        }
                    }
                }
                if (!uids.isEmpty()) {
                    const Item& first = byUid.value(uids.front());
                    QString title = grp.value(QStringLiteral("title")).toString().trimmed();
                    if (title.isEmpty()) {
                        title = first.title;
                    }
                    QString author = grp.value(QStringLiteral("author")).toString().trimmed();
                    if (author.isEmpty()) {
                        author = first.author;
                    }

                    JsonObject gObj;
                    gObj.insert(QStringLiteral("title"), title.left(180));
                    gObj.insert(QStringLiteral("author"), author.left(160));
                    gObj.insert(QStringLiteral("uids"), toJsonArray(uids));
                    gObj.insert(QStringLiteral("note"),
                                grp.value(QStringLiteral("note")).toString().trimmed().left(300));
                    groupsOut.push_back(JsonValue(std::move(gObj)));
                    chaptersCount += uids.size();
                }
            }
        }

        if (groupsOut.empty()) {
            throw mma::diag::AppError(
                "Не найдено ни одного существующего uid из библиотеки в groups.",
                "ValueError");
        }

        const QString pid = newShortHexId(12);
        JsonArray existing;
        if (const auto prev = store.get(QStringLiteral("builder_proposals"));
            prev.has_value() && prev->isArray()) {
            existing = prev->asArray();
        }

        JsonObject proposalObj;
        proposalObj.insert(QStringLiteral("id"), pid);
        proposalObj.insert(QStringLiteral("source"), source);
        proposalObj.insert(QStringLiteral("summary"), summary);
        proposalObj.insert(QStringLiteral("warnings"), std::move(warningsArr));
        proposalObj.insert(QStringLiteral("groups"), std::move(groupsOut));
        const qint64 groupsCount = static_cast<qint64>(proposalObj.value(QStringLiteral("groups")).asArray().size());

        existing.insert(existing.begin(), JsonValue(std::move(proposalObj)));
        if (existing.size() > 10) {
            existing.resize(10);
        }
        store.set(QStringLiteral("builder_proposals"), JsonValue(std::move(existing)));

        JsonObject res;
        res.insert(QStringLiteral("saved"), true);
        res.insert(QStringLiteral("proposal_id"), pid);
        res.insert(QStringLiteral("groups_count"), groupsCount);
        res.insert(QStringLiteral("chapters_count"), chaptersCount);
        res.insert(QStringLiteral("message"),
                   QStringLiteral("Порядок сохранён! В Manga Manager AI на вкладке «Сборка» появится кнопка применения."));
        return res;
    }

    throw mma::diag::AppError(
        QStringLiteral("Unknown tool: %1").arg(toolName).toStdString(),
        "ValueError");
}

std::optional<JsonObject> handleMcpRpc(const QString& dbPath, const JsonObject& request) {
    const JsonValue* idPtr = request.find(QStringLiteral("id"));
    const bool hasId = (idPtr != nullptr && !idPtr->isNull());
    const JsonValue reqId = idPtr ? *idPtr : JsonValue(nullptr);
    const QString method = request.value(QStringLiteral("method")).toString();
    const JsonValue paramsVal = request.value(QStringLiteral("params"));
    const JsonObject params = paramsVal.isObject() ? paramsVal.asObject() : JsonObject{};

    if (method == QStringLiteral("initialize")) {
        JsonObject caps;
        caps.insert(QStringLiteral("tools"), JsonObject{});
        JsonObject serverInfo;
        serverInfo.insert(QStringLiteral("name"), QStringLiteral("manga-manager-ai"));
        serverInfo.insert(QStringLiteral("version"), QString::fromUtf8(kAppVersion));

        JsonObject result;
        result.insert(QStringLiteral("protocolVersion"), QString::fromLatin1(kMcpProtocolVersion));
        result.insert(QStringLiteral("capabilities"), std::move(caps));
        result.insert(QStringLiteral("serverInfo"), std::move(serverInfo));

        JsonObject resp;
        resp.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
        resp.insert(QStringLiteral("id"), reqId);
        resp.insert(QStringLiteral("result"), std::move(result));
        return resp;
    }

    if (method == QStringLiteral("notifications/initialized") ||
        method == QStringLiteral("notifications/cancelled")) {
        return std::nullopt;
    }

    if (method == QStringLiteral("ping")) {
        JsonObject resp;
        resp.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
        resp.insert(QStringLiteral("id"), reqId);
        resp.insert(QStringLiteral("result"), JsonObject{});
        return resp;
    }

    if (method == QStringLiteral("tools/list")) {
        JsonObject result;
        result.insert(QStringLiteral("tools"), mcpToolsSchema());

        JsonObject resp;
        resp.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
        resp.insert(QStringLiteral("id"), reqId);
        resp.insert(QStringLiteral("result"), std::move(result));
        return resp;
    }

    if (method == QStringLiteral("tools/call")) {
        const QString toolName = params.value(QStringLiteral("name")).toString();
        const JsonValue argsVal = params.value(QStringLiteral("arguments"));
        const JsonObject toolArgs = argsVal.isObject() ? argsVal.asObject() : JsonObject{};

        JsonObject contentItem;
        contentItem.insert(QStringLiteral("type"), QStringLiteral("text"));
        bool isError = false;
        try {
            const JsonObject data = handleMcpToolCall(dbPath, toolName, toolArgs);
            contentItem.insert(QStringLiteral("text"), prettyJsonText(data));
        } catch (const std::exception& exc) {
            contentItem.insert(QStringLiteral("text"),
                               QStringLiteral("Error: %1").arg(QString::fromUtf8(exc.what())));
            isError = true;
        }

        JsonArray content;
        content.push_back(JsonValue(std::move(contentItem)));
        JsonObject result;
        result.insert(QStringLiteral("content"), std::move(content));
        result.insert(QStringLiteral("isError"), isError);

        JsonObject resp;
        resp.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
        resp.insert(QStringLiteral("id"), reqId);
        resp.insert(QStringLiteral("result"), std::move(result));
        return resp;
    }

    if (!hasId) {
        return std::nullopt;
    }

    JsonObject err;
    err.insert(QStringLiteral("code"), -32601);
    err.insert(QStringLiteral("message"), QStringLiteral("Method not found: %1").arg(method));

    JsonObject resp;
    resp.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    resp.insert(QStringLiteral("id"), reqId);
    resp.insert(QStringLiteral("error"), std::move(err));
    return resp;
}

std::optional<QByteArray> handleMcpRpcLine(const QString& dbPath, const QByteArray& lineUtf8) {
    const QByteArray trimmed = lineUtf8.trimmed();
    if (trimmed.isEmpty()) {
        return std::nullopt;
    }

    const auto parsed = parseJson(trimmed);
    if (!parsed.has_value() || !parsed->isObject()) {
        JsonObject err;
        err.insert(QStringLiteral("code"), -32700);
        err.insert(QStringLiteral("message"), QStringLiteral("Parse error"));
        JsonObject resp;
        resp.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
        resp.insert(QStringLiteral("id"), nullptr);
        resp.insert(QStringLiteral("error"), std::move(err));
        return dumpJsonUtf8(JsonValue(std::move(resp)));
    }

    const auto resp = handleMcpRpc(dbPath, parsed->asObject());
    if (!resp.has_value()) {
        return std::nullopt;
    }
    return dumpJsonUtf8(JsonValue(*resp));
}

QString parseMcpDbArgs(const QStringList& args) {
    for (qsizetype i = 1; i < args.size(); ++i) {
        const QString& arg = args[i];
        if (arg == QStringLiteral("--db") && i + 1 < args.size()) {
            return args[i + 1];
        }
        if (arg.startsWith(QStringLiteral("--db="))) {
            return arg.mid(5);
        }
    }
    return {};
}

QString parseMcpDbArg(int argc, char* argv[]) {
    QStringList args;
    args.reserve(argc);
    for (int i = 0; i < argc; ++i) {
        args.push_back(QString::fromLocal8Bit(argv[i]));
    }
    return parseMcpDbArgs(args);
}

int serveMcpStdio(const QString& dbPath) {
    qInstallMessageHandler(mcpQuietQtMessageHandler);
    const QString targetDb = dbPath.trimmed().isEmpty() ? defaultMcpDbPath() : normalizeWinPath(dbPath.trimmed());

    auto dispatchLine = [&](const QByteArray& line) {
        const auto resp = handleMcpRpcLine(targetDb, line);
        if (resp.has_value()) {
            QByteArray out = *resp;
            out.append('\n');
            writeAllStdout(out);
        }
    };

#ifdef Q_OS_WIN
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    if (hIn != nullptr && hIn != INVALID_HANDLE_VALUE) {
        QByteArray pending;
        char buf[4096];
        while (true) {
            DWORD bytesRead = 0;
            const BOOL ok = ReadFile(hIn, buf, sizeof(buf), &bytesRead, nullptr);
            if (!ok || bytesRead == 0) {
                break;
            }
            pending.append(buf, static_cast<qsizetype>(bytesRead));
            qsizetype nl = -1;
            while ((nl = pending.indexOf('\n')) >= 0) {
                const QByteArray line = pending.left(nl);
                pending.remove(0, nl + 1);
                dispatchLine(line);
            }
        }
        if (!pending.trimmed().isEmpty()) {
            dispatchLine(pending);
        }
        return 0;
    }
#endif

    std::string line;
    while (std::getline(std::cin, line)) {
        dispatchLine(QByteArray::fromStdString(line));
    }
    return 0;
}

}  // namespace mma::core
