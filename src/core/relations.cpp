#include "core/relations.hpp"

#include "core/diagnostics.hpp"
#include "core/parser.hpp"
#include "core/win_paths.hpp"

#include <QHash>
#include <QJsonDocument>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <deque>
#include <set>
#include <tuple>

namespace mma::core {

namespace {

QString winPathStem(const QString& path) {
    const QString name = winFileName(path);
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot > 0) {
        return name.left(dot);
    }
    return name;
}

using EdgeTriple = std::tuple<QString, QString, QString>;

}  // namespace

QString edgeKindLabel(const QString& kind) {
    if (kind == QLatin1String("sequel")) return QStringLiteral("продолжение");
    if (kind == QLatin1String("extra")) return QStringLiteral("бонус / экстра");
    if (kind == QLatin1String("alt")) return QStringLiteral("другая версия");
    if (kind == QLatin1String("related")) return QStringLiteral("связано");
    return kind;
}

bool isValidEdgeKind(const QString& kind) {
    return kind == QLatin1String("sequel") || kind == QLatin1String("extra") ||
           kind == QLatin1String("alt") || kind == QLatin1String("related");
}

QStringList allEdgeKinds() {
    return {
        QStringLiteral("sequel"),
        QStringLiteral("extra"),
        QStringLiteral("alt"),
        QStringLiteral("related"),
    };
}

void RelationGraph::insertNode(GraphNode node) {
    const QString id = node.id;
    if (!nodes.contains(id)) {
        nodeOrder.append(id);
    }
    nodes.insert(id, std::move(node));
}

JsonObject ExternalProposal::toPayload() const {
    JsonObject obj;
    obj.insert(QStringLiteral("series_title"), JsonValue(seriesTitle));
    obj.insert(QStringLiteral("summary"), JsonValue(summary));

    JsonArray edgeArr;
    edgeArr.reserve(edges.size());
    for (const GraphEdge& e : edges) {
        JsonObject eo;
        eo.insert(QStringLiteral("src"), JsonValue(e.src));
        eo.insert(QStringLiteral("dst"), JsonValue(e.dst));
        eo.insert(QStringLiteral("kind"), JsonValue(e.kind));
        eo.insert(QStringLiteral("note"), JsonValue(e.note));
        edgeArr.emplace_back(std::move(eo));
    }
    obj.insert(QStringLiteral("edges"), JsonValue(std::move(edgeArr)));

    JsonArray missArr;
    missArr.reserve(missing.size());
    for (const GraphNode& m : missing) {
        JsonObject mo;
        mo.insert(QStringLiteral("id"), JsonValue(m.id));
        mo.insert(QStringLiteral("title"), JsonValue(m.title));
        mo.insert(QStringLiteral("author"), JsonValue(m.author));
        mo.insert(QStringLiteral("date"), JsonValue(m.date));
        mo.insert(QStringLiteral("note"), JsonValue(m.note));
        missArr.emplace_back(std::move(mo));
    }
    obj.insert(QStringLiteral("missing"), JsonValue(std::move(missArr)));

    JsonObject authObj;
    for (auto it = authorUpdates.constBegin(); it != authorUpdates.constEnd(); ++it) {
        authObj.insert(it.key(), JsonValue(it.value()));
    }
    obj.insert(QStringLiteral("author_updates"), JsonValue(std::move(authObj)));

    JsonObject titleObj;
    for (auto it = titleUpdates.constBegin(); it != titleUpdates.constEnd(); ++it) {
        titleObj.insert(it.key(), JsonValue(it.value()));
    }
    obj.insert(QStringLiteral("title_updates"), JsonValue(std::move(titleObj)));

    JsonObject metaObj;
    for (auto it = metaUpdates.constBegin(); it != metaUpdates.constEnd(); ++it) {
        metaObj.insert(it.key(), JsonValue(it.value()));
    }
    obj.insert(QStringLiteral("meta_updates"), JsonValue(std::move(metaObj)));
    return obj;
}

