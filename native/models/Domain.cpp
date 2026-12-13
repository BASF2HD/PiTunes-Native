#include "Domain.h"
#include <QUrl>
#include <QRegularExpression>
#include <QtMath>
#include <cmath>

namespace PiTunes {
QString radioStreamUrl(const QJsonObject &station) {
    const auto stream = textValue(station["streamUrl"]);
    return stream.isEmpty() ? textValue(station["url"]) : stream;
}

QString radioArtworkPath(const QJsonObject &station) {
    for (const auto key : {"artUrl", "favicon"}) {
        const auto logo = textValue(station[key]).trimmed();
        if (logo.isEmpty()) continue;
        if (logo.startsWith("/api/library/radio/icon?")) return logo;
        const QUrl url(logo);
        if ((url.scheme() == "https" || url.scheme() == "http") && !url.host().isEmpty() && url.userInfo().isEmpty()) {
            return "/api/library/radio/icon?wait=1&url=" + QString::fromUtf8(QUrl::toPercentEncoding(logo));
        }
    }
    return {};
}
QString textValue(const QJsonValue &v) {
    if (v.isString()) return v.toString();
    if (v.isDouble()) return QString::number(v.toDouble(), 'g', 16);
    return {};
}
double numberValue(const QJsonValue &v, double fallback) {
    bool ok = false;
    const double value = v.isDouble() ? v.toDouble() : textValue(v).toDouble(&ok);
    return (v.isDouble() || ok) && std::isfinite(value) ? value : fallback;
}
bool boolValue(const QJsonValue &v) {
    return v.isBool() ? v.toBool() : v.isDouble() ? v.toDouble() != 0
        : v.toString() == "1" || v.toString().compare("true", Qt::CaseInsensitive) == 0;
}
static QString first(const QJsonObject &o, std::initializer_list<const char *> keys) {
    for (auto key : keys) { const auto value = textValue(o.value(key)); if (!value.isEmpty()) return value; }
    return {};
}
Album Album::fromJson(const QJsonObject &o) {
    return {first(o, {"id", "albumId"}), first(o, {"title", "album"}),
        first(o, {"albumArtist", "artist"}), textValue(o["year"]), first(o, {"artUrl", "art_url"}), textValue(o["genre"])};
}
Track Track::fromJson(const QJsonObject &o) {
    return {first(o, {"file", "id"}), first(o, {"title", "Title", "Name"}),
        first(o, {"trackArtist", "artist", "Artist", "singer"}), first(o, {"album", "Album"}),
        first(o, {"albumId", "album_id"}), first(o, {"year", "Date"}),
        numberValue(o.contains("duration") ? o["duration"] : o["Time"]),
        first(o, {"trackNumber", "track", "Track"}), first(o, {"albumArtist", "AlbumArtist", "albumartist"}),
        first(o, {"singer", "Singer", "performer", "Performer"}), first(o, {"composer", "Composer"}),
        first(o, {"genre", "Genre"}), first(o, {"codec", "suffix"}),
        numberValue(o.contains("bitRate") ? o["bitRate"] : o["bitrate"])};
}
PlayerState PlayerState::fromJson(const QJsonObject &o) {
    PlayerState p;
    const auto s = o["status"].isObject() ? o["status"].toObject() : o;
    p.source = textValue(o["inputSource"]);
    p.state = textValue(s["state"]);
    p.playbackError = textValue(s["playbackError"]);
    p.track = Track::fromJson(o["song"].isObject() ? o["song"].toObject() : s["song"].toObject());
    if (p.track.bitRate <= 0.) p.track.bitRate = numberValue(s["bitrate"]);
    p.elapsed = qMax(0., numberValue(s["elapsed"]));
    p.duration = qMax(0., numberValue(s["duration"], p.track.duration));
    p.volume = qBound(-1, int(numberValue(s["volume"], -1)), 100);
    p.queueLength = qBound(0., numberValue(s["playlistlength"]), 100000.);
    p.shuffle = boolValue(s["random"]);
    p.buffering = boolValue(s["buffering"]);
    p.repeatMode = !boolValue(s["repeat"]) ? "off" : boolValue(s["single"]) ? "song" : "all";
    return p;
}
QString PlayerState::nowPlayingTitle() const {
    return (state == "play" || state == "pause") && !track.file.isEmpty() ? track.title : QString();
}
QString timeLabel(double seconds) {
    const int s = qBound(0, int(qMin(seconds, 864000.)), 864000);
    return QString::number(s / 60) + ":" + QString::number(s % 60).rightJustified(2, '0');
}
QString albumWithYear(const QString &title, const QString &year) {
    const auto album = title.trimmed();
    if (album.isEmpty()) return album;
    static const QRegularExpression packagedYear(R"(\s*(?:\(((?:18|19|20|21)\d{2})\)|\[((?:18|19|20|21)\d{2})\]|\|\s*((?:18|19|20|21)\d{2}))$)");
    const auto match = packagedYear.match(album);
    auto releaseYear = year.trimmed();
    auto name = album;
    if (match.hasMatch() && match.capturedStart() > 0) {
        name = album.left(match.capturedStart()).trimmed();
        if (releaseYear.isEmpty()) releaseYear = match.captured(match.lastCapturedIndex());
    }
    return releaseYear.isEmpty() ? name : name + " | " + releaseYear;
}
} // namespace PiTunes
