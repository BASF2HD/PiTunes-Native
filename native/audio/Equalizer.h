#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QVector>
#include <array>
#include <atomic>

namespace PiTunes {

constexpr int kEqualizerBandCount = 10;
constexpr double kEqualizerGainMin = -12.0;
constexpr double kEqualizerGainMax = 12.0;
constexpr double kEqualizerPreampMin = -12.0;
constexpr double kEqualizerPreampMax = 6.0;
constexpr double kEqualizerBandQ = 1.41;
constexpr int kEqualizerMaxCustomPresets = 50;

constexpr std::array<double, kEqualizerBandCount> kEqualizerFrequencies{
    31.0, 62.0, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0
};

struct EqualizerPreset {
    QString id;
    QString name;
    std::array<double, kEqualizerBandCount> bands{};
    double preamp = 0.0;
    bool builtIn = false;

    QJsonObject toJson() const;
};

struct EqualizerSettings {
    bool enabled = false;
    std::array<double, kEqualizerBandCount> bands{};
    double preamp = 0.0;
    QString presetId = "flat";
    QVector<EqualizerPreset> customPresets;

    static const QVector<EqualizerPreset> &builtInPresets();
    static double clampBand(double db);
    static double clampPreamp(double db);
    static QString sanitizeName(const QString &name);
    static QString formatFrequency(double hz);
    static QString formatDb(double db, bool withUnit = true);

    QVector<EqualizerPreset> allPresets() const;
    const EqualizerPreset *findPreset(const QString &id) const;
    QString matchingPresetId() const;

    void setEnabled(bool on);
    void setBand(int index, double db);
    void setPreamp(double db);
    bool applyPreset(const QString &id);
    void reset();
    bool saveCustomPreset(const QString &name, QString &outError, EqualizerPreset *outSaved = nullptr);
    bool deleteCustomPreset(const QString &id);

    QJsonObject toJson() const;
    static EqualizerSettings fromJson(const QJsonObject &obj);
    static EqualizerSettings loadFromPreferences();
    void saveToPreferences() const;
};

// Pure combined magnitude response (dB) of the 10-band filter chain at each frequency.
QVector<double> equalizerResponseDb(const std::array<double, kEqualizerBandCount> &bands,
                                    const QVector<double> &frequencies,
                                    double sampleRate = 48000.0);

// Real-time lock-free 10-band RBJ biquad graphic equalizer + preamp + transparent brick-wall limiter.
// Safe to update from UI/API thread while audio thread calls processInterleaved / processNonInterleaved.
class EqualizerProcessor {
public:
    static constexpr int kMaxChannels = 8;

    EqualizerProcessor();

    void applySettings(const EqualizerSettings &settings);
    void resetState();

    // Audio-thread processing: real-time safe (no locks, no heap allocations).
    void processInterleaved(float *samples, int frameCount, int channels, int sampleRate);
    void processNonInterleaved(float *const *channelPtrs, int frameCount, int channels, int sampleRate);

private:
    struct BiquadCoeffs {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0;
        double a1 = 0.0, a2 = 0.0;
    };
    struct BiquadState {
        double z1 = 0.0, z2 = 0.0;
    };

    void updateCoefficientsForBand(int band, double gainDb, double sampleRate);
    void configureSampleRate(int sampleRate);
    template <typename ReadSample, typename WriteSample>
    void processInternal(int frameCount, int channels, int sampleRate, ReadSample &&read, WriteSample &&write);

    // Atomic targets written by UI/API thread, read by audio thread.
    std::atomic<bool> m_targetEnabled{false};
    std::atomic<float> m_targetPreampDb{0.0f};
    std::array<std::atomic<float>, kEqualizerBandCount> m_targetBandsDb{};

    // Audio-thread-only DSP state.
    int m_sampleRate = 0;
    double m_wetMix = 0.0;
    double m_currentPreampDb = 0.0;
    double m_currentPreampGain = 1.0;
    std::array<double, kEqualizerBandCount> m_currentBandsDb{};
    std::array<double, kEqualizerBandCount> m_coeffBandsDb{};
    std::array<BiquadCoeffs, kEqualizerBandCount> m_coeffs{};
    std::array<std::array<BiquadState, kMaxChannels>, kEqualizerBandCount> m_state{};
    double m_limiterGain = 1.0;
    double m_bypassAlpha = 0.002;
    double m_paramAlpha = 0.0015;
    double m_attackAlpha = 0.007;
    double m_releaseAlpha = 0.0002;
};

} // namespace PiTunes
