#include "LibraryModel.h"
#include <QCollator>
#include <QHash>
#include <QJsonArray>
#include <QPointer>
#include <QSet>
#include <QUrlQuery>
#include <algorithm>

namespace PiTunes {
namespace {
QString normalizeQueryText(const QString &value) {
    const QString decomposed = value.normalized(QString::NormalizationForm_KD);
    QString out;
    out.reserve(decomposed.size());
    bool lastSpace = true;
    for (const QChar ch : decomposed) {
        if (ch.category() == QChar::Mark_NonSpacing || ch.category() == QChar::Mark_SpacingCombining) continue;
        if (ch.isLetterOrNumber()) {
            out.append(ch.toLower());
            lastSpace = false;
        } else if (!lastSpace) {
            out.append(QLatin1Char(' '));
            lastSpace = true;
        }
    }
    if (!out.isEmpty() && out.back() == QLatin1Char(' ')) out.chop(1);
    return out;
}

int searchEntryRank(const CoverEntry &entry, const QString &normQuery) {
    if (normQuery.isEmpty()) return 0;
    const QString title = normalizeQueryText(entry.face.title);
    if (title == normQuery) return 0;
    if (title.startsWith(normQuery)) return 1;
    if (title.contains(QLatin1Char(' ') + normQuery)) return 2;
    if (title.contains(normQuery)) return 3;
    return 4;
}
} // namespace

bool CoverEntry::matchesPlayback(const PlayerState &player) const {
    if (player.track.file.isEmpty()) return false;
    if (kind == StationCover) return player.source == "radio" && radioStreamUrl(station) == player.track.file;
    if (player.source == "radio") return false;
    return kind == TrackCover ? track.file == player.track.file : !face.id.isEmpty() && face.id == player.track.albumId;
}

LibraryModel::LibraryModel(ApiClient *api, QObject *parent) : QAbstractListModel(parent), m_api(api) {
    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &LibraryModel::loadNext);
}
int LibraryModel::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : m_rows.size(); }
QVariant LibraryModel::data(const QModelIndex &index, int role) const {
    const auto *a = album(index.row());
    if (!index.isValid() || !a) return {};
    if (role == Qt::DisplayRole) return a->title + " — " + a->artist;
    if (role == Qt::UserRole) return a->id;
    return {};
}
const CoverEntry *LibraryModel::entry(int row) const {
    return row >= 0 && row < m_rows.size() ? &m_rows[row] : nullptr;
}
const Album *LibraryModel::album(int row) const {
    const auto *rowEntry = entry(row);
    return rowEntry ? &rowEntry->face : nullptr;
}
void LibraryModel::reload(QString filter, QString sort, QString search) {
    m_kind = CoverEntry::AlbumCover;
    m_path = "/api/library/albums";
    m_filter = std::move(filter);
    m_sort = std::move(sort);
    m_search = std::move(search);
    m_groupTracksByAlbum = false;
    m_activeRadioStation = {};
    resetShelf();
}
void LibraryModel::reloadTracks(QString path, QString sort, bool groupByAlbum) {
    m_kind = CoverEntry::TrackCover;
    m_path = std::move(path);
    m_sort = std::move(sort);
    m_filter.clear();
    m_search.clear();
    m_groupTracksByAlbum = groupByAlbum;
    m_activeRadioStation = {};
    resetShelf();
}
void LibraryModel::reloadRadio(QJsonObject activeStation) {
    m_kind = CoverEntry::StationCover;
    m_path = "/api/library/radio";
    m_sort.clear();
    m_filter.clear();
    m_search.clear();
    m_groupTracksByAlbum = false;
    m_activeRadioStation = std::move(activeStation);
    resetShelf();
}
void LibraryModel::search(QString query) {
    if (query == m_search) return;
    m_search = std::move(query);
    resetShelf();
}
void LibraryModel::resetShelf() {
    ++m_generation;
    m_retry.stop(); m_retryDelayMs = 3000; m_emptyRetryMs = 2000;
    m_loading = false;
    beginResetModel(); m_rows.clear(); m_total = 0; endResetModel();
    loadNext();
}
void LibraryModel::loadNext() {
    if (m_loading || (!m_rows.isEmpty() && m_rows.size() >= m_total)) return;
    m_loading = true;
    const auto generation = m_generation;
    const bool searching = !m_search.isEmpty();
    const bool paged = !searching && (m_path == "/api/library/albums" || m_path == "/api/library/tracks");
    QUrlQuery query;
    if (paged) {
        query.addQueryItem("offset", QString::number(m_rows.size()));
        if (m_kind == CoverEntry::AlbumCover) query.addQueryItem("indexed", "1");
        query.addQueryItem("limit", "200");
        query.addQueryItem("filter", m_filter);
        query.addQueryItem("sort", m_sort);
        query.addQueryItem("q", m_search);
    } else if (searching) {
        query.addQueryItem("limit", "120");
        query.addQueryItem("q", m_search);
    }
    const auto path = searching ? QString("/api/search") : m_path;
    const auto url = query.isEmpty()
        ? path
        : path + (path.contains('?') ? "&" : "?") + query.toString(QUrl::FullyEncoded).replace('+', "%2B");
    QPointer<LibraryModel> guard(this);
    m_api->get(url, [this, guard, generation, searching, paged](QJsonObject result, QString message) {
        if (!guard || generation != m_generation) return;
        m_loading = false;
        if (!message.isEmpty()) {
            emit error(message);
            m_retry.start(m_retryDelayMs);
            m_retryDelayMs = qMin(30000, m_retryDelayMs * 2);
            return;
        }
        m_retryDelayMs = 3000;
        emit pageResponseReceived();
        QVector<CoverEntry> rows;
        if (searching || m_kind == CoverEntry::TrackCover) {
            const auto tracks = result["tracks"].toArray();
            QHash<QString, QJsonObject> byFile;
            const auto append = [&rows](const QJsonObject &json) {
                auto track = Track::fromJson(json);
                if (track.file.isEmpty()) return;
                Album face{track.file, track.title, track.artist, {}, textValue(json["artUrl"]), track.genre};
                rows.append({CoverEntry::TrackCover, face, track, {}});
            };
            if (result["playlist"].isObject()) {
                for (const auto &value : tracks) {
                    const auto track = value.toObject();
                    byFile.insert(textValue(track["file"]), track);
                }
                for (const auto &file : result["playlist"].toObject()["trackIds"].toArray())
                    if (byFile.contains(textValue(file))) append(byFile.value(textValue(file)));
            } else {
                for (const auto &track : tracks) append(track.toObject());
            }
            if (!searching && m_groupTracksByAlbum) {
                QVector<CoverEntry> grouped;
                QHash<QString, int> groupIndex;
                for (const auto &row : rows) {
                    const QString key = !row.track.albumId.isEmpty()
                        ? ("id:" + row.track.albumId)
                        : ("name:" + row.track.album + "|" + row.track.albumArtist);
                    auto it = groupIndex.find(key);
                    if (it == groupIndex.end()) {
                        Album face{
                            row.track.albumId,
                            row.track.album.isEmpty() ? row.track.title : row.track.album,
                            !row.track.albumArtist.isEmpty() ? row.track.albumArtist : row.track.artist,
                            row.track.year,
                            row.face.artUrl,
                            row.track.genre
                        };
                        groupIndex.insert(key, grouped.size());
                        grouped.append({CoverEntry::AlbumCover, face, {}, {}, {row.track}});
                    } else {
                        grouped[it.value()].groupedTracks.append(row.track);
                        if (grouped[it.value()].face.artUrl.isEmpty() && !row.face.artUrl.isEmpty())
                            grouped[it.value()].face.artUrl = row.face.artUrl;
                    }
                }
                rows = std::move(grouped);
            }
            if (!searching && !paged && !m_sort.isEmpty()) {
                QCollator collator;
                collator.setCaseSensitivity(Qt::CaseInsensitive);
                std::stable_sort(rows.begin(), rows.end(), [&](const CoverEntry &a, const CoverEntry &b) {
                    const int yearA = a.kind == CoverEntry::AlbumCover ? a.face.year.toInt() : a.track.year.toInt();
                    const int yearB = b.kind == CoverEntry::AlbumCover ? b.face.year.toInt() : b.track.year.toInt();
                    if (m_sort != "title" && yearA != yearB)
                        return m_sort == "year-asc" ? yearA < yearB : yearA > yearB;
                    return collator.compare(a.face.title, b.face.title) < 0;
                });
            }
        }
        if (searching || m_kind == CoverEntry::AlbumCover) {
            for (const auto &value : result["albums"].toArray())
                rows.append({CoverEntry::AlbumCover, Album::fromJson(value.toObject()), {}, {}, {}});
        }
        if (searching && rows.size() > 1) {
            const QString normQuery = normalizeQueryText(m_search);
            const bool preferTracks = m_kind == CoverEntry::TrackCover;
            QCollator collator;
            collator.setCaseSensitivity(Qt::CaseInsensitive);
            std::stable_sort(rows.begin(), rows.end(), [&](const CoverEntry &a, const CoverEntry &b) {
                const int rankA = searchEntryRank(a, normQuery);
                const int rankB = searchEntryRank(b, normQuery);
                if (rankA != rankB) return rankA < rankB;
                if (a.kind != b.kind) {
                    return preferTracks ? (a.kind == CoverEntry::TrackCover) : (a.kind == CoverEntry::AlbumCover);
                }
                return collator.compare(a.face.title, b.face.title) < 0;
            });
        }
        if (!searching && m_kind == CoverEntry::StationCover) {
            const auto makeStationEntry = [](const QJsonObject &station) -> CoverEntry {
                QStringList sub;
                const auto genre = textValue(station["genre"]);
                sub << (genre.isEmpty() ? QString("Internet radio") : genre);
                const auto codec = textValue(station["codec"]);
                if (!codec.isEmpty() && codec.compare("unknown", Qt::CaseInsensitive) != 0) sub << codec;
                const int bitrate = int(numberValue(station["bitrate"]));
                if (bitrate > 0) sub << QString("%1 kbps").arg(bitrate);
                Album face{textValue(station["id"]), textValue(station["name"]), sub.join(" · "), {}, radioArtworkPath(station)};
                return {CoverEntry::StationCover, face, {}, station, {}};
            };
            QSet<QString> seenUrls;
            for (const auto &value : result["stations"].toArray()) {
                const auto station = value.toObject();
                const auto stream = radioStreamUrl(station);
                if (stream.isEmpty()) continue;
                seenUrls.insert(stream);
                rows.append(makeStationEntry(station));
            }
            const auto activeUrl = radioStreamUrl(m_activeRadioStation);
            if (!activeUrl.isEmpty() && !seenUrls.contains(activeUrl)) {
                rows.prepend(makeStationEntry(m_activeRadioStation));
            }
        }
        m_total = paged ? int(numberValue(result["total"], m_rows.size() + rows.size())) : rows.size();
        if (!rows.isEmpty()) {
            beginInsertRows({}, m_rows.size(), m_rows.size() + rows.size() - 1);
            m_rows += rows;
            endInsertRows();
        } else {
            m_total = m_rows.size();
            if (m_rows.isEmpty() && m_kind == CoverEntry::AlbumCover && !searching) {
                m_retry.start(m_emptyRetryMs);
                m_emptyRetryMs = qMin(10000, m_emptyRetryMs * 2);
            }
        }
        emit pageLoaded();
    });
}
void LibraryModel::setDemo() {
    ++m_generation; m_loading = false; m_retry.stop();
    beginResetModel(); m_rows.clear();
    for (int i = 0; i < 15; ++i) m_rows.push_back({CoverEntry::AlbumCover,
        {QString::number(i + 1), i == 0 ? "Offline Sessions" : QString("PiTunes Demo %1").arg(i + 1),
        "PiTunes · demonstration", QString::number(2026 - i), {}}, {}, {}});
    m_total = m_rows.size(); endResetModel(); emit pageLoaded();
}
} // namespace PiTunes
