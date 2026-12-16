#include "TrackEngine.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iterator>
#include <numeric>
#include <stdexcept>

namespace recorder8 {

bool isSupportedImportFile(const std::filesystem::path& path)
{
    auto extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return extension == ".mp3" || extension == ".wav" || extension == ".flac";
}

void TrackEngine::prepare(double sampleRate)
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    recordLimitSamples_ = static_cast<std::size_t>(sampleRate_ * 60.0 * 5.0);
    muteStep_ = 1.0f / static_cast<float>(std::max(1.0, std::round(sampleRate_ * 0.002)));
    tempoHop_ = std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(sampleRate_ / 200.0)));
    tempoEnvelopeScale_ = 1.0f / static_cast<float>(2 * tempoHop_);
    // Five milliseconds is long enough to suppress a discontinuity without
    // softening the audible timing of a guitar loop.
    boundaryFadeSamples_ = std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(sampleRate_ * 0.005)));
}

void TrackEngine::setRecordLimitSamples(std::size_t samples) noexcept
{
    // A zero-length take is never useful; retain one sample as the minimum.
    recordLimitSamples_ = std::max<std::size_t>(1, samples);
}

bool TrackEngine::requiresInput() const noexcept
{
    return inputMonitoring_ || std::any_of(tracks_.begin(), tracks_.end(), [](const auto& track) {
        return track.recording || track.overdubbing;
    });
}

std::size_t TrackEngine::checkedTrack(std::size_t track)
{
    if (track >= trackCount)
        throw std::out_of_range("recorder8 track index must be between 0 and 7");
    return track;
}

double TrackEngine::clampNormalised(double value)
{
    return std::clamp(value, 0.0, 1.0);
}

void TrackEngine::normaliseTrim(Track& track)
{
    const auto length = std::min(track.left.size(), track.right.size());
    track.trimStart = std::min(track.trimStart, length);
    track.trimEnd = track.trimEnd == 0 ? length : std::min(track.trimEnd, length);
    if (track.trimEnd < track.trimStart)
        track.trimEnd = track.trimStart;
    track.playhead = std::clamp(track.playhead, track.trimStart, track.trimEnd);
}

void TrackEngine::ensureWritable(Track& track, std::size_t requiredSamples)
{
    if (track.left.size() < requiredSamples) {
        track.left.resize(requiredSamples, 0.0f);
        track.right.resize(requiredSamples, 0.0f);
        track.trimEnd = requiredSamples;
    }
}

std::size_t TrackEngine::boundaryFadeSamples(const Track& track) const noexcept
{
    const auto end = track.trimEnd == 0 ? track.left.size() : track.trimEnd;
    const auto extent = end > track.trimStart ? end - track.trimStart : 0;
    if (extent < 64)
        return 0;
    return std::min(boundaryFadeSamples_, extent / 4);
}

std::pair<float, float> TrackEngine::playbackSample(const Track& track, std::size_t position) const noexcept
{
    const auto end = track.trimEnd == 0 ? track.left.size() : track.trimEnd;
    if (position >= end || position >= track.left.size() || position >= track.right.size())
        return {0.0f, 0.0f};

    auto left = track.left[position];
    auto right = track.right[position];
    const auto fade = boundaryFadeSamples(track);
    if (fade == 0)
        return {left, right};

    // Fade inside the clip's existing edges. Overlapping the head with the
    // tail and skipping that head at wrap would shorten every loop iteration.
    const auto relative = position - track.trimStart;
    const auto remaining = end - position;
    const auto gain = std::min(1.0f, static_cast<float>(std::min(relative, remaining - 1))
                                      / static_cast<float>(fade));
    left *= gain;
    right *= gain;
    return {left, right};
}

std::size_t TrackEngine::loopReference(std::size_t excludedTrack, bool playingOnly) const
{
    auto reference = trackCount;
    for (std::size_t index = 0; index < trackCount; ++index) {
        const auto& candidate = tracks_[index];
        if (index == excludedTrack || !candidate.looping || (candidate.recording && !candidate.loopCapture)
            || candidate.trimEnd <= candidate.trimStart || (playingOnly && !candidate.playing))
            continue;
        if (reference == trackCount || candidate.creationOrder < tracks_[reference].creationOrder)
            reference = index;
    }
    return reference;
}