ExternalProposal ExternalProposal::fromPayload(const QString& source, const JsonObject& payload) {
    ExternalProposal prop;
    prop.source = source;
    prop.seriesTitle = payload.value(QStringLiteral("series_title")).toString().trimmed();
    prop.summary = payload.value(QStringLiteral("summary")).toString().trimmed();

    if (const JsonValue* ev = payload.find(QStringLiteral("edges")); ev != nullptr && ev->isArray()) {
        for (const JsonValue& row : ev->asArray()) {
            if (!row.isObject()) continue;
            const JsonObject& eo = row.asObject();
            const QString src = eo.value(QStringLiteral("src")).toString();
            const QString dst = eo.value(QStringLiteral("dst")).toString();
            if (src.isEmpty() || dst.isEmpty() || src == dst) continue;
            QString kind = eo.value(QStringLiteral("kind")).toString();
            if (kind.isEmpty()) kind = QStringLiteral("sequel");
            prop.edges.push_back(GraphEdge{
                src, dst, kind, eo.value(QStringLiteral("note")).toString(), QStringLiteral("proposal")});
        }
    }

    if (const JsonValue* mv = payload.find(QStringLiteral("missing")); mv != nullptr && mv->isArray()) {
        for (const JsonValue& row : mv->asArray()) {
            if (!row.isObject()) continue;
            const JsonObject& mo = row.asObject();
            const QString id = mo.value(QStringLiteral("id")).toString();
            const QString title = mo.value(QStringLiteral("title")).toString();
            if (id.isEmpty() || title.isEmpty()) continue;
            GraphNode gn;
            gn.id = id;
            gn.title = title;
            gn.author = mo.value(QStringLiteral("author")).toString();
            gn.date = mo.value(QStringLiteral("date")).toString();
            gn.missing = true;
            gn.badge = QStringLiteral("Нет на диске");
            gn.note = mo.value(QStringLiteral("note")).toString();
            prop.missing.push_back(std::move(gn));
        }
    }

    if (const JsonValue* av = payload.find(QStringLiteral("author_updates")); av != nullptr && av->isObject()) {
        for (const auto& [k, v] : av->asObject().entries()) {
            if (!v.toString().isEmpty()) {
                prop.authorUpdates.insert(k, v.toString());
            }
        }
    }
    if (const JsonValue* tv = payload.find(QStringLiteral("title_updates")); tv != nullptr && tv->isObject()) {
        for (const auto& [k, v] : tv->asObject().entries()) {
            if (!v.toString().isEmpty()) {
                prop.titleUpdates.insert(k, v.toString());
            }
        }
    }
    if (const JsonValue* mtv = payload.find(QStringLiteral("meta_updates")); mtv != nullptr && mtv->isObject()) {
        for (const auto& [k, v] : mtv->asObject().entries()) {
            if (v.isObject()) {
                prop.metaUpdates.insert(k, v.asObject());
            }
        }
    }
    return prop;
}

JsonObject extractJsonObject(const QString& rawText) {
    const QString text = rawText.trimmed();
    if (text.isEmpty()) {
        throw mma::diag::AppError("Пустой ответ — JSON не найден", "ValueError");
    }

    // Fast path: whole text is already a valid JSON object
    if (const auto direct = parseJson(text); direct.has_value() && direct->isObject()) {
        return direct->asObject();
    }

    // Scan for balanced top-level `{ ... }` segments (respecting string literals and escapes)
    const qsizetype n = text.size();
    for (qsizetype start = 0; start < n; ++start) {
        if (text[start] != QLatin1Char('{')) {
            continue;
        }
        int depth = 0;
        bool inStr = false;
        bool escaped = false;
        for (qsizetype i = start; i < n; ++i) {
            const QChar ch = text[i];
            if (inStr) {
                if (escaped) {
                    escaped = false;
                } else if (ch == QLatin1Char('\\')) {
                    escaped = true;
                } else if (ch == QLatin1Char('"')) {
                    inStr = false;
                }
                continue;
            }
            if (ch == QLatin1Char('"')) {
                inStr = true;
            } else if (ch == QLatin1Char('{')) {
                ++depth;
            } else if (ch == QLatin1Char('}')) {
                --depth;
                if (depth == 0) {
                    const QString candidate = text.mid(start, i - start + 1);
                    if (const auto parsed = parseJson(candidate);
                        parsed.has_value() && parsed->isObject()) {
                        return parsed->asObject();
                    }
                    break;
                }
            }
        }
    }
    throw mma::diag::AppError("Не удалось извлечь JSON-объект из текста ответа", "ValueError");
}

GraphNode nodeFromItem(const Item& it) {
    const QString folderName = it.isArchive ? winPathStem(it.path) : winFileName(it.path);
    QString label = (!it.title.isEmpty() && casefold(it.title) != casefold(folderName))
                        ? it.title
                        : folderName;
    if (!it.number.isEmpty() && !label.contains(it.number)) {
        label = QStringLiteral("%1 · %2").arg(label, it.number);
    }
    const QString badge = !it.number.isEmpty()
                              ? QStringLiteral("Глава %1").arg(it.number)
                              : (it.isArchive ? QStringLiteral("Архив") : QStringLiteral("Манга"));

    GraphNode node;
    node.id = it.uid;
    node.title = label;
    node.author = it.author;
    node.pages = static_cast<int>(it.pages.size());
    node.lang = it.lang;
    node.badge = badge;
    node.missing = false;
    node.item = it;
    return node;
}

