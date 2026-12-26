#include "MacTrackPlayer.h"
#include "audio/Equalizer.h"

#include <QUrl>
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <MediaToolbox/MediaToolbox.h>
#include <atomic>
#include <cmath>

namespace {
struct EqTapContext {
    std::shared_ptr<PiTunes::EqualizerProcessor> eq;
    int sampleRate = 44100;
    bool interleaved = false;
};

void eqTapInit(MTAudioProcessingTapRef, void *clientInfo, void **tapStorageOut) {
    *tapStorageOut = clientInfo;
}

void eqTapFinalize(MTAudioProcessingTapRef tap) {
    delete static_cast<EqTapContext *>(MTAudioProcessingTapGetStorage(tap));
}

void eqTapPrepare(MTAudioProcessingTapRef tap, CMItemCount, const AudioStreamBasicDescription *processingFormat) {
    auto *ctx = static_cast<EqTapContext *>(MTAudioProcessingTapGetStorage(tap));
    if (!ctx || !processingFormat) return;
    if (processingFormat->mSampleRate > 0.0) {
        ctx->sampleRate = int(std::lround(processingFormat->mSampleRate));
    }
    ctx->interleaved = (processingFormat->mFormatFlags & kAudioFormatFlagIsNonInterleaved) == 0;
}

void eqTapUnprepare(MTAudioProcessingTapRef) {}

void eqTapProcess(MTAudioProcessingTapRef tap, CMItemCount numberFrames, MTAudioProcessingTapFlags,
                  AudioBufferList *bufferListInOut, CMItemCount *numberFramesOut, MTAudioProcessingTapFlags *flagsOut) {
    CMItemCount frames = 0;
    MTAudioProcessingTapFlags flags = 0;
    const OSStatus status = MTAudioProcessingTapGetSourceAudio(tap, numberFrames, bufferListInOut, &flags, nullptr, &frames);
    if (status != noErr || frames <= 0) {
        if (numberFramesOut) *numberFramesOut = frames;
        if (flagsOut) *flagsOut = flags;
        return;
    }
    auto *ctx = static_cast<EqTapContext *>(MTAudioProcessingTapGetStorage(tap));
    if (ctx && ctx->eq && bufferListInOut && bufferListInOut->mNumberBuffers > 0) {
        if (ctx->interleaved && bufferListInOut->mNumberBuffers == 1) {
            auto &buf = bufferListInOut->mBuffers[0];
            if (buf.mData && buf.mNumberChannels > 0) {
                ctx->eq->processInterleaved(static_cast<float *>(buf.mData), int(frames),
                                            int(buf.mNumberChannels), ctx->sampleRate);
            }
        } else {
            float *ptrs[PiTunes::EqualizerProcessor::kMaxChannels]{};
            int ch = 0;
            for (UInt32 i = 0; i < bufferListInOut->mNumberBuffers && ch < PiTunes::EqualizerProcessor::kMaxChannels; ++i) {
                auto &buf = bufferListInOut->mBuffers[i];
                if (buf.mData && buf.mNumberChannels == 1) {
                    ptrs[ch++] = static_cast<float *>(buf.mData);
                }
            }
            if (ch > 0) {
                ctx->eq->processNonInterleaved(ptrs, int(frames), ch, ctx->sampleRate);
            }
        }
    }
    if (numberFramesOut) *numberFramesOut = frames;
    if (flagsOut) *flagsOut = flags;
}

void attachEqualizerMix(AVPlayerItem *item, const std::shared_ptr<PiTunes::EqualizerProcessor> &eq) {
    if (!item || !eq || item.audioMix != nil) return;
    AVAssetTrack *audioTrack = nil;
    for (AVPlayerItemTrack *itemTrack in item.tracks) {
        if ([itemTrack.assetTrack.mediaType isEqualToString:AVMediaTypeAudio]) {
            audioTrack = itemTrack.assetTrack;
            break;
        }
    }
    if (!audioTrack) return;

    auto *ctx = new EqTapContext{eq, 44100, false};
    MTAudioProcessingTapCallbacks callbacks{};
    callbacks.version = kMTAudioProcessingTapCallbacksVersion_0;
    callbacks.clientInfo = ctx;
    callbacks.init = eqTapInit;
    callbacks.finalize = eqTapFinalize;
    callbacks.prepare = eqTapPrepare;
    callbacks.unprepare = eqTapUnprepare;
    callbacks.process = eqTapProcess;

    MTAudioProcessingTapRef tap = nullptr;
    const OSStatus err = MTAudioProcessingTapCreate(kCFAllocatorDefault, &callbacks,
                                                    kMTAudioProcessingTapCreationFlag_PostEffects, &tap);
    if (err != noErr || !tap) {
        delete ctx;
        return;
    }

    AVMutableAudioMixInputParameters *params = [AVMutableAudioMixInputParameters audioMixInputParametersWithTrack:audioTrack];
    params.audioTapProcessor = tap;
    CFRelease(tap);

    AVMutableAudioMix *mix = [AVMutableAudioMix audioMix];
    mix.inputParameters = @[params];
    item.audioMix = mix;
}
} // namespace