void TrackEngine::writeLoopCapture(Track& track, float left, float right)
{
    const auto fade = track.captureTailLeft.size();
    if (fade > 0) {
        // Smooth the capture entry even when it falls in the middle of a loop.
        const auto gain = std::min(1.0f, static_cast<float>(track.capturedSamples) / static_cast<float>(fade));
        left *= gain;
        right *= gain;
        track.captureTailLeft[track.capturedSamples % fade] = left;
        track.captureTailRight[track.capturedSamples % fade] = right;
    }
    const auto position = track.playhead;
    const auto previousLeft = track.left[position];
    const auto previousRight = track.right[position];
    track.left[position] += left;
    track.right[position] += right;
    updateWaveform(track, position, track.left[position], track.right[position]);
    updateTempoEnvelope(track, position, track.left[position], track.right[position], previousLeft, previousRight);
    ++track.capturedSamples;
}

void TrackEngine::finishRecording(Track& track)
{
    if (!track.recording)
        return;
    if (track.loopCapture) {
        // Fade only this capture's most recent contribution, preserving older
        // passes. Work is bounded to a few milliseconds, with no rescan or resize.
        const auto fade = std::min(track.capturedSamples, track.captureTailLeft.size());
        const auto period = track.trimEnd - track.trimStart;
        for (std::size_t back = 1; back <= fade; ++back) {
            const auto position = track.trimStart + (track.playhead - track.trimStart + period - back) % period;
            const auto tail = (track.capturedSamples - back) % track.captureTailLeft.size();
            const auto removedGain = 1.0f - static_cast<float>(back - 1) / static_cast<float>(fade);
            const auto previousLeft = track.left[position];
            const auto previousRight = track.right[position];
            track.left[position] -= track.captureTailLeft[tail] * removedGain;
            track.right[position] -= track.captureTailRight[tail] * removedGain;
            updateWaveform(track, position, track.left[position], track.right[position]);
            updateTempoEnvelope(track, position, track.left[position], track.right[position], previousLeft, previousRight);
        }
    }
    track.loopCapture = false;
    track.recording = false;
    track.contentRevision = ++nextContentRevision_;
}

void TrackEngine::advance(Track& track)
{
    ++track.playhead;
    const auto end = track.trimEnd == 0 ? track.left.size() : track.trimEnd;
    if (track.playhead < end)
        return;
    if (track.looping && end > track.trimStart) {
        track.playhead = track.trimStart;
        return;
    }
    track.playhead = end;
    finishRecording(track);
    if (track.overdubbing)
        track.contentRevision = ++nextContentRevision_;
    track.playing = false;
    track.overdubbing = false;
}

void TrackEngine::compactWaveform(Track& track)
{
    for (std::size_t index = 0; index < waveformPointCount / 2; ++index) {
        const auto& left = track.waveform[index * 2];
        const auto& right = track.waveform[index * 2 + 1];
        auto& destination = track.waveform[index];
        if (left.samples == 0) {
            destination = right;
        } else if (right.samples == 0) {
            destination = left;
        } else {
            destination.minimumLeft = std::min(left.minimumLeft, right.minimumLeft);
            destination.maximumLeft = std::max(left.maximumLeft, right.maximumLeft);
            destination.minimumRight = std::min(left.minimumRight, right.minimumRight);
            destination.maximumRight = std::max(left.maximumRight, right.maximumRight);
            destination.samples = left.samples + right.samples;
        }
    }
    std::fill(track.waveform.begin() + static_cast<std::ptrdiff_t>(waveformPointCount / 2),
              track.waveform.end(), WaveformPoint {});
    track.waveformSamplesPerPoint *= 2;
}