RelationGraph buildGraph(const std::vector<Item>& items,
                         const std::vector<Series>& seriesList,
                         const std::vector<RelationEdge>& savedEdges,
                         const std::vector<MissingNode>& missingNodes,
                         const QString& authorKey,
                         const ExternalProposal* proposal) {
    std::vector<Item> filtered;
    filtered.reserve(items.size());
    for (const Item& it : items) {
        if (authorKey == QLatin1String("__none__")) {
            if (!it.author.isEmpty()) continue;
        } else if (!authorKey.isEmpty() && authorKey != QLatin1String("__all__")) {
            if (it.author.isEmpty() || canonicalAuthorKey(it.author) != authorKey) continue;
        }
        filtered.push_back(it);
    }

    std::sort(filtered.begin(), filtered.end(), [](const Item& a, const Item& b) {
        return natural(a.path) < natural(b.path);
    });

    RelationGraph graph;
    for (const Item& it : filtered) {
        graph.insertNode(nodeFromItem(it));
    }

    std::set<EdgeTriple> savedEdgePairs;
    for (const RelationEdge& e : savedEdges) {
        savedEdgePairs.insert({e.src, e.dst, e.kind});
    }

    QSet<QString> visibleIds;
    for (const QString& id : graph.nodeOrder) {
        visibleIds.insert(id);
    }

    for (const MissingNode& m : missingNodes) {
        const QString mAk = m.author.isEmpty() ? QString() : canonicalAuthorKey(m.author);
        bool connected = false;
        for (const RelationEdge& e : savedEdges) {
            if ((e.src == m.id || e.dst == m.id) &&
                (visibleIds.contains(e.src) || visibleIds.contains(e.dst))) {
                connected = true;
                break;
            }
        }
        if (authorKey.isEmpty() || authorKey == QLatin1String("__all__") || connected ||
            (!mAk.isEmpty() && mAk == authorKey)) {
            GraphNode mn;
            mn.id = m.id;
            mn.title = m.title;
            mn.author = m.author;
            mn.date = m.releaseDate;
            mn.missing = true;
            mn.badge = QStringLiteral("Нет на диске");
            mn.note = m.note;
            graph.insertNode(std::move(mn));
        }
    }

    if (proposal != nullptr) {
        for (const GraphNode& m : proposal->missing) {
            if (!graph.containsNode(m.id)) {
                graph.insertNode(m);
            }
        }
    }

    // 1) Auto edges from detected multi-chapter series (unless overridden by saved edges)
    std::set<EdgeTriple> seenEdges;
    for (const Series& s : seriesList) {
        if (s.hidden) continue;
        QString prevUid;
        for (const Slot& slot : s.slotList) {
            if (slot.excluded || slot.options.empty()) continue;
            const Item& mainIt = slot.selected.has_value() ? *slot.selected : slot.options.front();
            if (!graph.containsNode(mainIt.uid)) {
                continue;
            }
            if (!prevUid.isEmpty() && prevUid != mainIt.uid) {
                const EdgeTriple fwd{prevUid, mainIt.uid, QStringLiteral("sequel")};
                const EdgeTriple rev{mainIt.uid, prevUid, QStringLiteral("sequel")};
                if (!savedEdgePairs.contains(fwd) && !savedEdgePairs.contains(rev) &&
                    !seenEdges.contains(fwd)) {
                    graph.edges.push_back(GraphEdge{
                        prevUid, mainIt.uid, QStringLiteral("sequel"), QStringLiteral("Авто"),
                        QStringLiteral("auto")});
                    seenEdges.insert(fwd);
                }
            }
            for (const Item& opt : slot.options) {
                if (opt.uid != mainIt.uid && graph.containsNode(opt.uid)) {
                    const EdgeTriple altKey{mainIt.uid, opt.uid, QStringLiteral("alt")};
                    if (!savedEdgePairs.contains(altKey) && !seenEdges.contains(altKey)) {
                        graph.edges.push_back(GraphEdge{
                            mainIt.uid, opt.uid, QStringLiteral("alt"),
                            QStringLiteral("Другой перевод"), QStringLiteral("auto")});
                        seenEdges.insert(altKey);
                    }
                }
            }
            prevUid = mainIt.uid;
        }
    }

    // 2) Saved user / AI edges
    for (const RelationEdge& e : savedEdges) {
        if (graph.containsNode(e.src) && graph.containsNode(e.dst) && e.src != e.dst) {
            const EdgeTriple k{e.src, e.dst, e.kind};
            if (!seenEdges.contains(k)) {
                graph.edges.push_back(GraphEdge{
                    e.src, e.dst, e.kind, e.note,
                    e.origin.isEmpty() ? QStringLiteral("user") : e.origin});
                seenEdges.insert(k);
            }
        }
    }

    // 3) Preview edges from an unapplied External AI proposal
    if (proposal != nullptr) {
        for (const GraphEdge& e : proposal->edges) {
            if (graph.containsNode(e.src) && graph.containsNode(e.dst) && e.src != e.dst) {
                const EdgeTriple k{e.src, e.dst, e.kind};
                if (!seenEdges.contains(k)) {
                    graph.edges.push_back(GraphEdge{
                        e.src, e.dst, e.kind,
                        e.note.isEmpty() ? QStringLiteral("ИИ (%1)").arg(proposal->source) : e.note,
                        QStringLiteral("proposal")});
                    seenEdges.insert(k);
                }
            }
        }
    }

    return graph;
}

