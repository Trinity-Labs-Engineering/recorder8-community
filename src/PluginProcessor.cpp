#include "PluginProcessor.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_utils/juce_audio_utils.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <limits>
#include <optional>
#if JUCE_LINUX
#include <pthread.h>
#include <sched.h>
#endif

namespace {

bool parameterChanged(float left, float right)
{
    return std::abs(left - right) > std::numeric_limits<float>::epsilon();
}

} // namespace

Recorder8AudioProcessor::Recorder8AudioProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Stereo input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Stereo output", juce::AudioChannelSet::stereo(), true)),
      state_(*this, nullptr, "recorder8", createParameterLayout()),
      parameters_{state_.getRawParameterValue("track"), state_.getRawParameterValue("play"),
                  state_.getRawParameterValue("record"), state_.getRawParameterValue("overdub"),
                  state_.getRawParameterValue("loop"), state_.getRawParameterValue("playhead"),
                  state_.getRawParameterValue("trimStart"), state_.getRawParameterValue("trimEnd"),
                  state_.getRawParameterValue("clear")}
{
    const auto port = juce::SystemStats::getEnvironmentVariable("GROOVEBOX_RECORDER8_OSC_PORT", "17801").getIntValue();
    oscReady_ = oscReceiver_.connect(port);
    if (oscReady_)
        oscReceiver_.addListener(this);
    const auto statePath = juce::SystemStats::getEnvironmentVariable("RECORDER8_STATE_FILE", {});
    if (statePath.isNotEmpty()) {
        stateFile_ = juce::File(statePath);
        startTimerHz(8);
    }
    callbackPriority_ = juce::jlimit(
        0, 79,
        juce::SystemStats::getEnvironmentVariable("RECORDER8_AUDIO_PRIORITY", "0").getIntValue());
}

Recorder8AudioProcessor::~Recorder8AudioProcessor()
{
    stopTimer();
    oscReceiver_.removeListener(this);
    oscReceiver_.disconnect();
}

void Recorder8AudioProcessor::resetBeatClock()
{
    metronomeSamplesToBeat_ = 0.0;
    metronomeBeat_ = signatureNumerator_ - 1;
    clickSample_ = -1;
}

void Recorder8AudioProcessor::playAllFromBeginning()
{
    engine_.stopAll();
    engine_.seekAll(0.0);
    resetBeatClock();
    if (!countInEnabled_) {
        countInRemainingBeats_ = 0;
        pendingPlayAll_ = false;
        engine_.playAll();
        return;
    }

    pendingPlayAll_ = true;
    countInRemainingBeats_ = signatureNumerator_ * countInBars_;
    metronomeBeat_ = 0;
    clickSample_ = 0;
    metronomeSamplesToBeat_ = engine_.sampleRate() * 60.0 / metronomeTempo_ * 4.0 / signatureDenominator_;
    ++beatSequence_;
    beatPhase_ = 0.0;
}

void Recorder8AudioProcessor::stopAllTransport()
{
    engine_.stopAll();
    pendingPlayAll_ = false;
    countInRemainingBeats_ = 0;
}

juce::AudioProcessorValueTreeState::ParameterLayout Recorder8AudioProcessor::createParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    layout.add(std::make_unique<juce::AudioParameterInt>(juce::ParameterID{"track", 1}, "Track", 1, 8, 1));
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID{"play", 1}, "Play", false));
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID{"record", 1}, "Record", false));
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID{"overdub", 1}, "Overdub", false));
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID{"loop", 1}, "Loop", false));
    layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{"playhead", 1}, "Playhead", 0.0f, 1.0f, 0.0f));
    layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{"trimStart", 1}, "Trim start", 0.0f, 1.0f, 0.0f));
    layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID{"trimEnd", 1}, "Trim end", 0.0f, 1.0f, 1.0f));
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID{"clear", 1}, "Delete track", false));
    layout.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID{"quality", 1}, "Export quality",
                                                            juce::StringArray{"48 kHz WAV", "192 kbps MP3"}, 0));
    return layout;
}

