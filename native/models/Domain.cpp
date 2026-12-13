#include "Domain.h"
#include <QUrl>
#include <QRegularExpression>
#include <QtMath>
#include <cmath>

namespace PiTunes {
CaptionFontSizes CaptionFontSizes::autoForViewport(int width, int height, bool fullscreen) {
    const double w = qMax(240, width);
    const double h = qMax(240, height);
    const bool portrait = h > w;
    const auto clamp01 = [](double v) { return qBound(0.0, v, 1.0); };
    const CaptionFontSizes base;
    double title = base.title, artist = base.artist, album = base.album;
    if (!portrait && h <= 500.0) {
        const double t = clamp01((h - 320.0) / 180.0);
        title = 16.0 + t * 8.0;
        artist = 12.0 + t * 5.0;
        album = 11.0 + t * 5.0;
    } else if (portrait && w <= 767.0) {
        const double t = clamp01((w - 320.0) / 220.0);
        title = 20.0 + t * 8.0;
        artist = 14.0 + t * 5.0;
        album = 13.0 + t * 5.0;
    } else if (w < 1180.0 || h < 720.0) {
        const double tW = clamp01((w - 700.0) / 480.0);
        const double tH = clamp01((h - 500.0) / 220.0);
        const double t = portrait ? tW * 0.65 : qMin(tW, tH);
        title = 28.0 + t * (base.title - 28.0);
        artist = 19.0 + t * (base.artist - 19.0);
        album = 18.0 + t * (base.album - 18.0);
    } else {
        // Scale smoothly upward on large / fullscreen displays above 1180x720.
        const double tW = clamp01((w - 1180.0) / 1380.0);
        const double tH = clamp01((h - 720.0) / 720.0);
        const double t = qMin(tW, tH);
        title = base.title + t * 14.0;
        artist = base.artist + t * 9.0;
        album = base.album + t * 8.0;
    }
    const double fsScale = fullscreen && h >= 600.0 ? 1.06 : 1.0;
    return {
        qBound(minimum, qRound(title * fsScale), maximum),
        qBound(minimum, qRound(artist * fsScale), maximum),
        qBound(minimum, qRound(album * fsScale), maximum),
        true
    };
}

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