void TrackEngine::updateWaveform(Track& track, std::size_t position, float left, float right)
{
    while (position / track.waveformSamplesPerPoint >= waveformPointCount)
        compactWaveform(track);
    auto& point = track.waveform[position / track.waveformSamplesPerPoint];
    if (point.samples == 0) {
        point.minimumLeft = point.maximumLeft = left;
        point.minimumRight = point.maximumRight = right;
    } else {
        point.minimumLeft = std::min(point.minimumLeft, left);
        point.maximumLeft = std::max(point.maximumLeft, left);
        point.minimumRight = std::min(point.minimumRight, right);
        point.maximumRight = std::max(point.maximumRight, right);
    }
    ++point.samples;
}

void TrackEngine::rebuildWaveform(Track& track)
{
    track.waveform = {};
    const auto length = std::min(track.left.size(), track.right.size());
    track.waveformSamplesPerPoint = std::max<std::size_t>(
        1, (length + waveformPointCount - 1) / waveformPointCount);
    for (std::size_t position = 0; position < length; ++position) {
        auto& point = track.waveform[std::min(waveformPointCount - 1, position / track.waveformSamplesPerPoint)];
        const auto left = track.left[position];
        const auto right = track.right[position];
        if (point.samples == 0) {
            point.minimumLeft = point.maximumLeft = left;
            point.minimumRight = point.maximumRight = right;
        } else {
            point.minimumLeft = std::min(point.minimumLeft, left);
            point.maximumLeft = std::max(point.maximumLeft, left);
            point.minimumRight = std::min(point.minimumRight, right);
            point.maximumRight = std::max(point.maximumRight, right);
        }
        ++point.samples;
    }
}

void TrackEngine::updateTempoEnvelope(Track& track, std::size_t position, float left, float right,
                                      float previousLeft, float previousRight)
{
    const auto bucket = position / tempoHop_;
    if (bucket >= track.tempoEnvelope.size())
        return;
    // Fixed storage and a precomputed scale: no allocation or sample-rate
    // calculations on the audio thread. Deltas also keep overwrites/overdubs
    // valid without rescanning the audio when capture stops.
    track.tempoEnvelope[bucket] += (std::abs(left) + std::abs(right)
                                  - std::abs(previousLeft) - std::abs(previousRight)) * tempoEnvelopeScale_;
}

void TrackEngine::rebuildTempoEnvelope(Track& track)
{
    track.tempoEnvelope.fill(0.0f);
    const auto length = std::min({track.left.size(), track.right.size(), tempoEnvelopePointCount * tempoHop_});
    for (std::size_t position = 0; position < length; ++position)
        updateTempoEnvelope(track, position, track.left[position], track.right[position]);
}

void TrackEngine::process(StereoBlock block)
{
    const auto samples = std::min({block.inputLeft.size(), block.inputRight.size(),
                                   block.outputLeft.size(), block.outputRight.size()});

    if (inputMonitoring_) {
        std::copy_n(block.inputLeft.begin(), samples, block.outputLeft.begin());
        std::copy_n(block.inputRight.begin(), samples, block.outputRight.begin());
    } else {
        std::fill_n(block.outputLeft.begin(), samples, 0.0f);
        std::fill_n(block.outputRight.begin(), samples, 0.0f);
    }

    for (auto& track : tracks_) {
        if (!track.playing && !track.recording && !track.overdubbing)
            continue;

        if (track.recording && !track.loopCapture)
            ensureWritable(track, std::min(track.playhead + samples, track.recordEnd));

        for (std::size_t sample = 0; sample < samples; ++sample) {
            if (track.recording && !track.loopCapture && track.playhead >= track.recordEnd) {
                finishRecording(track);
                break;
            }
            if (!track.recording && track.playhead >= track.trimEnd) {
                // A seek to the exact end while overdubbing must not grow or
                // write past the clip. Wrap before consuming the next input.
                if (track.looping && track.trimEnd > track.trimStart) {
                    track.playhead = track.trimStart;
                } else {
                    if (track.overdubbing)
                        track.contentRevision = ++nextContentRevision_;
                    track.playing = track.overdubbing = false;
                    break;
                }
            }
            const auto position = track.playhead;
            const bool hasAudio = position < track.left.size() && position < track.right.size();
            const float existingLeft = hasAudio ? track.left[position] : 0.0f;
            const float existingRight = hasAudio ? track.right[position] : 0.0f;

            if (track.playing && hasAudio) {
                track.mixGain = track.muted ? std::max(0.0f, track.mixGain - muteStep_)
                                            : std::min(1.0f, track.mixGain + muteStep_);
                const auto [playbackLeft, playbackRight] = playbackSample(track, position);
                block.outputLeft[sample] += playbackLeft * track.mixGain;
                block.outputRight[sample] += playbackRight * track.mixGain;
            }

            if (track.recording && track.loopCapture) {
                writeLoopCapture(track, block.inputLeft[sample], block.inputRight[sample]);
            } else if (track.recording) {
                track.left[position] = block.inputLeft[sample];
                track.right[position] = block.inputRight[sample];
                updateWaveform(track, position, track.left[position], track.right[position]);
                updateTempoEnvelope(track, position, track.left[position], track.right[position],
                                    existingLeft, existingRight);
            } else if (track.overdubbing) {
                track.left[position] = existingLeft + block.inputLeft[sample];
                track.right[position] = existingRight + block.inputRight[sample];
                updateWaveform(track, position, track.left[position], track.right[position]);
                updateTempoEnvelope(track, position, track.left[position], track.right[position],
                                    existingLeft, existingRight);
            }

            if (track.recording && track.loopCapture) {
                advance(track);
                if (track.capturedSamples >= track.captureLimit)
                    finishRecording(track);
            } else if (track.recording) {
                ++track.playhead;
                track.trimEnd = std::max(track.trimEnd, track.playhead);
                if (track.playhead >= track.recordEnd)
                    finishRecording(track);
            } else {
                advance(track);
            }
            if (!track.playing && !track.recording && !track.overdubbing)
                break;
        }
    }
}

