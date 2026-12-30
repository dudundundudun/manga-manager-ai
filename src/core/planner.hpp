#pragma once

#include "core/authors.hpp"
#include "core/json_codec.hpp"
#include "core/models.hpp"

#include <QMap>
#include <QPair>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>
#include <vector>

namespace mma::core {

inline constexpr const char* kCategoryNew = "Новые сборники";
inline constexpr const char* kCategoryCheck = "Спорные и дубли";
inline constexpr const char* kCategoryReady = "Готовые сборники";
inline constexpr const char* kCategoryUpdate = "Обновления";
inline constexpr const char* kCategorySingle = "Одиночные";
inline constexpr const char* kCategoryHidden = "Скрытые";

inline constexpr const char* kCatalogAuthorFolder = "author_folder";
inline constexpr const char* kCatalogBracketFlat = "bracket_flat";
inline constexpr const char* kCatalogTitleFlat = "title_flat";

/// Sanitize a folder/file name for Windows (illegal chars, 100-char limit, reserved device names).
QString safeName(const QString& title);

/// Return (authorSubfolder, folderName) according to the chosen catalog layout.
QPair<QString, QString> catalogDestination(const QString& title,
                                           const QString& author = {},
                                           const QString& layout = QString::fromUtf8(kCatalogAuthorFolder));

/// Human-readable Russian byte size ("Б", "КБ", "МБ", "ГБ", "ТБ", "ПБ").
QString humanSize(qint64 bytes);

/// Format inclusive numeric interval ("3" or "3–5").
QString intervalText(qint64 a, qint64 b);

/// Human-readable Russian chapter/part label for a scanned Item.
QString chapterLabel(const Item& item);

struct Slot {
    QString sid;
    QString label;
    std::vector<Item> options;
    std::optional<Item> selected;
    bool excluded = false;
    bool stale = false;
    QStringList notes;
    QString basis;

    const Item& sample() const;
    QString status() const;
};

struct Series {
    QString sid;
    QString title;
    QString author;
    std::vector<Slot> slotList;
    int total = 0;
    std::optional<JsonObject> active;
    QString category = QString::fromUtf8(kCategoryNew);
    QStringList errors;
    QStringList notes;
    QString coverage;
    bool partial = false;
    bool hidden = false;
    bool duplicate = false;

    std::vector<const Item*> selected() const;
    int pageCount() const noexcept;
    qint64 totalSize() const noexcept;

    /// Canonical plan signature matching Python Series.signature identically.
    JsonArray signature() const;
    bool changed() const;

    void assess();
};

struct PlannedPage {
    const Item* item = nullptr;
    const Page* page = nullptr;
    QString outName;
};

/// Generate output filenames (`001.png` / `0001.png` / `00001.png`) for all selected pages in a Series.
std::vector<PlannedPage> pageNames(const Series& series, int minDigits = 4);

using ItemSuggester = std::function<Item(const Item&)>;

/// Register default offline chronology suggester (used by C03 chronology module).
void setDefaultChronologySuggester(ItemSuggester suggester);

/// Group scanned items into Series/Slots applying user decisions, aliases, stories, and active builds.
std::vector<Series> groupSeries(const std::vector<Item>& items,
                                const DecisionsMap& decisions,
                                const QMap<QString, JsonObject>* active = nullptr,
                                const ItemSuggester& customSuggester = {});

/// Build a ready-to-publish Series directly from an ordered list of 1+ items.
Series customSeries(const QString& title,
                    const QString& author,
                    const std::vector<Item>& items,
                    const QString& sid = {},
                    const std::optional<JsonObject>& active = std::nullopt);

}  // namespace mma::core