RelationGraph filterConnectedComponent(const RelationGraph& graph, const QString& seedNodeId) {
    if (seedNodeId.isEmpty() || !graph.containsNode(seedNodeId)) {
        return {};
    }
    QHash<QString, QSet<QString>> undir;
    for (const GraphEdge& e : graph.edges) {
        if (graph.containsNode(e.src) && graph.containsNode(e.dst)) {
            undir[e.src].insert(e.dst);
            undir[e.dst].insert(e.src);
        }
    }

    QSet<QString> visited;
    std::deque<QString> q;
    q.push_back(seedNodeId);
    while (!q.empty()) {
        const QString cur = q.front();
        q.pop_front();
        if (visited.contains(cur)) continue;
        visited.insert(cur);
        for (const QString& nb : undir.value(cur)) {
            if (!visited.contains(nb)) {
                q.push_back(nb);
            }
        }
    }

    RelationGraph sub;
    for (const QString& nid : graph.nodeOrder) {
        if (visited.contains(nid)) {
            sub.insertNode(graph.nodes.value(nid));
        }
    }
    for (const GraphEdge& e : graph.edges) {
        if (visited.contains(e.src) && visited.contains(e.dst)) {
            sub.edges.push_back(e);
        }
    }
    return sub;
}

bool hasSequelCycle(const std::vector<GraphEdge>& edges,
                    const QString& newSrc,
                    const QString& newDst) {
    if (newSrc == newDst) {
        return true;
    }
    QHash<QString, QStringList> adj;
    for (const GraphEdge& e : edges) {
        if (e.kind == QLatin1String("sequel")) {
            adj[e.src].append(e.dst);
        }
    }

    std::deque<QString> q;
    QSet<QString> visited;
    q.push_back(newDst);
    visited.insert(newDst);
    while (!q.empty()) {
        const QString cur = q.front();
        q.pop_front();
        if (cur == newSrc) {
            return true;
        }
        for (const QString& nxt : adj.value(cur)) {
            if (!visited.contains(nxt)) {
                visited.insert(nxt);
                q.push_back(nxt);
            }
        }
    }
    return false;
}

bool hasDuplicateEdge(const std::vector<GraphEdge>& edges,
                      const QString& src,
                      const QString& dst,
                      const QString& kind) {
    for (const GraphEdge& e : edges) {
        if (e.src == src && e.dst == dst && e.kind == kind) {
            return true;
        }
    }
    return false;
}

LinkValidationResult validateGraphLink(const RelationGraph& graph,
                                       const QString& srcId,
                                       const QString& dstId,
                                       const QString& kind) {
    if (srcId.isEmpty() || dstId.isEmpty() || !graph.containsNode(srcId) || !graph.containsNode(dstId)) {
        return {false, QStringLiteral("missing_node"),
                QStringLiteral("Выберите две существующие карточки на графе.")};
    }
    if (srcId == dstId) {
        return {false, QStringLiteral("self_loop"),
                QStringLiteral("Петля отклонена: глава не может быть связана сама с собой.")};
    }
    if (!isValidEdgeKind(kind)) {
        return {false, QStringLiteral("invalid_kind"),
                QStringLiteral("Неизвестный тип связи.")};
    }
    if (hasDuplicateEdge(graph.edges, srcId, dstId, kind)) {
        return {false, QStringLiteral("duplicate"),
                QStringLiteral("Дубликат отклонён: связь «%1» между этими главами уже существует.")
                    .arg(edgeKindLabel(kind))};
    }
    if (kind == QLatin1String("sequel") && hasSequelCycle(graph.edges, srcId, dstId)) {
        return {false, QStringLiteral("cycle"),
                QStringLiteral("Запрещённый цикл продолжений — проверьте направление стрелки.")};
    }
    return {true, QStringLiteral("ok"),
            QStringLiteral("Допустимая цель (%1)").arg(edgeKindLabel(kind))};
}

