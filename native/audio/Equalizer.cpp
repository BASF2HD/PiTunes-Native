#include "audio/Equalizer.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSettings>
#include <algorithm>
#include <cmath>

namespace PiTunes {
namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kSqrt2 = 1.41421356237309504880;
constexpr double kRampSeconds = 0.015;
constexpr double kBypassSeconds = 0.012;
constexpr double kLimiterAttackSeconds = 0.003;
constexpr double kLimiterReleaseSeconds = 0.100;
constexpr const char *kSettingsKey = "native/equalizerState";

double roundHalf(double v) {
    return std::round(v * 2.0) / 2.0;
}

double dbToLinear(double db) {
    return std::pow(10.0, db / 20.0);
}

enum class BandFilterType { LowShelf, Peaking, HighShelf };

BandFilterType bandFilterType(int index) {
    if (index == 0) return BandFilterType::LowShelf;
    if (index == kEqualizerBandCount - 1) return BandFilterType::HighShelf;
    return BandFilterType::Peaking;
}

struct RawBiquad {
    double b0, b1, b2, a0, a1, a2;
};

RawBiquad computeRbj(BandFilterType type, double frequency, double gainDb, double q, double sampleRate) {
    const double sr = std::max(8000.0, sampleRate);
    const double f = std::clamp(frequency, 10.0, sr * 0.45);
    const double A = std::pow(10.0, gainDb / 40.0);
    const double w0 = 2.0 * kPi * f / sr;
    const double cosW0 = std::cos(w0);
    const double sinW0 = std::sin(w0);

    if (type == BandFilterType::Peaking) {
        const double alpha = sinW0 / (2.0 * q);
        return {
            1.0 + alpha * A, -2.0 * cosW0, 1.0 - alpha * A,
            1.0 + alpha / A, -2.0 * cosW0, 1.0 - alpha / A
        };
    }
    const double alpha = sinW0 * 0.5 * kSqrt2;
    const double k = 2.0 * std::sqrt(A) * alpha;
    if (type == BandFilterType::LowShelf) {
        return {
            A * ((A + 1.0) - (A - 1.0) * cosW0 + k),
            2.0 * A * ((A - 1.0) - (A + 1.0) * cosW0),
            A * ((A + 1.0) - (A - 1.0) * cosW0 - k),
            (A + 1.0) + (A - 1.0) * cosW0 + k,
            -2.0 * ((A - 1.0) + (A + 1.0) * cosW0),
            (A + 1.0) + (A - 1.0) * cosW0 - k
        };
    }
    return {
        A * ((A + 1.0) + (A - 1.0) * cosW0 + k),
        -2.0 * A * ((A - 1.0) + (A + 1.0) * cosW0),
        A * ((A + 1.0) + (A - 1.0) * cosW0 - k),
        (A + 1.0) - (A - 1.0) * cosW0 + k,
        2.0 * ((A - 1.0) - (A + 1.0) * cosW0),
        (A + 1.0) - (A - 1.0) * cosW0 - k
    };
}

double biquadMagnitude(const RawBiquad &c, double w) {
    const double c1 = std::cos(w), s1 = std::sin(w);
    const double c2 = std::cos(2.0 * w), s2 = std::sin(2.0 * w);
    const double nr = c.b0 + c.b1 * c1 + c.b2 * c2;
    const double ni = -(c.b1 * s1 + c.b2 * s2);
    const double dr = c.a0 + c.a1 * c1 + c.a2 * c2;
    const double di = -(c.a1 * s1 + c.a2 * s2);
    return std::sqrt((nr * nr + ni * ni) / std::max(1e-30, dr * dr + di * di));
}

bool parseBandsArray(const QJsonArray &arr, std::array<double, kEqualizerBandCount> &out) {
    if (arr.size() != kEqualizerBandCount) return false;
    for (int i = 0; i < kEqualizerBandCount; ++i) {
        out[i] = EqualizerSettings::clampBand(arr.at(i).toDouble(0.0));
    }
    return true;
}
} // namespace

QJsonObject EqualizerPreset::toJson() const {
    QJsonArray arr;
    for (double g : bands) arr.append(g);
    return {
        {"id", id},
        {"name", name},
        {"bands", arr},
        {"preamp", preamp},
        {"builtIn", builtIn}
    };
}