void Recorder8AudioProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    const juce::ScopedLock lock(engineLock_);
    engine_.prepare(sampleRate);
    blockSecondsPerSample_ = 1.0 / engine_.sampleRate();
    engine_.setRecordLimitSamples(static_cast<std::size_t>(std::ceil(recordLimitSeconds_ * engine_.sampleRate())));
    inputCopy_.setSize(2, std::max(samplesPerBlock, 1), false, true, false);
    prepared_.store(true);
}

void Recorder8AudioProcessor::releaseResources()
{
    prepared_.store(false);
}

bool Recorder8AudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void Recorder8AudioProcessor::applyParameterChanges()
{
    const auto track = juce::jlimit(0, 7, static_cast<int>(parameters_.track->load(std::memory_order_relaxed)) - 1);
    const auto trackIndex = static_cast<std::size_t>(track);
    if (track != appliedTrack_) {
        appliedTrack_ = track;
        engine_.selectTrack(trackIndex);
        appliedPlayhead_ = appliedTrimStart_ = appliedTrimEnd_ = -1.0f;
        appliedPlaying_ = !(parameters_.play->load(std::memory_order_relaxed) >= 0.5f);
        appliedRecording_ = !(parameters_.record->load(std::memory_order_relaxed) >= 0.5f);
        appliedOverdubbing_ = !(parameters_.overdub->load(std::memory_order_relaxed) >= 0.5f);
        appliedLooping_ = !(parameters_.loop->load(std::memory_order_relaxed) >= 0.5f);
    }

    const auto playhead = parameters_.playhead->load(std::memory_order_relaxed);
    const auto trimStart = parameters_.trimStart->load(std::memory_order_relaxed);
    const auto trimEnd = parameters_.trimEnd->load(std::memory_order_relaxed);
    if (parameterChanged(trimStart, appliedTrimStart_) || parameterChanged(trimEnd, appliedTrimEnd_)) {
        engine_.setTrim(trackIndex, trimStart, trimEnd);
        appliedTrimStart_ = trimStart;
        appliedTrimEnd_ = trimEnd;
    }
    if (parameterChanged(playhead, appliedPlayhead_)) {
        engine_.seek(trackIndex, playhead);
        appliedPlayhead_ = playhead;
    }

    const auto playing = (parameters_.play->load(std::memory_order_relaxed) >= 0.5f);
    const auto recording = (parameters_.record->load(std::memory_order_relaxed) >= 0.5f);
    const auto overdubbing = (parameters_.overdub->load(std::memory_order_relaxed) >= 0.5f);
    const auto looping = (parameters_.loop->load(std::memory_order_relaxed) >= 0.5f);
    // Capture needs the current loop mode before choosing a reference period.
    if (looping != appliedLooping_) engine_.setLooping(trackIndex, looping);
    if (playing != appliedPlaying_) engine_.setPlaying(trackIndex, playing);
    if (recording != appliedRecording_) engine_.setRecording(trackIndex, recording);
    if (overdubbing != appliedOverdubbing_) engine_.setOverdubbing(trackIndex, overdubbing);
    appliedPlaying_ = playing;
    appliedRecording_ = recording;
    appliedOverdubbing_ = overdubbing;
    appliedLooping_ = looping;

    const auto clearDown = (parameters_.clear->load(std::memory_order_relaxed) >= 0.5f);
    if (clearDown && !clearWasDown_)
        engine_.clear(trackIndex);
    clearWasDown_ = clearDown;
}

