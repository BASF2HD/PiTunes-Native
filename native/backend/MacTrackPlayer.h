#pragma once

#include <memory>

class QUrl;

namespace PiTunes {
class EqualizerProcessor;

class MacTrackPlayer {
public:
    struct State {
        double elapsed;
        double duration;
        bool waiting;
        bool ended;
        bool failed;
    };

    MacTrackPlayer(const QUrl &url, int volume, bool silent,
                   std::shared_ptr<EqualizerProcessor> equalizer = nullptr);
    ~MacTrackPlayer();

    void play();
    void pause();
    void seek(double seconds);
    void setVolume(int volume);
    bool failed() const;
    State state() const;

private:
    struct Data;
    std::unique_ptr<Data> m_data;
};
}
