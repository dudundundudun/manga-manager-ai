#include "core/chronology.hpp"

#include "core/parser.hpp"

#include <QHash>
#include <QPair>

namespace mma::core {

namespace {

struct IndexHit {
    const ReadingList* list = nullptr;
    int position = 0;
    QString date;
};

const QHash<QPair<QString, QString>, IndexHit>& chronologyIndex() {
    static const QHash<QPair<QString, QString>, IndexHit> index = []() {
        QHash<QPair<QString, QString>, IndexHit> map;
        for (const ReadingList& list : builtinReadingLists()) {
            QStringList allAuthors;
            allAuthors.append(list.author);
            allAuthors.append(list.aliases);
            for (const QString& author : allAuthors) {
                const QString ca = canonicalChronologyKey(author);
                for (std::size_t idx = 0; idx < list.releases.size(); ++idx) {
                    const ChronologyRelease& rel = list.releases[idx];
                    for (const QString& title : rel.titles) {
                        map.insert({ca, canonicalChronologyKey(title)},
                                   IndexHit{&list, static_cast<int>(idx + 1), rel.date});
                    }
                }
            }
        }
        return map;
    }();
    return index;
}

}  // namespace

QString canonicalChronologyKey(const QString& text) {
    return canonicalTitle(text);
}

const std::vector<ReadingList>& builtinReadingLists() {
    static const std::vector<ReadingList> lists = []() {
        const QString prefix = QStringLiteral("H na Fuushuu ga Aru ");
        ReadingList r;
        r.name = prefix.trimmed();
        r.author = QStringLiteral("Shin Hijiridou Honpo (Hijiri Tsukasa)");
        r.aliases = {
            QStringLiteral("True Seido☆Honpo (Sei☆Shi)"),
            QStringLiteral("真・聖堂☆本舗 (聖☆司)"),
        };
        r.source = QStringLiteral("https://doujinlabo.jp/circle/75006");
        r.releases = {
            {QStringLiteral("2024-01-10"),
             {prefix + QStringLiteral("Gibo no Inaka de, Shotaimen no Juumai to H Suru Hanashi"),
              QStringLiteral("The story of having sex with a cousin whom she has never met before in her "
                             "mother-in-law's countryside where there is an H custom")}},
            {QStringLiteral("2024-09-18"),
             {prefix + QStringLiteral("Inaka de, Itoko to Gishi to Issho ni Ofuro ni Hairu Hanashi In"),
              prefix + QStringLiteral("Inaka de, Itoko to Gishi to Issho ni Ofuro ni Hairu Hanashi")}},
            {QStringLiteral("2025-01-22"),
             {prefix + QStringLiteral("Inaka no Shinseki ga, Zenin Sukebe Sugiru Hanashi")}},
            {QStringLiteral("2025-06-30"),
             {prefix + QStringLiteral("Wagaya no, Ero Sugiru Nichijou"),
              prefix + QStringLiteral("Wagaya no, Ero Sugiru Nichijou The perverted daily life in our "
                                      "household, which is full of naughty customs")}},
            {QStringLiteral("2025-10-21"),
             {prefix + QStringLiteral("Inaka no Shinseki ga, Zenin Sukebe Sugiru Hanashi 2")}},
            {QStringLiteral("2026-03-27"),
             {prefix + QStringLiteral("Inaka Kara Kita Watashi Wa, Tokai no Hō ga da to Omotta")}},
        };
        return std::vector<ReadingList>{std::move(r)};
    }();
    return lists;
}

Item suggestChronology(const Item& item) {
    if (!item.marker.isEmpty() || !item.number.isEmpty() || !item.volume.isEmpty()) {
        return item;
    }
    const auto it = chronologyIndex().constFind(
        {canonicalChronologyKey(item.author), canonicalChronologyKey(item.title)});
    if (it == chronologyIndex().constEnd()) {
        return item;
    }
    Item out = item;
    out.author = it->list->author;
    out.title = it->list->name;
    out.number = QString::number(it->position);
    out.warnings.append(QStringLiteral("Цифровой выпуск • %1").arg(it->date));
    out.releaseSource = it->list->source;
    return out;
}

}  // namespace mma::core