void TrackEngine::selectTrack(std::size_t track)
{
    selectedTrack_ = checkedTrack(track);
}

void TrackEngine::setPlaying(std::size_t track, bool enabled)
{
    auto& item = tracks_[checkedTrack(track)];
    normaliseTrim(item);
    if (enabled && !item.playing && item.looping && !item.recording) {
        const auto reference = loopReference(track, true);
        if (reference != trackCount) {
            const auto& leader = tracks_[reference];
            const auto period = leader.trimEnd - leader.trimStart;
            if (item.trimEnd - item.trimStart == period)
                item.playhead = item.trimStart + (leader.playhead - leader.trimStart) % period;
        }
    }
    item.playing = enabled && item.trimEnd > item.trimStart;
    if (item.playing && item.playhead >= item.trimEnd)
        item.playhead = item.trimStart;
}

void TrackEngine::setMuted(std::size_t track, bool enabled)
{
    auto& item = tracks_[checkedTrack(track)];
    item.muted = enabled;
    if (!item.playing)
        item.mixGain = enabled ? 0.0f : 1.0f;
}

CaptureSize TrackEngine::captureSize(std::size_t track) const
{
    const auto& item = tracks_[checkedTrack(track)];
    if (!item.left.empty() || item.recording)
        return {};
    const auto ref = item.looping ? loopReference(track) : trackCount;
    if (ref == trackCount)
        return {0, recordLimitSamples_, 0};
    const auto period = tracks_[ref].trimEnd - tracks_[ref].trimStart;
    if (period > recordLimitSamples_)
        return {};
    return {period, period, period < 64 ? 0 : std::min(boundaryFadeSamples_, period / 4)};
}