std::vector<Item> extractReadingChain(const RelationGraph& graph,
                                      const QString& seedNodeId,
                                      bool includeExtras) {
    QHash<QString, QStringList> sequelOut;
    QHash<QString, QStringList> extrasOf;
    for (const GraphEdge& e : graph.edges) {
        if (e.kind == QLatin1String("sequel")) {
            sequelOut[e.src].append(e.dst);
        } else if (e.kind == QLatin1String("extra")) {
            extrasOf[e.src].append(e.dst);
        }
    }

    QSet<QString> scope;
    if (!seedNodeId.isEmpty() && graph.containsNode(seedNodeId)) {
        QHash<QString, QSet<QString>> undir;
        for (const GraphEdge& e : graph.edges) {
            if (e.kind == QLatin1String("sequel") || e.kind == QLatin1String("extra")) {
                undir[e.src].insert(e.dst);
                undir[e.dst].insert(e.src);
            }
        }
        std::deque<QString> q;
        q.push_back(seedNodeId);
        while (!q.empty()) {
            const QString cur = q.front();
            q.pop_front();
            if (scope.contains(cur)) continue;
            scope.insert(cur);
            for (const QString& nb : undir.value(cur)) {
                if (!scope.contains(nb)) {
                    q.push_back(nb);
                }
            }
        }
    } else {
        for (const GraphEdge& e : graph.edges) {
            if (e.kind == QLatin1String("sequel")) {
                if (graph.containsNode(e.src)) scope.insert(e.src);
                if (graph.containsNode(e.dst)) scope.insert(e.dst);
            }
        }
        if (scope.isEmpty()) {
            for (const QString& nid : graph.nodeOrder) {
                scope.insert(nid);
            }
        }
    }

    QHash<QString, int> indeg;
    for (const QString& nid : scope) {
        indeg.insert(nid, 0);
    }
    for (const QString& u : scope) {
        for (const QString& v : sequelOut.value(u)) {
            if (scope.contains(v)) {
                indeg[v] += 1;
            }
        }
    }

    QSet<QString> extraTargets;
    for (const QString& src : scope) {
        for (const QString& dst : extrasOf.value(src)) {
            if (scope.contains(dst) && indeg.value(dst) == 0 && sequelOut.value(dst).isEmpty()) {
                extraTargets.insert(dst);
            }
        }
    }

    QStringList spineNodes;
    for (const QString& nid : graph.nodeOrder) {
        if (scope.contains(nid) && !extraTargets.contains(nid)) {
            spineNodes.append(nid);
        }
    }

    auto naturalTitleLess = [&](const QString& a, const QString& b) {
        return natural(graph.nodes.value(a).title) < natural(graph.nodes.value(b).title);
    };

    QStringList ready;
    for (const QString& nid : spineNodes) {
        if (indeg.value(nid) == 0) {
            ready.append(nid);
        }
    }
    std::sort(ready.begin(), ready.end(), naturalTitleLess);

    QStringList orderedIds;
    QSet<QString> seen;
    while (!ready.isEmpty()) {
        const QString u = ready.takeFirst();
        if (seen.contains(u)) continue;
        seen.insert(u);
        orderedIds.append(u);
        for (const QString& v : sequelOut.value(u)) {
            if (scope.contains(v) && !extraTargets.contains(v)) {
                indeg[v] -= 1;
                if (indeg.value(v) <= 0 && !seen.contains(v)) {
                    ready.append(v);
                    std::sort(ready.begin(), ready.end(), naturalTitleLess);
                }
            }
        }
    }
    for (const QString& u : spineNodes) {
        if (!seen.contains(u)) {
            orderedIds.append(u);
            seen.insert(u);
        }
    }

    if (includeExtras) {
        const QStringList snapshot = orderedIds;
        for (const QString& u : snapshot) {
            for (const QString& ex : extrasOf.value(u)) {
                if (scope.contains(ex) && !seen.contains(ex)) {
                    orderedIds.append(ex);
                    seen.insert(ex);
                }
            }
        }
    }

    std::vector<Item> result;
    result.reserve(static_cast<std::size_t>(orderedIds.size()));
    for (const QString& nid : orderedIds) {
        const auto it = graph.nodes.constFind(nid);
        if (it != graph.nodes.constEnd() && it->item.has_value() && !it->missing) {
            result.push_back(*it->item);
        }
    }
    return result;
}