void Recorder8AudioProcessor::atBlockBoundary(std::function<void()> apply)
{
    // JACK never waits for the message thread. If no callback is running
    // (host suspended or unprepared), reclaim the unclaimed request.
    BlockRequest request {std::move(apply)};
    pendingRequest_.store(&request);
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
    while (!request.done.load(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() >= until) {
            auto* expected = &request;
            if (pendingRequest_.compare_exchange_strong(expected, nullptr)) {
                const juce::ScopedLock lock(engineLock_);
                request.apply();
                return;
            }
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
}

void Recorder8AudioProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
#if JUCE_LINUX
    // JACK initially assigns clients FIFO 75. Houston's recorder callback is a
    // very short loop mixer and may otherwise be scheduled behind both heavy
    // Guitarix lanes at a 32-frame period. Promote it once, but always remain
    // below JACK's FIFO 80 driver thread. Other hosts retain JACK's default.
    if (callbackPriority_ > 0 && !callbackPriorityApplied_.exchange(true)) {
        sched_param parameters {};
        parameters.sched_priority = callbackPriority_;
        pthread_setschedparam(pthread_self(), SCHED_FIFO, &parameters);
    }
#endif
    const auto started = std::chrono::steady_clock::now();
    const juce::ScopedTryLock lock(engineLock_);
    if (!lock.isLocked()) {
        missedBlocks_.fetch_add(1, std::memory_order_relaxed);
        if (!monitorInput_.load(std::memory_order_relaxed))
            buffer.clear();
        return;
    }
    if (auto* request = pendingRequest_.exchange(nullptr)) {
        request->apply();
        request->done.store(true, std::memory_order_release);
    }
    applyParameterChanges();
    const auto samples = buffer.getNumSamples();
    int rendered = 0;
    const auto renderUntil = [&](int end) {
        end = juce::jlimit(rendered, samples, end);
        while (rendered < end) {
            const auto count = std::min(end - rendered, inputCopy_.getNumSamples());
            auto* left = buffer.getWritePointer(0) + rendered;
            auto* right = buffer.getWritePointer(1) + rendered;
            // A MIDI event inside this block can start recording mid-buffer.
            // Copy each segment before clearing/mixing its aliased output.
            inputCopy_.copyFrom(0, 0, left, count);
            inputCopy_.copyFrom(1, 0, right, count);
            const auto n = static_cast<std::size_t>(count);
            engine_.process({{inputCopy_.getReadPointer(0), n}, {inputCopy_.getReadPointer(1), n},
                             {left, n}, {right, n}});
            rendered += count;
        }
    };
    for (const auto metadata : midi) {
        const auto message = metadata.getMessage();
        if (!message.isProgramChange() && !message.isController())
            continue;
        // Honour MIDI event offsets, including a start and stop in one block.
        renderUntil(metadata.samplePosition);
        if (message.isProgramChange())
            engine_.handleProgramChange(message.getProgramChangeNumber());
        else
            engine_.handleControlChange(message.getControllerNumber(), message.getControllerValue());
    }
    renderUntil(samples);
    const auto snapshots = engine_.snapshots();
    const auto transportActive = std::any_of(snapshots.begin(), snapshots.end(), [](const auto& item) {
        return item.playing || item.recording || item.overdubbing;
    });
    const auto clockActive = clickEnabled_ || transportActive || countInRemainingBeats_ > 0;
    if (clockActive) {
        const auto samplesPerBeat = engine_.sampleRate() * 60.0 / metronomeTempo_ * 4.0 / signatureDenominator_;
        const auto rate = engine_.sampleRate();
        const int clickLength = std::max(1, static_cast<int>(rate * 0.018));
        for (int sampleIndex = 0; sampleIndex < samples; ++sampleIndex) {
            if (metronomeSamplesToBeat_ <= 0.0) {
                metronomeSamplesToBeat_ += samplesPerBeat;
                ++beatSequence_;
                clickSample_ = 0;
                if (countInRemainingBeats_ > 0) {
                    --countInRemainingBeats_;
                    if (countInRemainingBeats_ == 0 && pendingPlayAll_) {
                        pendingPlayAll_ = false;
                        engine_.playAll();
                    }
                }
                metronomeBeat_ = (metronomeBeat_ + 1) % signatureNumerator_;
            }
            // The engine has already consumed its input. Mix the cue into the
            // two output channels only, after recording and overdubbing.
            if (clickEnabled_ && clickSample_ >= 0 && clickSample_ < clickLength) {
                const auto envelope = 1.0 - static_cast<double>(clickSample_) / clickLength;
                const auto hz = metronomeBeat_ == 0 ? 1760.0 : 1174.66;
                const auto cue = static_cast<float>(0.22 * envelope * envelope *
                    std::sin(juce::MathConstants<double>::twoPi * hz * clickSample_ / rate));
                buffer.addSample(0, sampleIndex, cue);
                buffer.addSample(1, sampleIndex, cue);
                ++clickSample_;
            }
            --metronomeSamplesToBeat_;
            beatPhase_ = std::clamp(1.0 - (metronomeSamplesToBeat_ / samplesPerBeat), 0.0, 1.0);
        }
    } else {
        metronomeSamplesToBeat_ = 0.0;
        metronomeBeat_ = signatureNumerator_ - 1;
        beatPhase_ = 0.0;
    }
    for (int channel = 2; channel < buffer.getNumChannels(); ++channel)
        buffer.clear(channel, 0, samples);
    if (std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() > samples * blockSecondsPerSample_)
        overruns_.fetch_add(1, std::memory_order_relaxed);
}

void Recorder8AudioProcessor::oscMessageReceived(const juce::OSCMessage& message)
{
    const auto address = message.getAddressPattern().toString();
    const auto intAt = [&message](int index, int fallback = 0) {
        return index < message.size() && message[index].isInt32() ? static_cast<int>(message[index].getInt32()) : fallback;
    };
    const auto floatAt = [&message](int index, float fallback = 0.0f) {
        if (index >= message.size()) return fallback;
        if (message[index].isFloat32()) return message[index].getFloat32();
        if (message[index].isInt32()) return static_cast<float>(message[index].getInt32());
        return fallback;
    };
    const auto stringAt = [&message](int index) {
        return index < message.size() && message[index].isString() ? message[index].getString() : juce::String{};
    };

    if (address == "/recorder8/sync") {
        syncSequence_ = intAt(0);
        timerCallback();
        return;
    }
    if (address == "/recorder8/import") {
        juce::String error;
        importTrack(static_cast<std::size_t>(juce::jlimit(0, 7, intAt(0))), juce::File(stringAt(1)), error);
        return;
    }
    if (address == "/recorder8/export") {
        juce::String error;
        exportTrack(static_cast<std::size_t>(juce::jlimit(0, 7, intAt(0))), juce::File(stringAt(1)),
                    intAt(2) == 1 ? ExportQuality::mp3_192k : ExportQuality::wav48k, error,
                    intAt(3) != 0);
        return;
    }

    const auto track = static_cast<std::size_t>(juce::jlimit(0, 7, intAt(0)));
    recorder8::CaptureBuffers buffers;
    if (address == "/recorder8/capture-toggle" || (address == "/recorder8/record" && intAt(1))) {
        recorder8::CaptureSize size;
        atBlockBoundary([&] { size = engine_.captureSize(track); });
        buffers.left.reserve(size.reserve);
        buffers.right.reserve(size.reserve);
        buffers.left.resize(size.period);
        buffers.right.resize(size.period);
        buffers.tailLeft.resize(size.fade);
        buffers.tailRight.resize(size.fade);
    }
    if (address == "/recorder8/clear" || address == "/recorder8/clear-all") {
        auto empty = std::make_unique<recorder8::TrackEngine>();
        const bool all = address == "/recorder8/clear-all";
        for (auto index = all ? 0u : track; index < (all ? recorder8::trackCount : track + 1); ++index) {
            atBlockBoundary([&] { engine_.exchangeTrack(index, *empty); });
            analysedTrackRevisions_[index] = 0;
        }
        return;
    }
    if (address == "/recorder8/grid-align") {
        // Grid edits explicitly stop transport before moving the clip.
        const juce::ScopedLock lock(engineLock_);
        const auto phaseOffsetSamples = static_cast<juce::int64>(std::llround(
            static_cast<double>(floatAt(1)) * engine_.sampleRate()));
        const auto barSamples = static_cast<std::size_t>(std::llround(
            engine_.sampleRate() * 60.0 / metronomeTempo_ * signatureNumerator_ * 4.0 / signatureDenominator_));
        stopAllTransport();
        engine_.alignToGrid(track, phaseOffsetSamples, barSamples);
        return;
    }
    const std::string_view path(address.toRawUTF8());
    atBlockBoundary([&] {
        if (path == "/recorder8/track") engine_.selectTrack(track);
        else if (path == "/recorder8/mute") engine_.setMuted(track, intAt(1) != 0);
        else if (path == "/recorder8/play") engine_.setPlaying(track, intAt(1) != 0);
        else if (path == "/recorder8/record") engine_.setRecording(track, intAt(1) != 0, &buffers);
        else if (path == "/recorder8/overdub") engine_.setOverdubbing(track, intAt(1) != 0);
        else if (path == "/recorder8/capture-toggle") {
            // Capture always starts/stops on receipt; count-in is playback-only.
            pendingPlayAll_ = false;
            countInRemainingBeats_ = 0;
            const auto destination = engine_.snapshot(track);
            if (intAt(1) != 0 && !destination.recording && !destination.overdubbing) {
                engine_.seekAll(0.0);
                resetBeatClock();
            }
            engine_.toggleCapture(track, &buffers);
        }
        else if (path == "/recorder8/capture-stop") engine_.stopCapture(track, intAt(1, 1) != 0);
        else if (path == "/recorder8/loop") engine_.setLooping(track, intAt(1) != 0);
        else if (path == "/recorder8/loop-all") engine_.setLoopingAll(intAt(0) != 0);
        else if (path == "/recorder8/seek") engine_.seek(track, floatAt(1));
        else if (path == "/recorder8/trim") engine_.setTrim(track, floatAt(1), floatAt(2, 1.0f));
        else if (path == "/recorder8/play-all") playAllFromBeginning();
        else if (path == "/recorder8/stop-all") stopAllTransport();
        else if (path == "/recorder8/play-toggle") {
            const auto snapshots = engine_.snapshots();
            const auto active = std::any_of(snapshots.begin(), snapshots.end(), [](const auto& item) {
                return item.playing || item.recording || item.overdubbing;
            }) || pendingPlayAll_;
            if (active) stopAllTransport();
            else playAllFromBeginning();
        }
        else if (path == "/recorder8/tempo-discovery-reset") {
            const auto snapshots = engine_.snapshots();
            for (std::size_t index = 0; index < snapshots.size(); ++index)
                analysedTrackRevisions_[index] = snapshots[index].contentRevision;
            ++tempoAnalysisGeneration_;
            discoveredTempo_ = 0.0;
        }
        else if (path == "/recorder8/tempo") {
            metronomeTempo_ = std::clamp(static_cast<double>(floatAt(0, 120.0f)), 20.0, 360.0);
        }
        else if (path == "/recorder8/metronome") {
            clickEnabled_ = intAt(0) != 0;
            if (!clickEnabled_) clickSample_ = -1;
        }
        else if (path == "/recorder8/count-in") countInEnabled_ = intAt(0) != 0;
        else if (path == "/recorder8/count-in-bars") countInBars_ = juce::jlimit(1, 4, intAt(0, 1));
        else if (path == "/recorder8/record-limit") {
            recordLimitSeconds_ = std::max(0.001, static_cast<double>(floatAt(0, 300.0f)));
            engine_.setRecordLimitSamples(static_cast<std::size_t>(std::ceil(recordLimitSeconds_ * engine_.sampleRate())));
        }
        else if (path == "/recorder8/input-monitor") {
            monitorInput_.store(intAt(0, 1) != 0);
            engine_.setInputMonitoring(monitorInput_.load());
        }
        else if (path == "/recorder8/time-signature") {
            signatureNumerator_ = juce::jlimit(2, 128, intAt(0, 4));
            const auto denominator = intAt(1, 4);
            signatureDenominator_ = denominator == 2 || denominator == 4 || denominator == 8 || denominator == 16
                || denominator == 32 || denominator == 64 || denominator == 128 ? denominator : 4;
        }
    });
}

void Recorder8AudioProcessor::timerCallback()
{
    if (!prepared_.load() || stateFile_.getFullPathName().isEmpty())
        return;

    tempoScratch_.envelope.reserve(recorder8::tempoEnvelopePointCount);
    TempoResult pendingResult;
    std::array<recorder8::TrackSnapshot, recorder8::trackCount> snapshots;
    recorder8::TrackWaveform waveform;
    std::size_t selectedTrack = 0;
    double sampleRate = 48000.0;
    std::optional<TempoResult> completed;
    if (tempoAnalysisTask_.valid() && tempoAnalysisTask_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        completed = tempoAnalysisTask_.get();
    const auto canAnalyse = !tempoAnalysisTask_.valid();
    int beat, remaining;
    double phase;
    std::uint64_t sequence;
    atBlockBoundary([&] {
        beat = metronomeBeat_;
        remaining = countInRemainingBeats_;
        sequence = beatSequence_;
        phase = beatPhase_;
        snapshots = engine_.snapshots();
        selectedTrack = engine_.selectedTrack();
        waveform = engine_.waveform(selectedTrack);
        sampleRate = engine_.sampleRate();
        if (completed) {
            const auto& result = *completed;
            const auto& current = snapshots[result.track];
            if (result.generation == tempoAnalysisGeneration_ && result.revision == current.contentRevision
                && !current.recording && !current.overdubbing && current.length > 0)
                discoveredTempo_ = result.tempo;
        }
        if (canAnalyse && countInRemainingBeats_ == 0) {
            for (std::size_t index = 0; index < snapshots.size(); ++index) {
                const auto& snapshot = snapshots[index];
                if (snapshot.recording || snapshot.overdubbing || snapshot.length == 0
                    || analysedTrackRevisions_[index] == snapshot.contentRevision)
                    continue;
                // The scratch buffer already has room for the largest envelope.
                engine_.copyTempoAnalysis(index, tempoScratch_);
                pendingResult = {index, snapshot.contentRevision, tempoAnalysisGeneration_, 0.0};
                analysedTrackRevisions_[index] = snapshot.contentRevision;
                break;
            }
        }
    });
    if (pendingResult.revision != 0) {
        tempoAnalysisTask_ = std::async(std::launch::async,
            [analysis = tempoScratch_, result = pendingResult]() mutable {
                result.tempo = recorder8::TrackEngine::estimateTempo(analysis);
                return result;
            });
    }

    auto root = new juce::DynamicObject();
    root->setProperty("version", 1);
    root->setProperty("ready", oscReady_);
    root->setProperty("syncSequence", syncSequence_);
    root->setProperty("sampleRate", sampleRate);
    root->setProperty("selectedTrack", static_cast<int>(selectedTrack));
    root->setProperty("updatedAtMs", juce::Time::currentTimeMillis());
    root->setProperty("tempo", metronomeTempo_);
    root->setProperty("callbackOverruns", static_cast<juce::int64>(overruns_.load()));
    root->setProperty("lockMisses", static_cast<juce::int64>(missedBlocks_.load()));
    root->setProperty("beat", beat);
    root->setProperty("beatPhase", phase);
    root->setProperty("beatSequence", static_cast<juce::int64>(sequence));
    root->setProperty("countInEnabled", countInEnabled_);
    root->setProperty("clickEnabled", clickEnabled_);
    root->setProperty("countInRemainingBeats", remaining);
    root->setProperty("signatureNumerator", signatureNumerator_);
    root->setProperty("signatureDenominator", signatureDenominator_);
    root->setProperty("countInBars", countInBars_);
    root->setProperty("inputMonitoring", monitorInput_.load());

    juce::Array<juce::var> tracks;
    for (std::size_t index = 0; index < snapshots.size(); ++index) {
        const auto& snapshot = snapshots[index];
        auto track = new juce::DynamicObject();
        track->setProperty("index", static_cast<int>(index));
        track->setProperty("playing", snapshot.playing);
        track->setProperty("recording", snapshot.recording);
        track->setProperty("overdubbing", snapshot.overdubbing);
        track->setProperty("looping", snapshot.looping);
        track->setProperty("muted", snapshot.muted);
        track->setProperty("playhead", static_cast<juce::int64>(snapshot.playhead));
        track->setProperty("length", static_cast<juce::int64>(snapshot.length));
        track->setProperty("trimStart", static_cast<juce::int64>(snapshot.trimStart));
        track->setProperty("trimEnd", static_cast<juce::int64>(snapshot.trimEnd));
        tracks.add(juce::var(track));
    }
    root->setProperty("tracks", juce::var(tracks));

    root->setProperty("discoveredTempo", discoveredTempo_);

    juce::Array<juce::var> waveformPoints;
    for (std::size_t index = 0; index < waveform.pointCount; ++index) {
        const auto& point = waveform.points[index];
        juce::Array<juce::var> values;
        values.add(point.minimumLeft);
        values.add(point.maximumLeft);
        values.add(point.minimumRight);
        values.add(point.maximumRight);
        waveformPoints.add(juce::var(values));
    }
    auto waveformObject = new juce::DynamicObject();
    waveformObject->setProperty("track", static_cast<int>(selectedTrack));
    waveformObject->setProperty("samplesPerPoint", static_cast<juce::int64>(waveform.samplesPerPoint));
    waveformObject->setProperty("points", juce::var(waveformPoints));
    root->setProperty("waveform", juce::var(waveformObject));

    stateFile_.getParentDirectory().createDirectory();
    juce::TemporaryFile temporary(stateFile_);
    if (temporary.getFile().replaceWithText(juce::JSON::toString(juce::var(root), false)))
        temporary.overwriteTargetFileWithTemporary();
}

juce::AudioProcessorEditor* Recorder8AudioProcessor::createEditor()
{
    return new juce::GenericAudioProcessorEditor(*this);
}

void Recorder8AudioProcessor::getStateInformation(juce::MemoryBlock& destination)
{
    if (auto xml = state_.copyState().createXml())
        copyXmlToBinary(*xml, destination);
}

void Recorder8AudioProcessor::setStateInformation(const void* data, int size)
{
    if (auto xml = getXmlFromBinary(data, size))
        if (xml->hasTagName(state_.state.getType()))
            state_.replaceState(juce::ValueTree::fromXml(*xml));
    appliedTrack_ = -1;
}

juce::AudioBuffer<float> Recorder8AudioProcessor::audioAt48k(std::size_t track, bool includeHiddenAudio)
{
    recorder8::TrackSnapshot snapshot;
    double rate;
    atBlockBoundary([&] {
        snapshot = engine_.snapshot(track);
        rate = engine_.sampleRate();
    });
    const auto start = includeHiddenAudio ? 0 : snapshot.trimStart;
    const auto end = includeHiddenAudio ? snapshot.length : snapshot.trimEnd;
    if (end <= start) return {};
    const auto count = static_cast<int>(end - start);
    juce::AudioBuffer<float> source(2, count);
    source.clear();
    const auto copy = [&](int offset, int n) {
        source.copyFrom(0, offset, engine_.left(track).data() + start + offset, n);
        source.copyFrom(1, offset, engine_.right(track).data() + start + offset, n);
    };
    // An active overdub needs one coherent image. Finished takes can be
    // copied in bounded pieces without dropping playback blocks on any lane.
    if (snapshot.recording || snapshot.overdubbing) {
        const juce::ScopedLock lock(engineLock_);
        if (engine_.snapshot(track).length < end) return {};
        copy(0, count);
    } else {
        for (int offset = 0; offset < count; offset += 8192) {
            bool valid;
            atBlockBoundary([&] {
                const auto now = engine_.snapshot(track);
                valid = now.contentRevision == snapshot.contentRevision && now.length >= end;
                if (valid) copy(offset, std::min(8192, count - offset));
            });
            if (!valid) return {};
        }
    }
    if (rate == 48000.0) return source;
    const auto ratio = rate / 48000.0;
    const auto n = static_cast<int>(std::ceil(count / ratio));
    juce::AudioBuffer<float> result(2, n);
    for (int channel = 0; channel < 2; ++channel) {
        juce::LagrangeInterpolator interpolator;
        interpolator.process(ratio, source.getReadPointer(channel), result.getWritePointer(channel), n, count, 0);
    }
    return result;
}

bool Recorder8AudioProcessor::writeWav48k(std::size_t track, const juce::File& destination,
                                          juce::String& error, bool includeHiddenAudio)
{
    auto audio = audioAt48k(track, includeHiddenAudio);
    if (audio.getNumSamples() == 0) {
        error = "The selected track is empty.";
        return false;
    }
    destination.getParentDirectory().createDirectory();
    if (destination.existsAsFile() && !destination.deleteFile()) {
        error = "Could not replace " + destination.getFullPathName();
        return false;
    }
    std::unique_ptr<juce::OutputStream> stream = destination.createOutputStream();
    if (stream == nullptr) {
        error = "Could not open " + destination.getFullPathName();
        return false;
    }
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        format.createWriterFor(stream.get(), 48000.0, 2, 24, {}, 0));
    if (writer != nullptr)
        stream.release(); // The writer owns the stream after successful creation.
    if (writer == nullptr || !writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples())) {
        error = "Could not write 48 kHz WAV audio.";
        return false;
    }
    return true;
}