void TrackEngine::setRecording(std::size_t track, bool enabled, CaptureBuffers* prepared)
{
    auto& item = tracks_[checkedTrack(track)];
    if (!enabled) {
        finishRecording(item);
        return;
    }
    if (item.recording)
        return;

    const auto reference = item.left.empty() && item.looping ? loopReference(track) : trackCount;
    if (reference != trackCount) {
        auto& leader = tracks_[reference];
        const auto period = leader.trimEnd - leader.trimStart;
        // Do not silently fall back to an independently timed take if the
        // storage guard cannot accommodate one full reference period.
        if (period > recordLimitSamples_)
            return;
        setPlaying(reference, true);
        if (prepared && prepared->left.size() == period) {
            item.left.swap(prepared->left);
            item.right.swap(prepared->right);
            item.captureTailLeft.swap(prepared->tailLeft);
            item.captureTailRight.swap(prepared->tailRight);
        } else {
            item.left.assign(period, 0.0f);
            item.right.assign(period, 0.0f);
        }
        item.trimStart = 0;
        item.trimEnd = period;
        item.playhead = (leader.playhead - leader.trimStart) % period;
        item.loopCapture = true;
        item.capturedSamples = 0;
        item.captureLimit = recordLimitSamples_;
        const auto fade = boundaryFadeSamples(item);
        item.captureTailLeft.assign(fade, 0.0f);
        item.captureTailRight.assign(fade, 0.0f);
        // Waveform buckets cover the entire circular buffer from the outset,
        // including slots that have not received input yet.
        item.waveformSamplesPerPoint = std::max<std::size_t>(1, (period + waveformPointCount - 1) / waveformPointCount);
        item.playing = true;
    } else {
        // Reserve the complete writable range before processing input blocks.
        if (item.playhead > item.left.size())
            item.playhead = item.left.size();
        item.recordEnd = item.playhead + recordLimitSamples_;
        if (prepared && item.left.empty() && prepared->left.empty()) {
            item.left.swap(prepared->left);
            item.right.swap(prepared->right);
        }
        item.left.reserve(std::max(item.left.size(), item.recordEnd));
        item.right.reserve(std::max(item.right.size(), item.recordEnd));
        item.loopCapture = false;
        item.playing = false;
    }
    if (item.creationOrder == 0)
        item.creationOrder = ++nextCreationOrder_;
    item.contentRevision = ++nextContentRevision_;
    item.recording = true;
    item.overdubbing = false;
    item.gridLeadingPadding = 0;
    item.gridTrailingPadding = 0;
}

void TrackEngine::setOverdubbing(std::size_t track, bool enabled)
{
    auto& item = tracks_[checkedTrack(track)];
    normaliseTrim(item);
    if ((enabled && !item.left.empty()) != item.overdubbing)
        item.contentRevision = ++nextContentRevision_;
    item.overdubbing = enabled && !item.left.empty();
    if (item.overdubbing) {
        finishRecording(item);
        setPlaying(track, true);
        item.gridLeadingPadding = 0;
        item.gridTrailingPadding = 0;
        item.recording = false;
        item.playing = true;
        if (item.playhead >= item.trimEnd)
            item.playhead = item.trimStart;
    }
}

bool TrackEngine::toggleCapture(std::size_t track, CaptureBuffers* prepared)
{
    auto& item = tracks_[checkedTrack(track)];
    if (item.recording || item.overdubbing) {
        stopCapture(track, true);
        return false;
    }

    // Keep running backing tracks at their current phase. A new loop layer
    // joins that phase; an occupied destination resumes additive overdubbing.
    playAll();
    if (item.left.empty())
        setRecording(track, true, prepared);
    else
        setOverdubbing(track, true);
    return item.recording || item.overdubbing;
}

void TrackEngine::stopCapture(std::size_t track, bool continuePlaying)
{
    auto& item = tracks_[checkedTrack(track)];
    finishRecording(item);
    if (item.overdubbing)
        item.contentRevision = ++nextContentRevision_;
    item.overdubbing = false;
    normaliseTrim(item);
    setPlaying(track, continuePlaying);
}

void TrackEngine::setLooping(std::size_t track, bool enabled)
{
    tracks_[checkedTrack(track)].looping = enabled;
}

void TrackEngine::playAll()
{
    for (std::size_t i = 0; i < trackCount; ++i)
        setPlaying(i, true);
}

void TrackEngine::stopAll()
{
    for (std::size_t index = 0; index < trackCount; ++index)
        stopCapture(index, false);
}

void TrackEngine::setLoopingAll(bool enabled)
{
    for (auto& track : tracks_)
        track.looping = enabled;
}

void TrackEngine::clear(std::size_t track)
{
    auto& item = tracks_[checkedTrack(track)];
    const auto looping = item.looping;
    item = {};
    item.looping = looping;
    item.contentRevision = ++nextContentRevision_;
}

void TrackEngine::clearAll()
{
    for (std::size_t index = 0; index < tracks_.size(); ++index)
        clear(index);
}