ExternalAiPromptResult buildExternalAiPrompt(const std::vector<Item>& items,
                                             const std::vector<GraphEdge>& existingEdges,
                                             const QString& authorLabel) {
    ExternalAiPromptResult res;
    QHash<QString, QString> uidToShort;
    JsonArray works;
    works.reserve(items.size());

    for (std::size_t idx = 0; idx < items.size(); ++idx) {
        const Item& it = items[idx];
        const QString code = QStringLiteral("W%1").arg(idx + 1);
        res.shortMap.insert(code, it.uid);
        uidToShort.insert(it.uid, code);

        JsonObject w;
        w.insert(QStringLiteral("id"), JsonValue(code));
        w.insert(QStringLiteral("folder"), JsonValue(winFileName(it.path)));
        w.insert(QStringLiteral("author"), JsonValue(it.author));
        w.insert(QStringLiteral("pages"), JsonValue(static_cast<qint64>(it.pages.size())));
        w.insert(QStringLiteral("lang"), JsonValue(it.lang));
        works.emplace_back(std::move(w));
    }

    JsonArray known;
    for (const GraphEdge& e : existingEdges) {
        if (e.origin != QLatin1String("auto") &&
            uidToShort.contains(e.src) && uidToShort.contains(e.dst)) {
            JsonObject ke;
            ke.insert(QStringLiteral("from"), JsonValue(uidToShort.value(e.src)));
            ke.insert(QStringLiteral("to"), JsonValue(uidToShort.value(e.dst)));
            ke.insert(QStringLiteral("kind"), JsonValue(e.kind));
            known.emplace_back(std::move(ke));
        }
    }

    JsonObject payload;
    payload.insert(QStringLiteral("works"), JsonValue(std::move(works)));
    if (!authorLabel.isEmpty()) {
        payload.insert(QStringLiteral("author_hint"), JsonValue(authorLabel));
    }
    if (!known.empty()) {
        payload.insert(QStringLiteral("existing_links"), JsonValue(std::move(known)));
    }

    const QString header = QStringLiteral(
        "Помоги разобрать связи и правильный порядок чтения для моей коллекции манги / додзинси.\n"
        "Ниже список папок (у каждого элемента есть короткий id вида W1, W2...).\n"
        "Если можешь, проверь по японским каталогам (DLsite, Rakuten Kobo JP, E-Hentai, DoujinLabo, MangaUpdates), "
        "какие работы относятся к одной истории, кто автор (если не указан), какая часть идёт за какой "
        "и нет ли пропущенных глав.\n\n"
        "Верни ТОЛЬКО JSON вот такого формата:\n"
        "```json\n"
        "{\n"
        "  \"series_title\": \"Название серии (если одна главная серия)\",\n"
        "  \"summary\": \"Короткое пояснение на русском, откуда взят порядок\",\n"
        "  \"author_updates\": {\"W4\": \"Имя Автора\"},\n"
        "  \"missing\": [{\"id\": \"M1\", \"title\": \"Пропущенная глава 2\", \"date\": \"2024-05\"}],\n"
        "  \"edges\": [\n"
        "    {\"from\": \"W1\", \"to\": \"W2\", \"kind\": \"sequel\", \"note\": \"Том 1 -> Том 2\"},\n"
        "    {\"from\": \"W2\", \"to\": \"W3\", \"kind\": \"extra\", \"note\": \"Бонус\"},\n"
        "    {\"from\": \"W2\", \"to\": \"W5\", \"kind\": \"alt\", \"note\": \"Другой перевод\"}\n"
        "  ]\n"
        "}\n"
        "```\n"
        "Допустимые kind: \"sequel\" (продолжение), \"extra\" (бонус/экстра), \"alt\" (другой перевод/версия), \"related\" (связано).\n\n"
        "Данные библиотеки:\n");

    const QByteArray prettyUtf8 =
        QJsonDocument::fromJson(dumpJsonUtf8(JsonValue(payload))).toJson(QJsonDocument::Indented);
    res.prompt = header + QString::fromUtf8(prettyUtf8);
    return res;
}

