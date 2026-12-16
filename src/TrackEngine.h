#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <utility>
#include <vector>

namespace recorder8 {

constexpr std::size_t trackCount = 8;
constexpr std::size_t waveformPointCount = 256;
constexpr std::size_t tempoEnvelopePointCount = 12000; // About one minute at 200 Hz.

[[nodiscard]] bool isSupportedImportFile(const std::filesystem::path& path);

struct StereoBlock {
    std::span<const float> inputLeft;
    std::span<const float> inputRight;
    std::span<float> outputLeft;
    std::span<float> outputRight;
};

struct TrackSnapshot {
    bool playing = false;
    bool recording = false;
    bool overdubbing = false;
    bool looping = false;
    bool muted = false;
    std::size_t playhead = 0;
    std::size_t length = 0;
    std::size_t trimStart = 0;
    std::size_t trimEnd = 0;
    std::uint64_t contentRevision = 0;
};

struct WaveformPoint {
    float minimumLeft = 0.0f;
    float maximumLeft = 0.0f;
    float minimumRight = 0.0f;
    float maximumRight = 0.0f;
    std::uint32_t samples = 0;
};

struct TrackWaveform {
    std::array<WaveformPoint, waveformPointCount> points {};
    std::size_t pointCount = 0;
    std::size_t samplesPerPoint = 1;
};

// Owned, bounded input for analysis on a worker, without access to live tracks.
struct TempoAnalysis {
    double sampleRate = 48000.0;
    std::size_t hop = 240;
    std::size_t length = 0;
    std::vector<float> envelope;
};

// Prepared on the control thread for an empty destination. The circular
// buffers are zeroed before the command joins the running loop's phase.
struct CaptureBuffers {
    std::vector<float> left, right;
    std::vector<float> tailLeft, tailRight;
};

struct CaptureSize {
    std::size_t period = 0;
    std::size_t reserve = 0;
    std::size_t fade = 0;
};

class TrackEngine {
public:
    void prepare(double sampleRate);
    void process(StereoBlock block);
    void setInputMonitoring(bool enabled) noexcept { inputMonitoring_ = enabled; }
    [[nodiscard]] bool inputMonitoring() const noexcept { return inputMonitoring_; }
    [[nodiscard]] bool requiresInput() const noexcept;

    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }
    void setRecordLimitSamples(std::size_t samples) noexcept;
    [[nodiscard]] std::size_t selectedTrack() const noexcept { return selectedTrack_; }
    void selectTrack(std::size_t track);

    void setPlaying(std::size_t track, bool enabled);
    CaptureSize captureSize(std::size_t track) const;
    void setRecording(std::size_t track, bool enabled, CaptureBuffers* prepared = nullptr);
    void setOverdubbing(std::size_t track, bool enabled);
    bool toggleCapture(std::size_t track, CaptureBuffers* prepared = nullptr);
    void setMuted(std::size_t track, bool enabled);
    void stopCapture(std::size_t track, bool continuePlaying);
    void setLooping(std::size_t track, bool enabled);
    void playAll();
    void stopAll();
    void setLoopingAll(bool enabled);
    void clear(std::size_t track);
    void clearAll();
    void seek(std::size_t track, double normalisedPosition);
    void seekAll(double normalisedPosition);
    void setTrim(std::size_t track, double normalisedStart, double normalisedEnd);
    bool alignToGrid(std::size_t track, std::int64_t phaseOffsetSamples, std::size_t barSamples);

    [[nodiscard]] TrackSnapshot snapshot(std::size_t track) const;
    [[nodiscard]] std::array<TrackSnapshot, trackCount> snapshots() const;
    [[nodiscard]] TrackWaveform waveform(std::size_t track) const;
    [[nodiscard]] const std::vector<float>& left(std::size_t track) const;
    [[nodiscard]] const std::vector<float>& right(std::size_t track) const;
    // Exchange precomputed audio and retire old storage on the caller's thread.
    void exchangeTrack(std::size_t index, TrackEngine& prepared);
    bool replaceAudio(std::size_t track, std::vector<float> left, std::vector<float> right);
    void copyTempoAnalysis(std::size_t track, TempoAnalysis& analysis) const;
    [[nodiscard]] TempoAnalysis tempoAnalysis(std::size_t track) const;
    [[nodiscard]] static double estimateTempo(const TempoAnalysis& analysis, double minimumBpm = 20.0,
                                              double maximumBpm = 360.0);
    [[nodiscard]] double estimateTempo(std::size_t track, double minimumBpm = 20.0,
                                       double maximumBpm = 360.0) const;

    // Program Change 0..7 selects a track; 8..12 invoke all-track/record modes.
    void handleProgramChange(int program);
    // CC 20..28 expose selection, seek, transport, loop, clear, and trim controls.
    void handleControlChange(int controller, int value);

private:
    struct Track {
        std::vector<float> left;
        std::vector<float> right;
        bool playing = false;
        bool recording = false;
        bool overdubbing = false;
        bool looping = false;
        bool muted = false;
        float mixGain = 1.0f;
        std::size_t playhead = 0;
        std::size_t recordEnd = 0;
        // New layers use a circular buffer aligned to the first completed loop.
        bool loopCapture = false;
        std::size_t capturedSamples = 0;
        std::size_t captureLimit = 0;
        std::vector<float> captureTailLeft;
        std::vector<float> captureTailRight;
        std::uint64_t creationOrder = 0;
        std::size_t trimStart = 0;
        std::size_t trimEnd = 0;
        std::array<WaveformPoint, waveformPointCount> waveform {};
        std::size_t waveformSamplesPerPoint = 1;
        std::array<float, tempoEnvelopePointCount> tempoEnvelope {};
        std::uint64_t contentRevision = 0;
        std::size_t gridLeadingPadding = 0;
        std::size_t gridTrailingPadding = 0;
    };

    static std::size_t checkedTrack(std::size_t track);
    static double clampNormalised(double value);
    static void normaliseTrim(Track& track);
    [[nodiscard]] std::size_t boundaryFadeSamples(const Track& track) const noexcept;
    [[nodiscard]] std::pair<float, float> playbackSample(const Track& track, std::size_t position) const noexcept;
    void advance(Track& track);
    [[nodiscard]] std::size_t loopReference(std::size_t excludedTrack, bool playingOnly = false) const;
    void finishRecording(Track& track);
    void writeLoopCapture(Track& track, float left, float right);
    void ensureWritable(Track& track, std::size_t requiredSamples);
    static void compactWaveform(Track& track);
    static void updateWaveform(Track& track, std::size_t position, float left, float right);
    static void rebuildWaveform(Track& track);
    void updateTempoEnvelope(Track& track, std::size_t position, float left, float right,
                             float previousLeft = 0.0f, float previousRight = 0.0f);
    void rebuildTempoEnvelope(Track& track);

    std::array<Track, trackCount> tracks_;
    double sampleRate_ = 48000.0;
    std::size_t recordLimitSamples_ = 48000 * 60 * 5;
    std::size_t tempoHop_ = 240;
    float tempoEnvelopeScale_ = 1.0f / 480.0f;
    std::uint64_t nextContentRevision_ = 0;
    std::uint64_t nextCreationOrder_ = 0;
    std::size_t selectedTrack_ = 0;
    std::size_t boundaryFadeSamples_ = 240;
    bool inputMonitoring_ = true;
    float muteStep_ = 1.0f;
};

} // namespace recorder8