void TrackEngine::seek(std::size_t track, double normalisedPosition)
{
    auto& item = tracks_[checkedTrack(track)];
    // Finalise the capture tail before moving its write position.
    if (item.loopCapture)
        stopCapture(track, false);
    normaliseTrim(item);
    const auto extent = item.trimEnd - item.trimStart;
    item.playhead = item.trimStart + static_cast<std::size_t>(std::llround(clampNormalised(normalisedPosition) * extent));
}

void TrackEngine::seekAll(double normalisedPosition)
{
    for (std::size_t i = 0; i < trackCount; ++i)
        seek(i, normalisedPosition);
}

void TrackEngine::setTrim(std::size_t track, double normalisedStart, double normalisedEnd)
{
    auto& item = tracks_[checkedTrack(track)];
    if (item.loopCapture)
        stopCapture(track, false);
    const auto length = std::min(item.left.size(), item.right.size());
    const auto start = static_cast<std::size_t>(std::llround(clampNormalised(normalisedStart) * length));
    const auto end = static_cast<std::size_t>(std::llround(clampNormalised(normalisedEnd) * length));
    item.trimStart = std::min(start, end);
    item.trimEnd = std::max(start, end);
    normaliseTrim(item);
}

bool TrackEngine::alignToGrid(std::size_t track, std::int64_t phaseOffsetSamples, std::size_t barSamples)
{
    auto& item = tracks_[checkedTrack(track)];
    if (item.loopCapture)
        stopCapture(track, false);
    const auto length = std::min(item.left.size(), item.right.size());
    if (length == 0 || barSamples == 0)
        return false;

    const auto removableLeading = std::min(item.gridLeadingPadding, length);
    const auto removableTrailing = std::min(item.gridTrailingPadding, length - removableLeading);
    const auto sourceLength = length - removableLeading - removableTrailing;
    if (sourceLength == 0)
        return false;

    // Rebase the dragged grid line to time zero. Only silence is inserted:
    // existing samples (including audio outside the trim handles) retain their
    // order and values, and the end is padded to the next complete bar.
    const auto signedBar = static_cast<std::int64_t>(barSamples);
    auto phase = phaseOffsetSamples % signedBar;
    if (phase < 0)
        phase += signedBar;
    const auto leading = phase == 0 ? std::size_t {0}
                                    : barSamples - static_cast<std::size_t>(phase);
    const auto withLeading = leading + sourceLength;
    const auto trailing = (barSamples - (withLeading % barSamples)) % barSamples;
    if (withLeading + trailing > recordLimitSamples_)
        return false;
    if (leading == 0 && trailing == 0 && removableLeading == 0 && removableTrailing == 0)
        return true;

    std::vector<float> alignedLeft(leading + sourceLength + trailing, 0.0f);
    std::vector<float> alignedRight(leading + sourceLength + trailing, 0.0f);
    std::copy_n(item.left.begin() + static_cast<std::ptrdiff_t>(removableLeading), sourceLength,
                alignedLeft.begin() + static_cast<std::ptrdiff_t>(leading));
    std::copy_n(item.right.begin() + static_cast<std::ptrdiff_t>(removableLeading), sourceLength,
                alignedRight.begin() + static_cast<std::ptrdiff_t>(leading));

    const auto sourcePlayhead = item.playhead > removableLeading
        ? std::min(item.playhead - removableLeading, sourceLength)
        : std::size_t {0};
    item.left = std::move(alignedLeft);
    item.right = std::move(alignedRight);
    item.playhead = leading + sourcePlayhead;
    item.trimStart = 0;
    item.trimEnd = item.left.size();
    item.playing = false;
    item.recording = false;
    item.overdubbing = false;
    item.gridLeadingPadding = leading;
    item.gridTrailingPadding = trailing;
    rebuildWaveform(item);
    rebuildTempoEnvelope(item);
    item.contentRevision = ++nextContentRevision_;
    normaliseTrim(item);
    return true;
}