ExternalProposal parseExternalAiReply(const QString& rawText,
                                      const std::vector<Item>& items,
                                      const QMap<QString, QString>& shortMap,
                                      const QString& source) {
    const JsonObject data = extractJsonObject(rawText);
    QHash<QString, Item> byUid;
    QHash<QString, QString> lookup;
    for (auto it = shortMap.constBegin(); it != shortMap.constEnd(); ++it) {
        lookup.insert(it.key(), it.value());
    }
    for (std::size_t idx = 0; idx < items.size(); ++idx) {
        const Item& it = items[idx];
        byUid.insert(it.uid, it);
        const QString code = QStringLiteral("W%1").arg(idx + 1);
        if (!lookup.contains(code)) {
            lookup.insert(code, it.uid);
        }
        lookup.insert(it.uid, it.uid);
        lookup.insert(winFileName(it.path), it.uid);
    }

    std::vector<GraphNode> missingNodes;
    QHash<QString, QString> missingMap;
    if (const JsonValue* mv = data.find(QStringLiteral("missing")); mv != nullptr && mv->isArray()) {
        for (const JsonValue& row : mv->asArray()) {
            if (!row.isObject()) continue;
            const JsonObject& mo = row.asObject();
            const QString title = mo.value(QStringLiteral("title")).toString().trimmed();
            if (title.isEmpty()) continue;
            QString rawId = mo.value(QStringLiteral("id")).toString().trimmed();
            if (rawId.isEmpty()) {
                rawId = QStringLiteral("M%1").arg(missingNodes.size() + 1);
            }
            const QString nodeId =
                rawId.startsWith(QStringLiteral("missing:"))
                    ? rawId
                    : (QStringLiteral("missing:") + QUuid::createUuid().toString(QUuid::Id128).left(8));
            missingMap.insert(rawId, nodeId);

            GraphNode gn;
            gn.id = nodeId;
            gn.title = title.left(180);
            gn.author = mo.value(QStringLiteral("author")).toString().trimmed().left(120);
            gn.date = mo.value(QStringLiteral("date")).toString().trimmed().left(32);
            gn.missing = true;
            gn.badge = QStringLiteral("Нет на диске");
            gn.note = mo.value(QStringLiteral("note")).toString().trimmed().left(240);
            missingNodes.push_back(std::move(gn));
        }
    }

    auto resolveId = [&](const QString& rawTok) -> QString {
        const QString tok = rawTok.trimmed();
        if (lookup.contains(tok)) return lookup.value(tok);
        if (missingMap.contains(tok)) return missingMap.value(tok);
        return {};
    };

    std::vector<GraphEdge> edges;
    std::set<EdgeTriple> seen;
    if (const JsonValue* ev = data.find(QStringLiteral("edges")); ev != nullptr && ev->isArray()) {
        for (const JsonValue& row : ev->asArray()) {
            if (!row.isObject()) continue;
            const JsonObject& eo = row.asObject();
            QString rawFrom = eo.value(QStringLiteral("from")).toString();
            if (rawFrom.isEmpty()) rawFrom = eo.value(QStringLiteral("src")).toString();
            QString rawTo = eo.value(QStringLiteral("to")).toString();
            if (rawTo.isEmpty()) rawTo = eo.value(QStringLiteral("dst")).toString();

            QString src = resolveId(rawFrom);
            QString dst = resolveId(rawTo);
            QString kind = casefold(eo.value(QStringLiteral("kind")).toString().trimmed());
            if (kind.isEmpty()) kind = QStringLiteral("sequel");
            if (kind == QLatin1String("prequel")) {
                std::swap(src, dst);
                kind = QStringLiteral("sequel");
            }
            if (!isValidEdgeKind(kind)) {
                kind = QStringLiteral("related");
            }
            if (src.isEmpty() || dst.isEmpty() || src == dst) continue;
            if (kind == QLatin1String("sequel") && hasSequelCycle(edges, src, dst)) continue;

            const EdgeTriple keyTriple{src, dst, kind};
            if (!seen.contains(keyTriple)) {
                seen.insert(keyTriple);
                edges.push_back(GraphEdge{
                    src, dst, kind,
                    eo.value(QStringLiteral("note")).toString().trimmed().left(180),
                    QStringLiteral("proposal")});
            }
        }
    }

    QMap<QString, QString> authorUpdates;
    if (const JsonValue* av = data.find(QStringLiteral("author_updates")); av != nullptr && av->isObject()) {
        for (const auto& [rawId, val] : av->asObject().entries()) {
            const QString uid = resolveId(rawId);
            const QString author = val.toString().trimmed();
            if (byUid.contains(uid) && !author.isEmpty()) {
                authorUpdates.insert(uid, author.left(160));
            }
        }
    }

    QMap<QString, QString> titleUpdates;
    if (const JsonValue* tv = data.find(QStringLiteral("title_updates")); tv != nullptr && tv->isObject()) {
        for (const auto& [rawId, val] : tv->asObject().entries()) {
            const QString uid = resolveId(rawId);
            const QString title = val.toString().trimmed();
            if (byUid.contains(uid) && !title.isEmpty()) {
                titleUpdates.insert(uid, title.left(200));
            }
        }
    }

    if (edges.empty() && authorUpdates.isEmpty() && titleUpdates.isEmpty() && missingNodes.empty()) {
        throw mma::diag::AppError(
            "В ответе ИИ не нашлось подходящих связей или правок для текущих папок.", "ValueError");
    }

    ExternalProposal prop;
    prop.source = source;
    prop.seriesTitle = data.value(QStringLiteral("series_title")).toString().trimmed().left(180);
    prop.summary = data.value(QStringLiteral("summary")).toString().trimmed().left(500);
    prop.edges = std::move(edges);
    prop.missing = std::move(missingNodes);
    prop.authorUpdates = std::move(authorUpdates);
    prop.titleUpdates = std::move(titleUpdates);
    return prop;
}

