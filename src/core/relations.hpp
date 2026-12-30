#pragma once

#include "core/json_codec.hpp"
#include "core/models.hpp"
#include "core/planner.hpp"
#include "core/storage.hpp"

#include <QMap>
#include <QString>
#include <QStringList>

#include <optional>
#include <vector>

namespace mma::core {

/// Valid relation edge kinds and their localized Russian labels (exact Python EDGE_KINDS parity).
QString edgeKindLabel(const QString& kind);
bool isValidEdgeKind(const QString& kind);
QStringList allEdgeKinds();

struct GraphNode {
    QString id;
    QString title;
    QString author;
    int pages = 0;
    QString lang;
    QString badge;
    QString date;
    bool missing = false;
    std::optional<Item> item;  ///< Present for local works; std::nullopt for missing chapters
    QString note;

    bool operator==(const GraphNode& other) const = default;
};

struct GraphEdge {
    QString src;
    QString dst;
    QString kind = QStringLiteral("sequel");  ///< sequel | extra | alt | related
    QString note;
    QString origin = QStringLiteral("user");  ///< auto | user | ai | proposal

    bool operator==(const GraphEdge& other) const = default;
};

struct RelationGraph {
    QStringList nodeOrder;
    QMap<QString, GraphNode> nodes;
    std::vector<GraphEdge> edges;

    bool containsNode(const QString& id) const { return nodes.contains(id); }
    void insertNode(GraphNode node);
};

struct ExternalProposal {
    QString source;
    QString seriesTitle;
    QString summary;
    std::vector<GraphEdge> edges;
    std::vector<GraphNode> missing;
    QMap<QString, QString> authorUpdates;      ///< uid -> author
    QMap<QString, QString> titleUpdates;       ///< uid -> title
    QMap<QString, JsonObject> metaUpdates;     ///< uid -> {title_jp, release_date, ...}

    JsonObject toPayload() const;
    static ExternalProposal fromPayload(const QString& source, const JsonObject& payload);
};

/// Extract the first valid JSON object `{...}` from free-form text (handles ```json fences).
/// Throws mma::diag::AppError(..., "ValueError") if no valid JSON object is found.
JsonObject extractJsonObject(const QString& rawText);

/// Convert a scanned Item into a GraphNode matching Python `_node_from_item`.
GraphNode nodeFromItem(const Item& item);

/// Build combined relation graph from auto-detected series + saved user/AI edges + missing placeholders
/// + optional unapplied external proposal.
/// `authorKey`: "" or "__all__" = all items; "__none__" = items without author; otherwise canonicalAuthorKey.
RelationGraph buildGraph(const std::vector<Item>& items,
                         const std::vector<Series>& seriesList,
                         const std::vector<RelationEdge>& savedEdges,
                         const std::vector<MissingNode>& missingNodes,
                         const QString& authorKey = {},
                         const ExternalProposal* proposal = nullptr);

/// Return the AniDB-style subgraph containing only nodes connected (undirected) to `seedNodeId`.
RelationGraph filterConnectedComponent(const RelationGraph& graph, const QString& seedNodeId);

/// Return true if adding a `sequel` edge `newSrc -> newDst` would create a cycle (including self-loop).
bool hasSequelCycle(const std::vector<GraphEdge>& edges, const QString& newSrc, const QString& newDst);

/// Return true if an edge `(src, dst, kind)` already exists in `edges`.
bool hasDuplicateEdge(const std::vector<GraphEdge>& edges,
                      const QString& src,
                      const QString& dst,
                      const QString& kind);

/// Validation verdict for creating a directed link `srcId -> dstId` of type `kind` on a RelationGraph (F09).
struct LinkValidationResult {
    bool valid = false;
    QString code;    ///< "ok" | "missing_node" | "self_loop" | "invalid_kind" | "duplicate" | "cycle"
    QString reason;

    bool operator==(const LinkValidationResult& other) const = default;
};

/// Check whether adding `srcId -> dstId (kind)` is allowed (rejects self-loops, sequel cycles, and duplicates).
LinkValidationResult validateGraphLink(const RelationGraph& graph,
                                       const QString& srcId,
                                       const QString& dstId,
                                       const QString& kind);

/// Extract chronological list of local Items following `sequel` edges (+ optional trailing `extra` nodes).
std::vector<Item> extractReadingChain(const RelationGraph& graph,
                                      const QString& seedNodeId = {},
                                      bool includeExtras = true);

struct ExternalAiPromptResult {
    QString prompt;
    QMap<QString, QString> shortMap;  ///< "W1" -> uid
};

/// Build a copy-pasteable prompt + compact JSON for external AI tools (Antigravity, Codex, ChatGPT, Claude).
ExternalAiPromptResult buildExternalAiPrompt(const std::vector<Item>& items,
                                             const std::vector<GraphEdge>& existingEdges = {},
                                             const QString& authorLabel = {});

/// Parse JSON returned by an external AI into a verified ExternalProposal (filters unknown IDs and sequel cycles).
ExternalProposal parseExternalAiReply(const QString& rawText,
                                      const std::vector<Item>& items,
                                      const QMap<QString, QString>& shortMap = {},
                                      const QString& source = QStringLiteral("Внешний ИИ"));

/// Persist an accepted ExternalProposal into SQLite (edges, missing nodes, author/title edits, work_meta).
void applyProposal(Store& store, const std::vector<Item>& items, const ExternalProposal& proposal);

}  // namespace mma::core