TrackSnapshot TrackEngine::snapshot(std::size_t track) const
{
    const auto& item = tracks_[checkedTrack(track)];
    const auto length = std::min(item.left.size(), item.right.size());
    return {item.playing, item.recording, item.overdubbing, item.looping, item.muted,
            item.playhead, length, item.trimStart, item.trimEnd == 0 ? length : item.trimEnd, item.contentRevision};
}

std::array<TrackSnapshot, trackCount> TrackEngine::snapshots() const
{
    std::array<TrackSnapshot, trackCount> result;
    for (std::size_t i = 0; i < trackCount; ++i)
        result[i] = snapshot(i);
    return result;
}

TrackWaveform TrackEngine::waveform(std::size_t track) const
{
    const auto& item = tracks_[checkedTrack(track)];
    const auto length = std::min(item.left.size(), item.right.size());
    TrackWaveform result;
    result.points = item.waveform;
    result.samplesPerPoint = item.waveformSamplesPerPoint;
    result.pointCount = std::min(waveformPointCount,
                                 (length + item.waveformSamplesPerPoint - 1) / item.waveformSamplesPerPoint);
    return result;
}

const std::vector<float>& TrackEngine::left(std::size_t track) const
{
    return tracks_[checkedTrack(track)].left;
}

const std::vector<float>& TrackEngine::right(std::size_t track) const
{
    return tracks_[checkedTrack(track)].right;
}

void TrackEngine::exchangeTrack(std::size_t index, TrackEngine& prepared)
{
    auto& track = tracks_[checkedTrack(index)];
    auto& replacement = prepared.tracks_[index];
    replacement.looping = track.looping;
    replacement.creationOrder = replacement.left.empty() ? 0 : ++nextCreationOrder_;
    replacement.contentRevision = ++nextContentRevision_;
    std::swap(track, replacement);
}

bool TrackEngine::replaceAudio(std::size_t track, std::vector<float> left, std::vector<float> right)
{
    if (left.empty() || left.size() != right.size())
        return false;
    auto& item = tracks_[checkedTrack(track)];
    const auto looping = item.looping;
    item = {};
    item.looping = looping;
    item.contentRevision = ++nextContentRevision_;
    item.creationOrder = ++nextCreationOrder_;
    item.left = std::move(left);
    item.right = std::move(right);
    item.trimEnd = item.left.size();
    rebuildWaveform(item);
    rebuildTempoEnvelope(item);
    return true;
}

TempoAnalysis TrackEngine::tempoAnalysis(std::size_t track) const
{
    TempoAnalysis analysis;
    copyTempoAnalysis(track, analysis);
    return analysis;
}

void TrackEngine::copyTempoAnalysis(std::size_t track, TempoAnalysis& analysis) const
{
    const auto& item = tracks_[checkedTrack(track)];
    analysis.length = 0;
    analysis.envelope.clear();
    analysis.sampleRate = sampleRate_;
    analysis.hop = tempoHop_;
    if (item.recording || item.overdubbing)
        return;
    analysis.length = std::min(item.left.size(), item.right.size());
    const auto frames = std::min(item.tempoEnvelope.size(), (analysis.length + tempoHop_ - 1) / tempoHop_);
    analysis.envelope.assign(item.tempoEnvelope.begin(), item.tempoEnvelope.begin() + static_cast<std::ptrdiff_t>(frames));
}

double TrackEngine::estimateTempo(std::size_t track, double minimumBpm, double maximumBpm) const
{
    return estimateTempo(tempoAnalysis(track), minimumBpm, maximumBpm);
}