void applyProposal(Store& store, const std::vector<Item>& items, const ExternalProposal& proposal) {
    QHash<QString, Item> byUid;
    for (const Item& it : items) {
        byUid.insert(it.uid, it);
    }

    for (const GraphNode& m : proposal.missing) {
        store.saveMissingNode(m.id, m.title, m.author, m.date, m.note);
    }
    for (const GraphEdge& e : proposal.edges) {
        store.saveEdge(e.src, e.dst, e.kind, e.note, QStringLiteral("ai"));
    }

    auto writeEdit = [&](const Item& it, const QString& newTitle, const QString& newAuthor) {
        JsonObject fields;
        fields.insert(QStringLiteral("title"), JsonValue(newTitle));
        fields.insert(QStringLiteral("author"), JsonValue(newAuthor));
        fields.insert(QStringLiteral("number"), JsonValue(it.number));
        fields.insert(QStringLiteral("volume"), JsonValue(it.volume));
        fields.insert(QStringLiteral("lang"), JsonValue(it.lang));
        fields.insert(QStringLiteral("translator"), JsonValue(it.translator));
        fields.insert(QStringLiteral("marker"), JsonValue(it.marker));

        JsonObject val;
        val.insert(QStringLiteral("digest"), JsonValue(it.digest));
        val.insert(QStringLiteral("fields"), JsonValue(std::move(fields)));
        store.decide(QStringLiteral("edit"), it.uid, JsonValue(std::move(val)), it.path);
    };

    for (auto it = proposal.authorUpdates.constBegin(); it != proposal.authorUpdates.constEnd(); ++it) {
        if (byUid.contains(it.key())) {
            const Item& item = byUid.value(it.key());
            const QString newTitle = proposal.titleUpdates.value(it.key(), item.title);
            writeEdit(item, newTitle, it.value());
        }
    }
    for (auto it = proposal.titleUpdates.constBegin(); it != proposal.titleUpdates.constEnd(); ++it) {
        if (proposal.authorUpdates.contains(it.key())) continue;
        if (byUid.contains(it.key())) {
            const Item& item = byUid.value(it.key());
            writeEdit(item, it.value(), item.author);
        }
    }

    for (auto it = proposal.metaUpdates.constBegin(); it != proposal.metaUpdates.constEnd(); ++it) {
        if (!byUid.contains(it.key())) continue;
        const JsonObject& mo = it.value();
        WorkMetaPatch patch;
        if (const auto* v = mo.find(QStringLiteral("title_jp")); v && v->isString()) patch.titleJp = v->toString();
        if (const auto* v = mo.find(QStringLiteral("series")); v && v->isString()) patch.series = v->toString();
        if (const auto* v = mo.find(QStringLiteral("release_date")); v && v->isString()) patch.releaseDate = v->toString();
        if (const auto* v = mo.find(QStringLiteral("rj_code")); v && v->isString()) patch.rjCode = v->toString();
        if (const auto* v = mo.find(QStringLiteral("source_url")); v && v->isString()) patch.sourceUrl = v->toString();
        if (const auto* v = mo.find(QStringLiteral("note")); v && v->isString()) patch.note = v->toString();
        if (const auto* v = mo.find(QStringLiteral("tags")); v && v->isString()) patch.tags = v->toString();
        store.saveWorkMeta(it.key(), patch);
    }
}

}  // namespace mma::core
