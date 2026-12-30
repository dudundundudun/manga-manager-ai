#pragma once

#include "core/models.hpp"

#include <QSet>
#include <QString>
#include <QStringList>

#include <vector>

namespace mma::core {

/// Extract canonical author/circle/artist name tokens for catalog recognition (matches catalog.names).
QSet<QString> catalogAuthorNames(const QString& value);

struct Catalog {
    QString title;
    QStringList authors;
    QString source;
    QString checked;
    QStringList titles;
    QString unit = QStringLiteral("Том");

    bool recognizes(const QString& author) const;
    QString numbered() const;

    /// Parse numbered bibliography text ("1. Title\n2. Title\n...") with strict gap/duplicate validation.
    /// Throws mma::diag::AppError(..., "ValueError") on invalid input.
    static Catalog read(const QString& title,
                        const QString& authorsPipeSeparated,
                        const QString& source,
                        const QString& text,
                        const QString& unit = QStringLiteral("Том"),
                        const QString& checked = {});
};

/// Built-in Japanese Kobo catalog and builtin catalog list (mirrors core/catalog.py KOBO/BUILTIN).
const Catalog& koboCatalog();
const std::vector<Catalog>& builtinCatalogs();

/// Parse any pasted chapter/volume list (numbered, unnumbered, 0 or 1.5, or copied lines).
/// Mirrors core/online.py parse_flexible_toc.
QStringList parseFlexibleToc(const QString& text);

/// Fast local (no-AI) matching of ordered series titles against library items.
/// Returns rows aligned with tocTitles. Mirrors core/online.py match_toc_to_items.
std::vector<std::vector<Item>> matchTocToItems(const QStringList& tocTitles,
                                               const std::vector<Item>& items,
                                               const QString& authorHint = {});

}  // namespace mma::core