double TrackEngine::estimateTempo(const TempoAnalysis& analysis, double minimumBpm, double maximumBpm)
{
    if (analysis.length < static_cast<std::size_t>(analysis.sampleRate * 1.5)
        || minimumBpm <= 0.0 || maximumBpm <= minimumBpm || analysis.hop == 0)
        return 0.0;

    // Called on an owned snapshot after capture has finished. Correlation has
    // no dependency on the live engine or its audio/control lock.
    std::vector<double> envelope(analysis.envelope.begin(), analysis.envelope.end());
    if (envelope.empty())
        return 0.0;

    const auto peak = *std::max_element(envelope.begin(), envelope.end());
    if (peak < 0.002)
        return 0.0;
    const auto activeThreshold = std::max(0.002, peak * 0.06);
    auto first = std::find_if(envelope.begin(), envelope.end(), [activeThreshold](double value) { return value >= activeThreshold; });
    auto last = std::find_if(envelope.rbegin(), envelope.rend(), [activeThreshold](double value) { return value >= activeThreshold; });
    if (first == envelope.end() || last == envelope.rend())
        return 0.0;
    const auto beginIndex = static_cast<std::size_t>(std::distance(envelope.begin(), first));
    const auto endIndex = envelope.size() - static_cast<std::size_t>(std::distance(envelope.rbegin(), last));
    if (endIndex <= beginIndex + 8)
        return 0.0;

    std::vector<double> onset(endIndex - beginIndex, 0.0);
    for (std::size_t index = 1; index < onset.size(); ++index)
        onset[index] = std::max(0.0, envelope[beginIndex + index] - envelope[beginIndex + index - 1]);
    const auto mean = std::accumulate(onset.begin(), onset.end(), 0.0) / static_cast<double>(onset.size());
    for (auto& value : onset)
        value = std::max(0.0, value - mean * 0.5);

    const auto envelopeRate = analysis.sampleRate / static_cast<double>(analysis.hop);
    const auto minimumLag = std::max(1, static_cast<int>(std::floor(envelopeRate * 60.0 / maximumBpm)));
    const auto maximumLag = std::min(static_cast<int>(onset.size() / 2),
                                     static_cast<int>(std::ceil(envelopeRate * 60.0 / minimumBpm)));
    double bestScore = 0.0;
    int bestLag = 0;
    for (auto lag = minimumLag; lag <= maximumLag; ++lag) {
        double score = 0.0;
        for (std::size_t index = static_cast<std::size_t>(lag); index < onset.size(); ++index)
            score += onset[index] * onset[index - static_cast<std::size_t>(lag)];
        // Prefer the musically common central range only as a gentle tie-break;
        // the correlation itself still decides for very slow/fast material.
        const auto bpm = envelopeRate * 60.0 / static_cast<double>(lag);
        if (bpm >= 55.0 && bpm <= 190.0)
            score *= 1.04;
        if (score > bestScore) {
            bestScore = score;
            bestLag = lag;
        }
    }
    return bestLag > 0 ? envelopeRate * 60.0 / static_cast<double>(bestLag) : 0.0;
}

void TrackEngine::handleProgramChange(int program)
{
    if (program >= 0 && program < static_cast<int>(trackCount)) {
        selectTrack(static_cast<std::size_t>(program));
        return;
    }
    switch (program) {
    case 8: playAll(); break;
    case 9: stopAll(); break;
    case 10: setRecording(selectedTrack_, true); break;
    case 11: setOverdubbing(selectedTrack_, true); break;
    case 12: setLoopingAll(true); break;
    default: break;
    }
}

void TrackEngine::handleControlChange(int controller, int value)
{
    const auto enabled = value >= 64;
    const auto normalised = clampNormalised(static_cast<double>(value) / 127.0);
    switch (controller) {
    case 20: selectTrack(std::min<std::size_t>(static_cast<std::size_t>(std::max(value, 0) / 16), 7)); break;
    case 21: seek(selectedTrack_, normalised); break;
    case 22: setPlaying(selectedTrack_, enabled); break;
    case 23: setRecording(selectedTrack_, enabled); break;
    case 24: setOverdubbing(selectedTrack_, enabled); break;
    case 25: setLooping(selectedTrack_, enabled); break;
    case 26: if (enabled) clear(selectedTrack_); break;
    case 27: setTrim(selectedTrack_, normalised, snapshot(selectedTrack_).length == 0 ? 1.0 :
                     static_cast<double>(snapshot(selectedTrack_).trimEnd) / snapshot(selectedTrack_).length); break;
    case 28: setTrim(selectedTrack_, snapshot(selectedTrack_).length == 0 ? 0.0 :
                     static_cast<double>(snapshot(selectedTrack_).trimStart) / snapshot(selectedTrack_).length,
                     normalised); break;
    default: break;
    }
}

} // namespace recorder8