const QVector<EqualizerPreset> &EqualizerSettings::builtInPresets() {
    static const QVector<EqualizerPreset> presets{
        {"flat", "Flat", {0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, 0.0, true},
        {"bass-boost", "Bass Boost", {6, 5.5, 4.5, 3, 1, 0, 0, 0, 0, 0}, 0.0, true},
        {"treble-boost", "Treble Boost", {0, 0, 0, 0, 0, 1, 2.5, 4, 5, 6}, 0.0, true},
        {"vocal", "Vocal", {-2, -2, -1, 0, 2, 3.5, 3.5, 2, 0, -1}, 0.0, true},
        {"rock", "Rock", {5, 4, 3, 1, -1, -1, 1, 3, 4, 4.5}, 0.0, true},
        {"electronic", "Electronic", {5, 4.5, 1.5, 0, -2, 1.5, 1, 1.5, 4, 5}, 0.0, true},
        {"classical", "Classical", {4, 3, 2.5, 2, -1, -1, 0, 2, 3, 3.5}, 0.0, true},
    };
    return presets;
}

double EqualizerSettings::clampBand(double db) {
    if (!std::isfinite(db)) return 0.0;
    return roundHalf(std::clamp(db, kEqualizerGainMin, kEqualizerGainMax));
}

double EqualizerSettings::clampPreamp(double db) {
    if (!std::isfinite(db)) return 0.0;
    return roundHalf(std::clamp(db, kEqualizerPreampMin, kEqualizerPreampMax));
}

QString EqualizerSettings::sanitizeName(const QString &name) {
    QString out;
    out.reserve(name.size());
    for (const QChar ch : name) {
        if (ch.unicode() >= 0x20) out.append(ch);
    }
    return out.trimmed().left(40);
}

QString EqualizerSettings::formatFrequency(double hz) {
    if (hz >= 1000.0) return QString("%1k").arg(int(std::round(hz / 1000.0)));
    return QString::number(int(std::round(hz)));
}

QString EqualizerSettings::formatDb(double db, bool withUnit) {
    const double rounded = roundHalf(db);
    const bool hasHalf = std::abs(std::fmod(rounded, 1.0)) > 0.01;
    QString text = QString("%1%2").arg(rounded > 0.0 ? "+" : "",
                                       QString::number(rounded, 'f', hasHalf ? 1 : 0));
    if (withUnit) text += " dB";
    return text;
}

QVector<EqualizerPreset> EqualizerSettings::allPresets() const {
    QVector<EqualizerPreset> all = builtInPresets();
    for (const auto &p : customPresets) all.append(p);
    return all;
}

const EqualizerPreset *EqualizerSettings::findPreset(const QString &id) const {
    for (const auto &p : builtInPresets()) {
        if (p.id == id) return &p;
    }
    for (const auto &p : customPresets) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

QString EqualizerSettings::matchingPresetId() const {
    const auto *current = findPreset(presetId);
    if (current && std::abs(current->preamp - preamp) < 1e-6) {
        bool allMatch = true;
        for (int i = 0; i < kEqualizerBandCount; ++i) {
            if (std::abs(current->bands[i] - bands[i]) > 1e-6) {
                allMatch = false;
                break;
            }
        }
        if (allMatch) return current->id;
    }
    return {};
}

void EqualizerSettings::setEnabled(bool on) {
    enabled = on;
}

void EqualizerSettings::setBand(int index, double db) {
    if (index < 0 || index >= kEqualizerBandCount) return;
    bands[index] = clampBand(db);
    presetId = matchingPresetId();
}

void EqualizerSettings::setPreamp(double db) {
    preamp = clampPreamp(db);
    presetId = matchingPresetId();
}

bool EqualizerSettings::applyPreset(const QString &id) {
    const auto *preset = findPreset(id);
    if (!preset) return false;
    bands = preset->bands;
    preamp = preset->preamp;
    presetId = preset->id;
    return true;
}

void EqualizerSettings::reset() {
    applyPreset("flat");
}

bool EqualizerSettings::saveCustomPreset(const QString &name, QString &outError, EqualizerPreset *outSaved) {
    const QString clean = sanitizeName(name);
    if (clean.isEmpty()) {
        outError = "Enter a preset name.";
        return false;
    }
    for (const auto &builtIn : builtInPresets()) {
        if (builtIn.name.compare(clean, Qt::CaseInsensitive) == 0) {
            outError = "That name is used by a built-in preset.";
            return false;
        }
    }
    for (auto &existing : customPresets) {
        if (existing.name.compare(clean, Qt::CaseInsensitive) == 0) {
            existing.name = clean;
            existing.bands = bands;
            existing.preamp = preamp;
            presetId = existing.id;
            if (outSaved) *outSaved = existing;
            outError.clear();
            return true;
        }
    }
    if (customPresets.size() >= kEqualizerMaxCustomPresets) {
        outError = "Delete a custom preset before saving another.";
        return false;
    }
    const QString stamp = QString::number(QDateTime::currentMSecsSinceEpoch(), 36);
    const QString rand = QString::number(QRandomGenerator::global()->bounded(0x100000), 36);
    EqualizerPreset created;
    created.id = QString("custom-%1-%2").arg(stamp, rand).left(47);
    created.name = clean;
    created.bands = bands;
    created.preamp = preamp;
    created.builtIn = false;
    customPresets.append(created);
    presetId = created.id;
    if (outSaved) *outSaved = created;
    outError.clear();
    return true;
}

bool EqualizerSettings::deleteCustomPreset(const QString &id) {
    for (int i = 0; i < customPresets.size(); ++i) {
        if (customPresets[i].id == id) {
            customPresets.removeAt(i);
            if (presetId == id) presetId.clear();
            return true;
        }
    }
    return false;
}

QJsonObject EqualizerSettings::toJson() const {
    QJsonArray bandArr;
    for (double g : bands) bandArr.append(g);
    QJsonArray customArr;
    for (const auto &p : customPresets) customArr.append(p.toJson());
    QJsonArray builtInArr;
    for (const auto &p : builtInPresets()) builtInArr.append(p.toJson());
    QJsonArray freqArr;
    for (double f : kEqualizerFrequencies) freqArr.append(f);
    return {
        {"enabled", enabled},
        {"bands", bandArr},
        {"preamp", preamp},
        {"presetId", presetId},
        {"custom", customArr},
        {"builtIn", builtInArr},
        {"frequencies", freqArr}
    };
}

EqualizerSettings EqualizerSettings::fromJson(const QJsonObject &obj) {
    EqualizerSettings s;
    s.enabled = obj.value("enabled").toBool(false);
    std::array<double, kEqualizerBandCount> parsedBands{};
    if (parseBandsArray(obj.value("bands").toArray(), parsedBands)) s.bands = parsedBands;
    s.preamp = clampPreamp(obj.value("preamp").toDouble(0.0));

    static const QRegularExpression idPattern("^custom-[a-z0-9-]{1,40}$");
    const auto customArr = obj.value("custom").toArray();
    for (const auto &v : customArr) {
        if (s.customPresets.size() >= kEqualizerMaxCustomPresets) break;
        const auto po = v.toObject();
        const QString id = po.value("id").toString();
        const QString name = sanitizeName(po.value("name").toString());
        std::array<double, kEqualizerBandCount> pBands{};
        if (!idPattern.match(id).hasMatch() || name.isEmpty() || !parseBandsArray(po.value("bands").toArray(), pBands))
            continue;
        s.customPresets.append({id, name, pBands, clampPreamp(po.value("preamp").toDouble(0.0)), false});
    }

    const QString pid = obj.contains("presetId") ? obj.value("presetId").toString() : QString("flat");
    s.presetId = (pid.isEmpty() || s.findPreset(pid) != nullptr) ? pid : QString();
    return s;
}

EqualizerSettings EqualizerSettings::loadFromPreferences() {
    QSettings preferences;
    const QByteArray raw = preferences.value(kSettingsKey).toByteArray();
    if (raw.isEmpty()) return {};
    const auto doc = QJsonDocument::fromJson(raw);
    if (!doc.isObject()) return {};
    return fromJson(doc.object());
}

void EqualizerSettings::saveToPreferences() const {
    QSettings preferences;
    preferences.setValue(kSettingsKey, QJsonDocument(toJson()).toJson(QJsonDocument::Compact));
}

QVector<double> equalizerResponseDb(const std::array<double, kEqualizerBandCount> &bands,
                                    const QVector<double> &frequencies,
                                    double sampleRate) {
    std::array<RawBiquad, kEqualizerBandCount> filters{};
    for (int i = 0; i < kEqualizerBandCount; ++i) {
        filters[i] = computeRbj(bandFilterType(i), kEqualizerFrequencies[i], bands[i], kEqualizerBandQ, sampleRate);
    }
    QVector<double> result;
    result.reserve(frequencies.size());
    for (double f : frequencies) {
        const double w = 2.0 * kPi * f / std::max(8000.0, sampleRate);
        double gain = 1.0;
        for (const auto &c : filters) gain *= biquadMagnitude(c, w);
        result.append(20.0 * std::log10(std::max(1e-12, gain)));
    }
    return result;
}

EqualizerProcessor::EqualizerProcessor() {
    for (auto &b : m_targetBandsDb) b.store(0.0f, std::memory_order_relaxed);
    m_currentBandsDb.fill(0.0);
    m_coeffBandsDb.fill(0.0);
    configureSampleRate(48000);
}

void EqualizerProcessor::applySettings(const EqualizerSettings &settings) {
    for (int i = 0; i < kEqualizerBandCount; ++i) {
        m_targetBandsDb[i].store(float(settings.bands[i]), std::memory_order_relaxed);
    }
    m_targetPreampDb.store(float(settings.preamp), std::memory_order_relaxed);
    m_targetEnabled.store(settings.enabled, std::memory_order_release);
}

void EqualizerProcessor::resetState() {
    for (auto &band : m_state) {
        for (auto &ch : band) {
            ch.z1 = 0.0;
            ch.z2 = 0.0;
        }
    }
    m_limiterGain = 1.0;
}

void EqualizerProcessor::updateCoefficientsForBand(int band, double gainDb, double sampleRate) {
    const auto raw = computeRbj(bandFilterType(band), kEqualizerFrequencies[band], gainDb, kEqualizerBandQ, sampleRate);
    const double invA0 = 1.0 / raw.a0;
    m_coeffs[band] = {raw.b0 * invA0, raw.b1 * invA0, raw.b2 * invA0, raw.a1 * invA0, raw.a2 * invA0};
    m_coeffBandsDb[band] = gainDb;
}

void EqualizerProcessor::configureSampleRate(int sampleRate) {
    const int sr = std::max(8000, sampleRate);
    if (m_sampleRate == sr) return;
    m_sampleRate = sr;
    m_bypassAlpha = 1.0 - std::exp(-1.0 / (kBypassSeconds * sr));
    m_paramAlpha = 1.0 - std::exp(-1.0 / (kRampSeconds * sr));
    m_attackAlpha = 1.0 - std::exp(-1.0 / (kLimiterAttackSeconds * sr));
    m_releaseAlpha = 1.0 - std::exp(-1.0 / (kLimiterReleaseSeconds * sr));
    resetState();
    for (int i = 0; i < kEqualizerBandCount; ++i) {
        updateCoefficientsForBand(i, m_currentBandsDb[i], double(sr));
    }
}

template <typename ReadSample, typename WriteSample>
void EqualizerProcessor::processInternal(int frameCount, int channels, int sampleRate,
                                         ReadSample &&read, WriteSample &&write) {
    if (frameCount <= 0 || channels <= 0) return;
    const int chCount = std::min(channels, kMaxChannels);
    configureSampleRate(sampleRate);

    const bool enabled = m_targetEnabled.load(std::memory_order_acquire);
    // Bit-accurate O(1) bypass when disabled and fully faded to dry.
    if (!enabled && m_wetMix <= 1e-6) {
        m_wetMix = 0.0;
        m_limiterGain = 1.0;
        return;
    }

    const double targetWet = enabled ? 1.0 : 0.0;
    const double targetPreamp = double(m_targetPreampDb.load(std::memory_order_relaxed));
    std::array<double, kEqualizerBandCount> targetBands{};
    for (int i = 0; i < kEqualizerBandCount; ++i) {
        targetBands[i] = double(m_targetBandsDb[i].load(std::memory_order_relaxed));
    }

    // Update coefficients in small sub-blocks (32 frames ≈ 0.67 ms at 48 kHz) for smooth zero-zipper sweeps.
    constexpr int kSubBlock = 32;
    const double blockParamAlpha = 1.0 - std::pow(1.0 - m_paramAlpha, double(kSubBlock));

    for (int offset = 0; offset < frameCount; offset += kSubBlock) {
        const int blockFrames = std::min(kSubBlock, frameCount - offset);
        const double alpha = (blockFrames == kSubBlock)
            ? blockParamAlpha
            : (1.0 - std::pow(1.0 - m_paramAlpha, double(blockFrames)));

        if (std::abs(targetPreamp - m_currentPreampDb) > 1e-4) {
            m_currentPreampDb += (targetPreamp - m_currentPreampDb) * alpha;
            m_currentPreampGain = dbToLinear(m_currentPreampDb);
        } else if (m_currentPreampDb != targetPreamp) {
            m_currentPreampDb = targetPreamp;
            m_currentPreampGain = dbToLinear(m_currentPreampDb);
        }

        for (int b = 0; b < kEqualizerBandCount; ++b) {
            if (std::abs(targetBands[b] - m_currentBandsDb[b]) > 1e-4) {
                m_currentBandsDb[b] += (targetBands[b] - m_currentBandsDb[b]) * alpha;
            } else {
                m_currentBandsDb[b] = targetBands[b];
            }
            if (std::abs(m_currentBandsDb[b] - m_coeffBandsDb[b]) > 0.005) {
                updateCoefficientsForBand(b, m_currentBandsDb[b], double(m_sampleRate));
            }
        }

        for (int f = 0; f < blockFrames; ++f) {
            const int frame = offset + f;
            m_wetMix += (targetWet - m_wetMix) * m_bypassAlpha;
            if (!enabled && m_wetMix < 1e-6) m_wetMix = 0.0;
            else if (enabled && m_wetMix > 1.0 - 1e-6) m_wetMix = 1.0;

            std::array<double, kMaxChannels> drySamples{};
            std::array<double, kMaxChannels> wetSamples{};
            double peak = 0.0;

            for (int c = 0; c < chCount; ++c) {
                const double dry = double(read(frame, c));
                drySamples[c] = dry;
                double x = dry * m_currentPreampGain;
                for (int b = 0; b < kEqualizerBandCount; ++b) {
                    const auto &k = m_coeffs[b];
                    auto &st = m_state[b][c];
                    const double y = k.b0 * x + st.z1;
                    st.z1 = k.b1 * x - k.a1 * y + st.z2;
                    st.z2 = k.b2 * x - k.a2 * y;
                    x = y;
                }
                wetSamples[c] = x;
                const double mag = std::abs(x);
                if (mag > peak) peak = mag;
            }

            // Transparent brick-wall limiter: 1.0 gain below 0 dBFS, linked stereo reduction above 0 dBFS.
            const double desiredGain = peak > 1.0 ? (1.0 / peak) : 1.0;
            if (desiredGain < m_limiterGain) {
                m_limiterGain += (desiredGain - m_limiterGain) * m_attackAlpha;
            } else {
                m_limiterGain += (desiredGain - m_limiterGain) * m_releaseAlpha;
                if (m_limiterGain > 1.0 - 1e-6 && desiredGain == 1.0) m_limiterGain = 1.0;
            }
            // Instantaneous peak guard guarantees output stays within [-1, 1] even during attack transient.
            const double effectiveLimiter = std::min(m_limiterGain, desiredGain);

            const double wet = m_wetMix;
            const double dryMix = 1.0 - wet;
            for (int c = 0; c < chCount; ++c) {
                const double limited = wetSamples[c] * effectiveLimiter;
                const double out = drySamples[c] * dryMix + limited * wet;
                write(frame, c, float(std::clamp(out, -1.0, 1.0)));
            }
        }

        // Flush denormals once per sub-block so low-power CPUs (e.g. Intel Atom) stay fast.
        for (int b = 0; b < kEqualizerBandCount; ++b) {
            for (int c = 0; c < chCount; ++c) {
                auto &st = m_state[b][c];
                if (std::abs(st.z1) < 1e-24) st.z1 = 0.0;
                if (std::abs(st.z2) < 1e-24) st.z2 = 0.0;
            }
        }
    }
}

void EqualizerProcessor::processInterleaved(float *samples, int frameCount, int channels, int sampleRate) {
    if (!samples) return;
    processInternal(
        frameCount, channels, sampleRate,
        [samples, channels](int frame, int ch) { return samples[frame * channels + ch]; },
        [samples, channels](int frame, int ch, float v) { samples[frame * channels + ch] = v; });
}

void EqualizerProcessor::processNonInterleaved(float *const *channelPtrs, int frameCount, int channels, int sampleRate) {
    if (!channelPtrs) return;
    processInternal(
        frameCount, channels, sampleRate,
        [channelPtrs](int frame, int ch) { return channelPtrs[ch] ? channelPtrs[ch][frame] : 0.0f; },
        [channelPtrs](int frame, int ch, float v) { if (channelPtrs[ch]) channelPtrs[ch][frame] = v; });
}

} // namespace PiTunes