bool Recorder8AudioProcessor::exportTrack(std::size_t track, const juce::File& destination,
                                          ExportQuality quality, juce::String& error, bool includeHiddenAudio)
{
    if (quality == ExportQuality::wav48k)
        return writeWav48k(track, destination, error, includeHiddenAudio);

    const auto temporaryWav = destination.getSiblingFile(destination.getFileNameWithoutExtension() + ".encode.wav");
    if (!writeWav48k(track, temporaryWav, error, includeHiddenAudio))
        return false;
    if (destination.existsAsFile() && !destination.deleteFile()) {
        error = "Could not replace " + destination.getFullPathName();
        temporaryWav.deleteFile();
        return false;
    }
    juce::ChildProcess encoder;
    const juce::StringArray command{"lame", "--quiet", "-b", "192",
                                     temporaryWav.getFullPathName(), destination.getFullPathName()};
    if (!encoder.start(command) || !encoder.waitForProcessToFinish(120000) || encoder.getExitCode() != 0) {
        error = "MP3 export requires the `lame` executable and a writable destination.";
        temporaryWav.deleteFile();
        return false;
    }
    temporaryWav.deleteFile();
    return true;
}

bool Recorder8AudioProcessor::importTrack(std::size_t track, const juce::File& source, juce::String& error)
{
    if (!recorder8::isSupportedImportFile(source.getFullPathName().toStdString())) {
        error = "Recorder8 imports must be MP3, WAV, or FLAC files.";
        return false;
    }
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    auto reader = std::unique_ptr<juce::AudioFormatReader>(formats.createReaderFor(source));
    if (reader == nullptr || reader->numChannels == 0) {
        error = "Unsupported or unreadable audio file: " + source.getFullPathName();
        return false;
    }
    if (reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0) {
        error = "The selected audio file is empty or has an invalid sample rate.";
        return false;
    }
    const auto samples = static_cast<int>(reader->lengthInSamples);
    juce::AudioBuffer<float> sourceAudio(2, samples);
    if (!reader->read(&sourceAudio, 0, samples, 0, true, reader->numChannels > 1)) {
        error = "Could not decode " + source.getFullPathName();
        return false;
    }
    if (reader->numChannels == 1)
        sourceAudio.copyFrom(1, 0, sourceAudio, 0, 0, samples);

    double rate;
    atBlockBoundary([&] { rate = engine_.sampleRate(); });
    const auto destinationSamples = static_cast<int>(std::ceil(samples * rate / reader->sampleRate));
    std::vector<float> left(static_cast<std::size_t>(destinationSamples));
    std::vector<float> right(static_cast<std::size_t>(destinationSamples));
    const auto ratio = reader->sampleRate / rate;
    if (ratio == 1.0) {
        std::copy_n(sourceAudio.getReadPointer(0), destinationSamples, left.begin());
        std::copy_n(sourceAudio.getReadPointer(1), destinationSamples, right.begin());
    } else {
        juce::LagrangeInterpolator leftInterpolator;
        juce::LagrangeInterpolator rightInterpolator;
        leftInterpolator.process(ratio, sourceAudio.getReadPointer(0), left.data(), destinationSamples, samples, 0);
        rightInterpolator.process(ratio, sourceAudio.getReadPointer(1), right.data(), destinationSamples, samples, 0);
    }
    auto prepared = std::make_unique<recorder8::TrackEngine>();
    prepared->prepare(rate);
    if (!prepared->replaceAudio(track, std::move(left), std::move(right))) {
        error = "The decoded audio could not be loaded into the selected track.";
        return false;
    }
    atBlockBoundary([&] { engine_.exchangeTrack(track, *prepared); });
    return true;
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new Recorder8AudioProcessor();
}
