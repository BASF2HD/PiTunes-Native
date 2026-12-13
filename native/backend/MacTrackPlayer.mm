#include "MacTrackPlayer.h"

#include <QUrl>
#import <AVFoundation/AVFoundation.h>
#include <atomic>
#include <cmath>

namespace PiTunes {
struct MacTrackPlayer::Data {
    struct Events {
        std::atomic_bool ended{false};
        std::atomic_bool failed{false};
        std::atomic_bool seeking{false};
        std::atomic_bool wantPlay{false};
        std::atomic<uint64_t> seekGen{0};
        std::atomic<double> seekTarget{0.};
    };
    AVPlayer *player;
    id endObserver;
    id errorObserver;
    std::shared_ptr<Events> events = std::make_shared<Events>();
};

MacTrackPlayer::MacTrackPlayer(const QUrl &url, int volume, bool silent)
    : m_data(std::make_unique<Data>()) {
    NSURL *source = [NSURL URLWithString:[NSString stringWithUTF8String:url.toEncoded().constData()]];
    if (!source) return;
    AVPlayerItem *item = [AVPlayerItem playerItemWithURL:source];
    m_data->player = [AVPlayer playerWithPlayerItem:item];
    m_data->player.muted = silent;
    setVolume(volume);
    item.preferredForwardBufferDuration = 1.;

    const auto events = m_data->events;
    auto *center = NSNotificationCenter.defaultCenter;
    m_data->endObserver = [center addObserverForName:AVPlayerItemDidPlayToEndTimeNotification
        object:item queue:nil usingBlock:^(NSNotification *) { events->ended.store(true); }];
    m_data->errorObserver = [center addObserverForName:AVPlayerItemFailedToPlayToEndTimeNotification
        object:item queue:nil usingBlock:^(NSNotification *) { events->failed.store(true); }];
}

MacTrackPlayer::~MacTrackPlayer() {
    ++m_data->events->seekGen;
    m_data->events->wantPlay.store(false);
    m_data->events->seeking.store(false);
    auto *center = NSNotificationCenter.defaultCenter;
    if (m_data->endObserver) [center removeObserver:m_data->endObserver];
    if (m_data->errorObserver) [center removeObserver:m_data->errorObserver];
    [m_data->player pause];
    [m_data->player replaceCurrentItemWithPlayerItem:nil];
}

void MacTrackPlayer::play() {
    m_data->events->wantPlay.store(true);
    [m_data->player playImmediatelyAtRate:1.f];
}

void MacTrackPlayer::pause() {
    m_data->events->wantPlay.store(false);
    [m_data->player pause];
}

void MacTrackPlayer::seek(double seconds) {
    const auto events = m_data->events;
    const uint64_t gen = ++events->seekGen;
    events->ended.store(false);
    events->seekTarget.store(seconds);
    events->seeking.store(true);
    AVPlayer *player = m_data->player;
    const CMTime target = CMTimeMakeWithSeconds(seconds, 1000);
    const CMTime tolBefore = CMTimeMakeWithSeconds(0.05, 1000);
    const CMTime tolAfter = CMTimeMakeWithSeconds(0.25, 1000);
    [player seekToTime:target toleranceBefore:tolBefore toleranceAfter:tolAfter
        completionHandler:^(BOOL finished) {
            if (events->seekGen.load() != gen) return;
            events->seeking.store(false);
            if (finished && events->wantPlay.load()) {
                [player playImmediatelyAtRate:1.f];
            }
        }];
}

void MacTrackPlayer::setVolume(int volume) {
    m_data->player.volume = volume / 100.f;
}

bool MacTrackPlayer::failed() const {
    auto *player = m_data->player;
    return !player || m_data->events->failed.load() || player.status == AVPlayerStatusFailed ||
        player.currentItem.status == AVPlayerItemStatusFailed;
}

MacTrackPlayer::State MacTrackPlayer::state() const {
    const auto finiteTime = [](CMTime time) {
        const double seconds = CMTimeGetSeconds(time);
        return std::isfinite(seconds) && seconds >= 0 ? seconds : 0.;
    };
    auto *player = m_data->player;
    if (!player) return {0, 0, false, false, true};
    const double elapsed = m_data->events->seeking.load()
        ? m_data->events->seekTarget.load() : finiteTime(player.currentTime);
    return {elapsed, finiteTime(player.currentItem.duration),
        player.timeControlStatus != AVPlayerTimeControlStatusPlaying, m_data->events->ended.load(), failed()};
}
}