static void *kPiTunesItemStatusContext = &kPiTunesItemStatusContext;

@interface PiTunesEqStatusObserver : NSObject {
@public
    std::shared_ptr<PiTunes::EqualizerProcessor> eq;
    __weak AVPlayerItem *observedItem;
    bool attached;
}
@end

@implementation PiTunesEqStatusObserver
- (void)observeValueForKeyPath:(NSString *)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id> *)change
                       context:(void *)context {
    if (context != kPiTunesItemStatusContext) {
        [super observeValueForKeyPath:keyPath ofObject:object change:change context:context];
        return;
    }
    if (attached) return;
    AVPlayerItem *item = observedItem;
    if (!item || item.status != AVPlayerItemStatusReadyToPlay) return;
    attached = true;
    auto eqCopy = eq;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (item.status == AVPlayerItemStatusReadyToPlay) {
            attachEqualizerMix(item, eqCopy);
        }
    });
}
@end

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
    AVPlayerItem *item;
    PiTunesEqStatusObserver *statusObserver;
    id endObserver;
    id errorObserver;
    std::shared_ptr<Events> events = std::make_shared<Events>();
};

MacTrackPlayer::MacTrackPlayer(const QUrl &url, int volume, bool silent,
                               std::shared_ptr<EqualizerProcessor> equalizer)
    : m_data(std::make_unique<Data>()) {
    NSURL *source = [NSURL URLWithString:[NSString stringWithUTF8String:url.toEncoded().constData()]];
    if (!source) return;
    AVPlayerItem *item = [AVPlayerItem playerItemWithURL:source];
    m_data->item = item;
    m_data->player = [AVPlayer playerWithPlayerItem:item];
    m_data->player.muted = silent;
    setVolume(volume);
    item.preferredForwardBufferDuration = 1.;

    if (equalizer) {
        PiTunesEqStatusObserver *observer = [[PiTunesEqStatusObserver alloc] init];
        observer->eq = std::move(equalizer);
        observer->observedItem = item;
        observer->attached = false;
        m_data->statusObserver = observer;
        [item addObserver:observer forKeyPath:@"status" options:NSKeyValueObservingOptionNew context:kPiTunesItemStatusContext];
    }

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
    if (m_data->item && m_data->statusObserver) {
        [m_data->item removeObserver:m_data->statusObserver forKeyPath:@"status" context:kPiTunesItemStatusContext];
        m_data->statusObserver->observedItem = nil;
        m_data->statusObserver->eq.reset();
        m_data->statusObserver = nil;
    }
    auto *center = NSNotificationCenter.defaultCenter;
    if (m_data->endObserver) [center removeObserver:m_data->endObserver];
    if (m_data->errorObserver) [center removeObserver:m_data->errorObserver];
    [m_data->player pause];
    [m_data->player replaceCurrentItemWithPlayerItem:nil];
    m_data->item = nil;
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
