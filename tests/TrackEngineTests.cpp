#include "TrackEngine.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

recorder8::StereoBlock block(const std::vector<float>& leftIn, const std::vector<float>& rightIn,
                             std::vector<float>& leftOut, std::vector<float>& rightOut)
{
    return {leftIn, rightIn, leftOut, rightOut};
}

void recordsStereoAndPlaysItBack()
{
    recorder8::TrackEngine engine;
    engine.prepare(48000.0);
    std::vector<float> leftIn {0.25f, 0.5f, 0.75f};
    std::vector<float> rightIn {-0.25f, -0.5f, -0.75f};
    std::vector<float> leftOut(3), rightOut(3);

    engine.setRecording(0, true);
    engine.process(block(leftIn, rightIn, leftOut, rightOut));
    require(engine.snapshot(0).length == 3, "recording stores all input samples");
    require(engine.left(0)[1] == 0.5f && engine.right(0)[1] == -0.5f, "recording is stereo");
    require(engine.snapshot(0).recording, "recording remains armed across audio blocks");

    engine.process(block(leftIn, rightIn, leftOut, rightOut));
    require(engine.snapshot(0).length == 6, "recording extends beyond its first audio block");
    engine.setRecording(0, false);

    engine.seek(0, 0.0);
    engine.setPlaying(0, true);
    std::vector<float> playbackLeftIn(6, 0.0f), playbackRightIn(6, 0.0f);
    std::vector<float> playbackLeftOut(6), playbackRightOut(6);
    engine.process(block(playbackLeftIn, playbackRightIn, playbackLeftOut, playbackRightOut));
    require(playbackLeftOut == engine.left(0) && playbackRightOut == engine.right(0),
            "playback mixes the recorded track");
}

void loopsAndOverdubsWithinTrim()
{
    recorder8::TrackEngine engine;
    engine.replaceAudio(0, {1.0f, 2.0f, 3.0f, 4.0f}, {1.0f, 2.0f, 3.0f, 4.0f});
    engine.setTrim(0, 0.25, 0.75);
    engine.seek(0, 0.0);
    engine.setLooping(0, true);
    engine.setPlaying(0, true);
    std::vector<float> silence(4, 0.0f), leftOut(4), rightOut(4);
    engine.process(block(silence, silence, leftOut, rightOut));
    require(leftOut == std::vector<float>({2.0f, 3.0f, 2.0f, 3.0f}), "trimmed playback loops at trim boundaries");

    engine.seek(0, 0.0);
    engine.setOverdubbing(0, true);
    std::vector<float> one(2, 1.0f), overdubOut(2), overdubRight(2);
    engine.process(block(one, one, overdubOut, overdubRight));
    require(engine.left(0)[1] == 3.0f && engine.left(0)[2] == 4.0f, "overdub adds to existing audio");
}

void canMixLoopsWithoutMonitoringLiveInput()
{
    recorder8::TrackEngine engine;
    engine.prepare(48000.0);
    engine.replaceAudio(0, {0.25f, 0.5f}, {-0.25f, -0.5f});
    engine.setLooping(0, true);
    engine.setPlaying(0, true);
    engine.setInputMonitoring(false);
    std::vector<float> input(2, 1.0f), leftOut(2), rightOut(2);
    engine.process(block(input, input, leftOut, rightOut));
    require(leftOut == std::vector<float>({0.25f, 0.5f})
                && rightOut == std::vector<float>({-0.25f, -0.5f}),
            "disabled input monitoring outputs loops without duplicating the live path");
    require(!engine.requiresInput(), "loop-only playback does not require an upstream JACK dependency");

    engine.clear(0);
    engine.setRecording(0, true);
    require(engine.requiresInput(), "capture still consumes input when monitoring is disabled");
    engine.process(block(input, input, leftOut, rightOut));
    require(engine.left(0) == input && engine.right(0) == input,
            "disabled monitoring never disables recording input");
}

void stopsRecordingAtTheConfiguredTakeLength()
{
    recorder8::TrackEngine engine;
    engine.prepare(48000.0);
    engine.setRecordLimitSamples(4);
    std::vector<float> input(8, 0.5f), leftOut(8), rightOut(8);
    engine.setRecording(0, true);
    engine.process(block(input, input, leftOut, rightOut));
    require(engine.snapshot(0).length == 4, "recording is constrained to its configured take length");
    require(!engine.snapshot(0).recording, "recording stops exactly at its configured take length");
}

void preservesExactTakeLengthsAcrossStopControls()
{
    recorder8::TrackEngine engine;
    engine.prepare(100.0);
    engine.setRecordLimitSamples(1000);
    std::vector<float> input(130, 0.5f), leftOut(130), rightOut(130);
    engine.setRecording(0, true);
    engine.process(block(input, input, leftOut, rightOut));
    engine.stopCapture(0, false);
    require(engine.snapshot(0).length == input.size() && engine.snapshot(0).trimEnd == input.size(),
            "first take ends at the stop command without silent bar padding");
    require(engine.left(0) == input, "capture preserves the first and last input samples");
    require(!engine.snapshot(0).playing, "capture-stop can stop without starting playback");

    // With looping disabled, every stop control preserves an independent take.
    for (std::size_t track = 1; track <= 6; ++track) {
        engine.selectTrack(track);
        engine.setLooping(track, false);
        engine.toggleCapture(track);
        std::vector<float> longerInput(251, 0.25f), longerLeftOut(251), longerRightOut(251);
        engine.process(block(longerInput, longerInput, longerLeftOut, longerRightOut));
        switch (track) {
        case 1: engine.toggleCapture(track); break;
        case 2: engine.stopCapture(track, true); break;
        case 3: engine.setRecording(track, false); break;
        case 4: engine.stopAll(); break;
        case 5: engine.handleControlChange(23, 0); break;
        case 6: engine.handleProgramChange(9); break;
        }
        const auto stopped = engine.snapshot(track);
        require(!stopped.recording && stopped.length == 251 && stopped.trimEnd == 251,
                "all stop controls retain the exact captured length, independent of other loops");
        require(engine.left(track) == longerInput && engine.right(track) == longerInput,
                "no stop control appends silence or alters captured stereo audio");
        if (track <= 2)
            require(stopped.playing && stopped.playhead == 0, "capture toggle/stop starts playback at the exact head");
        engine.process(block(input, input, leftOut, rightOut));
        require(engine.left(track) == longerInput, "stopped capture never consumes subsequent input");
        engine.stopAll();
    }
}

void recordLimitIsIndependentOfExistingLoops()
{
    recorder8::TrackEngine engine;
    engine.prepare(100.0);
    engine.replaceAudio(0, std::vector<float>(130, 0.5f), std::vector<float>(130, 0.5f));
    engine.setRecordLimitSamples(251);
    engine.setRecording(1, true);
    std::vector<float> input(300, 0.25f), leftOut(300), rightOut(300);
    engine.process(block(input, input, leftOut, rightOut));
    require(engine.snapshot(1).length == 251 && !engine.snapshot(1).recording,
            "the storage limit is not rounded down to a backing loop multiple");
}

void discoversTempoOnlyAfterCaptureAndOwnsItsAnalysisInput()
{
    recorder8::TrackEngine engine;
    engine.prepare(1000.0);
    engine.setRecordLimitSamples(10000);
    std::vector<float> pulses(4321, 0.0f), leftOut(pulses.size()), rightOut(pulses.size());
    for (std::size_t beat = 250; beat < pulses.size(); beat += 500)
        for (std::size_t sample = beat; sample < std::min(pulses.size(), beat + 20); ++sample)
            pulses[sample] = 0.8f;
    engine.toggleCapture(0);
    engine.process(block(pulses, pulses, leftOut, rightOut));
    require(engine.tempoAnalysis(0).envelope.empty() && engine.estimateTempo(0) == 0.0,
            "an unfinished take is never submitted for beat recognition");
    engine.toggleCapture(0);
    const auto analysis = engine.tempoAnalysis(0);
    require(analysis.length == pulses.size(), "analysis receives the actual unpadded clip length");
    require(std::abs(recorder8::TrackEngine::estimateTempo(analysis) - 120.0) < 3.0,
            "beat recognition runs on the completed take");
    const auto capturedRevision = engine.snapshot(0).contentRevision;
    engine.clear(0);
    engine.replaceAudio(0, std::vector<float>(pulses.size(), 0.0f), std::vector<float>(pulses.size(), 0.0f));
    require(engine.snapshot(0).contentRevision != capturedRevision,
            "a same-length replacement invalidates pending analysis results");
    require(engine.estimateTempo(0) == 0.0, "a silent replacement does not inherit the old envelope");
    require(std::abs(recorder8::TrackEngine::estimateTempo(analysis) - 120.0) < 3.0,
            "worker input remains valid when the live track is cleared or replaced");

    engine.setLooping(0, true);
    engine.toggleCapture(0);
    require(engine.snapshot(0).contentRevision != capturedRevision,
            "starting an overdub invalidates pending analysis results");
    engine.process(block(pulses, pulses, leftOut, rightOut));
    require(engine.tempoAnalysis(0).envelope.empty(), "analysis waits for overdubbing to finish");
    engine.stopCapture(0, true);
    require(std::abs(engine.estimateTempo(0) - 120.0) < 3.0,
            "completed overdubs update beat recognition without a full audio rescan");

    engine.setPlaying(0, false);
    engine.seek(0, 0.0);
    engine.setRecording(0, true);
    std::vector<float> silence(pulses.size(), 0.0f);
    engine.process(block(silence, silence, leftOut, rightOut));
    engine.setRecording(0, false);
    require(engine.estimateTempo(0) == 0.0, "overwriting with silence removes the previous beat envelope");
}

void tempoAnalysisStorageIsBounded()
{
    recorder8::TrackEngine engine;
    engine.prepare(1000.0);
    engine.setRecordLimitSamples(70000);
    engine.setRecording(0, true);
    std::vector<float> input(70000, 0.25f), leftOut(input.size()), rightOut(input.size());
    engine.process(block(input, input, leftOut, rightOut));
    const auto analysis = engine.tempoAnalysis(0);
    require(analysis.length == input.size(), "long takes retain their complete audio duration");
    require(analysis.envelope.size() == recorder8::tempoEnvelopePointCount,
            "tempo snapshots remain bounded regardless of recording length");
}

void discoversTempoFromRhythmicAudioAndIgnoresSilenceEdges()
{
    recorder8::TrackEngine engine;
    engine.prepare(1000.0);
    std::vector<float> pulses(10000, 0.0f);
    for (std::size_t beat = 1000; beat < 9000; beat += 500)
        for (std::size_t sample = beat; sample < std::min(pulses.size(), beat + 20); ++sample)
            pulses[sample] = 0.8f;
    engine.replaceAudio(0, pulses, pulses);
    const auto tempo = engine.estimateTempo(0);
    require(std::abs(tempo - 120.0) < 3.0, "tempo discovery finds 120 BPM pulses despite silent edges");
}

void midiControlsAddressTracksAndTransport()
{
    recorder8::TrackEngine engine;
    engine.replaceAudio(3, {1.0f, 1.0f}, {1.0f, 1.0f});
    engine.handleProgramChange(3);
    require(engine.selectedTrack() == 3, "program change selects a destination track");
    engine.handleControlChange(25, 127);
    engine.handleControlChange(22, 127);
    require(engine.snapshot(3).looping && engine.snapshot(3).playing, "CC controls loop and playback modes");
    engine.handleControlChange(26, 127);
    require(engine.snapshot(3).length == 0, "CC clear deletes selected track audio");
}

void captureToggleRecordsOrOverdubsWithoutStoppingOtherTracks()
{
    recorder8::TrackEngine engine;
    engine.prepare(48000.0);
    engine.replaceAudio(0, std::vector<float>(128, 0.2f), std::vector<float>(128, -0.2f));
    engine.selectTrack(1);
    require(engine.toggleCapture(1), "capture toggle starts an empty-track recording");
    require(engine.snapshot(0).playing, "starting capture also starts populated backing tracks");
    require(engine.snapshot(1).recording, "empty selected track enters record mode");

    std::vector<float> input(16, 0.1f), leftOut(16), rightOut(16);
    engine.process(block(input, input, leftOut, rightOut));
    require(!engine.toggleCapture(1), "second capture toggle stops the take");
    require(engine.snapshot(1).playing, "completed take continues into playback");

    require(engine.toggleCapture(1), "capture toggle starts additive overdub on occupied track");
    require(engine.snapshot(1).overdubbing && !engine.snapshot(1).recording,
            "occupied selected track enters overdub mode");
}

void restartsAllTracksAtTheirTrimmedBeginnings()
{
    recorder8::TrackEngine engine;
    engine.replaceAudio(0, std::vector<float>(100, 0.2f), std::vector<float>(100, -0.2f));
    engine.replaceAudio(1, std::vector<float>(200, 0.3f), std::vector<float>(200, -0.3f));
    engine.setTrim(0, 0.1, 0.9);
    engine.setTrim(1, 0.25, 0.75);
    engine.seek(0, 0.8);
    engine.seek(1, 0.6);

    engine.stopAll();
    engine.seekAll(0.0);
    engine.playAll();

    require(engine.snapshot(0).playing && engine.snapshot(0).playhead == 10,
            "all-track restart plays track one from its trimmed beginning");
    require(engine.snapshot(1).playing && engine.snapshot(1).playhead == 50,
            "all-track restart plays track two from its trimmed beginning");
}

void publishesCompactIndependentStereoWaveforms()
{
    recorder8::TrackEngine engine;
    std::vector<float> left(1024), right(1024);
    for (std::size_t index = 0; index < left.size(); ++index) {
        left[index] = index % 2 == 0 ? -0.75f : 0.25f;
        right[index] = index % 3 == 0 ? -0.1f : 0.9f;
    }
    engine.replaceAudio(0, left, right);
    const auto waveform = engine.waveform(0);
    require(waveform.pointCount <= recorder8::waveformPointCount, "waveform telemetry remains fixed-size");
    require(waveform.samplesPerPoint > 1, "longer tracks compact waveform buckets");
    require(waveform.points[0].minimumLeft != waveform.points[0].minimumRight,
            "left and right waveform envelopes remain independent");
}

void validatesImportsAndMakesTheirContentSeekableAndClearable()
{
    require(recorder8::isSupportedImportFile("take.wav"), "WAV files are accepted for import");
    require(recorder8::isSupportedImportFile("take.MP3"), "MP3 extension matching is case insensitive");
    require(recorder8::isSupportedImportFile("take.flac"), "FLAC files are accepted for import");
    require(!recorder8::isSupportedImportFile("take.mid"), "non-audio files are rejected for import");

    recorder8::TrackEngine engine;
    require(engine.replaceAudio(5, {0.1f, 0.2f, 0.3f, 0.4f}, {-0.1f, -0.2f, -0.3f, -0.4f}),
            "decoded stereo import replaces the selected track");
    engine.seek(5, 0.5);
    require(engine.snapshot(5).playhead == 2, "an imported track can be sought");
    engine.clear(5);
    require(engine.snapshot(5).length == 0 && engine.waveform(5).pointCount == 0,
            "clear removes imported content and its waveform");
}

void alignsAudioToTheGridWithSilenceWithoutDeletingSamples()
{
    recorder8::TrackEngine engine;
    engine.replaceAudio(0, {1.0f, 2.0f, 3.0f}, {-1.0f, -2.0f, -3.0f});
    require(engine.alignToGrid(0, 1, 4), "grid alignment accepts a populated track");
    require(engine.left(0) == std::vector<float>({0.0f, 0.0f, 0.0f, 1.0f, 2.0f, 3.0f, 0.0f, 0.0f}),
            "positive grid movement rebases with leading and trailing silence");
    require(engine.right(0)[3] == -1.0f && engine.right(0)[5] == -3.0f,
            "grid alignment preserves every stereo source sample");
    require(engine.snapshot(0).trimStart == 0 && engine.snapshot(0).trimEnd == 8,
            "the padded clip starts on a strong beat and ends on a bar boundary");
    require(engine.alignToGrid(0, -1, 4), "a second grid correction replaces generated padding");
    require(engine.left(0) == std::vector<float>({0.0f, 1.0f, 2.0f, 3.0f}),
            "successive corrections never accumulate obsolete silent bars");
}

void smoothsLoopAndOneShotBoundaries()
{
    recorder8::TrackEngine engine;
    engine.prepare(48000.0);
    std::vector<float> ramp(256);
    for (std::size_t index = 0; index < ramp.size(); ++index)
        ramp[index] = -1.0f + 2.0f * static_cast<float>(index) / static_cast<float>(ramp.size() - 1);
    engine.replaceAudio(0, ramp, ramp);
    engine.setLooping(0, true);
    engine.setPlaying(0, true);
    std::vector<float> silence(300, 0.0f), loopOut(300), loopRight(300);
    engine.process(block(silence, silence, loopOut, loopRight));
    require(std::abs(loopOut[255] - loopOut[256]) < 0.05f,
            "loop wrap fades inside the original boundaries without a hard discontinuity");

    engine.setLooping(0, false);
    engine.seek(0, 0.0);
    engine.setPlaying(0, true);
    std::vector<float> oneShotOut(300), oneShotRight(300);
    engine.process(block(silence, silence, oneShotOut, oneShotRight));
    require(std::abs(oneShotOut[255] - oneShotOut[256]) < 0.05f,
            "one-shot playback fades to silence at its end");
}

void loopSmoothingPreservesEveryIterationAndTrimLength()
{
    recorder8::TrackEngine engine;
    engine.prepare(48000.0);
    std::vector<float> left(1024), right(1024);
    for (std::size_t index = 0; index < left.size(); ++index) {
        left[index] = -1.0f + 2.0f * static_cast<float>(index) / static_cast<float>(left.size() - 1);
        right[index] = -0.5f * left[index];
    }
    engine.replaceAudio(0, left, right);
    engine.setTrim(0, 0.25, 0.75);
    engine.seek(0, 0.0);
    engine.setLooping(0, true);
    engine.setPlaying(0, true);
    constexpr std::size_t period = 512;
    std::vector<float> silence(period * 4, 0.0f), leftOut(silence.size()), rightOut(silence.size());
    engine.process(block(silence, silence, leftOut, rightOut));
    require(engine.snapshot(0).playhead == 256, "four loop iterations consume exactly four trimmed clip lengths");
    for (std::size_t index = period; index < leftOut.size(); ++index)
        require(leftOut[index] == leftOut[index % period] && rightOut[index] == rightOut[index % period],
                "stereo playback repeats at the captured period without skipping crossfade samples");
    require(leftOut[period - 1] == 0.0f && leftOut[period] == 0.0f
                && rightOut[period - 1] == 0.0f && rightOut[period] == 0.0f,
            "both channels meet smoothly at the exact wrap boundary");
    require(engine.left(0) == left && engine.right(0) == right,
            "playback fades preserve the original recorded audio for export/editing");
}

void overdubbingAcrossWrapNeverExtendsTheClip()
{
    recorder8::TrackEngine engine;
    engine.prepare(1000.0);
    std::vector<float> initial(100, 0.25f);
    engine.replaceAudio(0, initial, initial);
    engine.setTrim(0, 0.1, 0.9);
    engine.seek(0, 1.0);
    engine.setLooping(0, true);
    engine.setOverdubbing(0, true);
    // Include a seek to the exact end while capture is already active.
    engine.seek(0, 1.0);
    std::vector<float> input(240, 0.125f), leftOut(input.size()), rightOut(input.size());
    engine.process(block(input, input, leftOut, rightOut));
    require(engine.snapshot(0).length == 100 && engine.snapshot(0).trimEnd == 90
                && engine.snapshot(0).playhead == 10,
            "overdub blocks spanning multiple wraps retain the original storage and trim length");
    for (std::size_t index = 0; index < initial.size(); ++index) {
        const auto expected = index >= 10 && index < 90 ? 0.625f : 0.25f;
        require(engine.left(0)[index] == expected && engine.right(0)[index] == expected,
                "every trimmed stereo sample receives exactly three overdub passes");
    }
    engine.stopCapture(0, false);
    require(!engine.snapshot(0).playing && !engine.snapshot(0).overdubbing,
            "capture-stop without continuation also stops overdub playback");
}

void newLayersUseTheFirstTakePeriodAndCurrentPhase()
{
    recorder8::TrackEngine engine;
    engine.prepare(1000.0);
    engine.setLoopingAll(true);
    // The first recording need not be on track zero.
    engine.toggleCapture(5);
    std::vector<float> first(8, 0.125f), firstLeft(8), firstRight(8);
    engine.process(block(first, first, firstLeft, firstRight));
    engine.toggleCapture(5);
    engine.seek(5, 0.75);
    require(engine.snapshot(5).playhead == 6, "the backing loop is already partway through its cycle");
    engine.toggleCapture(1);
    require(engine.snapshot(1).length == 8 && engine.snapshot(1).playhead == 6,
            "a new layer immediately inherits the first take's period and phase");
    require(engine.snapshot(5).playhead == 6, "starting capture never restarts the backing loop");

    std::vector<float> input {1, 2, 3, 4, 5}, rightInput {-1, -2, -3, -4, -5};
    std::vector<float> leftOut(5), rightOut(5);
    engine.process(block(input, rightInput, leftOut, rightOut));
    engine.toggleCapture(1);
    require(engine.left(1) == std::vector<float>({3, 4, 5, 0, 0, 0, 1, 2})
                && engine.right(1) == std::vector<float>({-3, -4, -5, 0, 0, 0, -1, -2}),
            "a partial stereo layer is placed at the backing phase, including capture across wrap");
    require(engine.snapshot(1).playhead == 3 && engine.snapshot(5).playhead == 3,
            "stopping capture preserves phase instead of restarting the layer at zero");

    // The new track has a lower index; rendering order must not affect phase.
    std::vector<float> silence(13, 0), output(13), outputRight(13);
    for (int iteration = 0; iteration < 2000; ++iteration) {
        engine.process(block(silence, silence, output, outputRight));
        require(engine.snapshot(1).playhead == engine.snapshot(5).playhead,
                "non-divisible audio blocks never introduce drift over thousands of cycles");
    }
    require(engine.snapshot(1).length == 8, "loop playback never grows a layer");
    engine.setPlaying(1, false);
    engine.process(block(silence, silence, output, outputRight));
    engine.setPlaying(1, true);
    require(engine.snapshot(1).playhead == engine.snapshot(5).playhead,
            "resuming a stopped layer rejoins the running backing loop");

    engine.stopAll();
    engine.seekAll(0);
    engine.playAll();
    require(engine.snapshot(1).playhead == 0 && engine.snapshot(5).playhead == 0,
            "transport restart preserves the shared phase origin");
}

void additionalPassesAccumulateWithinOnePeriod()
{
    recorder8::TrackEngine engine;
    engine.prepare(1000.0);
    engine.setLoopingAll(true);
    engine.replaceAudio(0, std::vector<float>(8, 0), std::vector<float>(8, 0));
    engine.setPlaying(0, true);
    engine.seek(0, 0.75);
    engine.toggleCapture(2);
    std::vector<float> input(20, 0.25f), rightInput(20, -0.25f), output(20), outputRight(20);
    engine.process(block(input, rightInput, output, outputRight));
    require(engine.snapshot(2).recording && engine.snapshot(2).length == 8,
            "capture keeps layering past a full cycle without extending its period");
    require(output[0] == 0.25f && output[8] == 0.5f && output[16] == 0.75f,
            "earlier passes are audible while the next pass is recorded");
    engine.stopCapture(2, true);
    for (std::size_t position = 0; position < 8; ++position) {
        const float expected = position < 2 || position >= 6 ? 0.75f : 0.5f;
        require(engine.left(2)[position] == expected && engine.right(2)[position] == -expected,
                "multiple passes sum at their original stereo loop positions");
    }
    require(engine.snapshot(0).playhead == 2 && engine.snapshot(2).playhead == 2,
            "stopping in a later pass retains the shared phase");
    require(!engine.tempoAnalysis(2).envelope.empty(), "completed circular capture remains available for tempo discovery");
}

void referenceSelectionSurvivesTrimmingOverdubbingAndClearing()
{
    recorder8::TrackEngine engine;
    engine.prepare(1000.0);
    engine.setLoopingAll(true);
    engine.replaceAudio(6, std::vector<float>(16, 0), std::vector<float>(16, 0));
    engine.setTrim(6, 0.25, 0.75); // Eight-sample reference at source offset four.
    engine.replaceAudio(0, std::vector<float>(12, 0), std::vector<float>(12, 0));
    engine.setOverdubbing(6, true); // Changes content revision, not creation order.
    engine.seek(6, 0.5);
    engine.toggleCapture(2);
    require(engine.snapshot(2).length == 8 && engine.snapshot(2).playhead == 4,
            "reference selection uses creation order and the audible trimmed period, not track index or latest edit");
    engine.stopCapture(2, false);
    engine.clear(0);
    engine.clear(6);
    engine.toggleCapture(3);
    require(engine.snapshot(3).length == 8,
            "a surviving layer retains the period after the original reference is cleared");
    engine.stopAll();
    engine.clearAll();
    require(engine.snapshot(3).looping, "clearing content preserves the recorder's loop mode");
    engine.toggleCapture(3);
    std::vector<float> input(11, 0.5f), output(11), outputRight(11);
    engine.process(block(input, input, output, outputRight));
    engine.toggleCapture(3);
    require(engine.snapshot(3).length == 11, "after clearing all content a fresh first take defines a new period");
}

void savedLayerAudioKeepsItsPhaseWithoutExtraMetadata()
{
    recorder8::TrackEngine engine;
    engine.prepare(48000.0);
    engine.setLoopingAll(true);
    engine.replaceAudio(5, std::vector<float>(8, 0.125f), std::vector<float>(8, -0.125f));
    engine.setPlaying(5, true);
    engine.seek(5, 0.5);
    engine.toggleCapture(1);
    std::vector<float> input {0.25f, 0.5f, 0.75f}, output(3), outputRight(3);
    engine.process(block(input, input, output, outputRight));
    engine.stopAll();

    // Session loading imports track files in slot order, not creation order.
    recorder8::TrackEngine restored;
    restored.prepare(48000.0);
    restored.replaceAudio(1, engine.left(1), engine.right(1));
    restored.replaceAudio(5, engine.left(5), engine.right(5));
    restored.setLoopingAll(true);
    restored.seekAll(0.0);
    restored.playAll();
    engine.seekAll(0.0);
    engine.playAll();
    std::vector<float> silence(25, 0.0f), originalLeft(25), originalRight(25), restoredLeft(25), restoredRight(25);
    engine.process(block(silence, silence, originalLeft, originalRight));
    restored.process(block(silence, silence, restoredLeft, restoredRight));
    require(originalLeft == restoredLeft && originalRight == restoredRight,
            "exported/imported layer samples preserve alignment and repeated stereo playback");
    restored.toggleCapture(3);
    require(restored.snapshot(3).length == 8 && restored.snapshot(3).playhead == restored.snapshot(5).playhead,
            "new layers join the same period and phase after session reload");
}

void everyStopControlPreservesLayerTiming()
{
    for (int control = 0; control < 6; ++control) {
        recorder8::TrackEngine engine;
        engine.prepare(1000.0);
        engine.setLoopingAll(true);
        engine.replaceAudio(0, std::vector<float>(8, 0), std::vector<float>(8, 0));
        engine.selectTrack(1);
        engine.toggleCapture(1);
        std::vector<float> input(5, 0.25f), output(5), outputRight(5);
        engine.process(block(input, input, output, outputRight));
        switch (control) {
        case 0: engine.toggleCapture(1); break;
        case 1: engine.stopCapture(1, true); break;
        case 2: engine.setRecording(1, false); break;
        case 3: engine.stopAll(); break;
        case 4: engine.handleControlChange(23, 0); break;
        case 5: engine.handleProgramChange(9); break;
        }
        const auto retained = engine.left(1);
        require(!engine.snapshot(1).recording && engine.snapshot(1).length == 8
                    && engine.snapshot(1).playhead == engine.snapshot(0).playhead,
                "every stop control ends input capture immediately without changing period or phase");
        engine.process(block(input, input, output, outputRight));
        require(engine.left(1) == retained, "no further samples are captured after any stop control");
    }
}

void layerCaptureRespectsStorageAndDurationLimits()
{
    recorder8::TrackEngine engine;
    engine.prepare(1000.0);
    engine.setLoopingAll(true);
    engine.replaceAudio(0, std::vector<float>(8, 0), std::vector<float>(8, 0));
    engine.setRecordLimitSamples(7);
    require(!engine.toggleCapture(1) && engine.snapshot(1).length == 0,
            "insufficient capacity for one period cannot create a drifting partial-length loop");
    engine.setRecordLimitSamples(10);
    engine.toggleCapture(1);
    std::vector<float> input(13, 0.25f), output(13), outputRight(13);
    engine.process(block(input, input, output, outputRight));
    require(!engine.snapshot(1).recording && engine.snapshot(1).playing && engine.snapshot(1).length == 8,
            "the capture duration limit stops input while playback retains the full loop period");
    require(engine.left(1)[0] == 0.5f && engine.left(1)[1] == 0.5f && engine.left(1)[2] == 0.25f,
            "the limit counts captured samples rather than the circular playhead position");
    require(engine.snapshot(0).playhead == engine.snapshot(1).playhead,
            "auto-stop partway through a block does not interrupt shared playback timing");
}

void partialLayerEdgesAreSmoothedWithoutFadingEarlierPasses()
{
    recorder8::TrackEngine engine;
    engine.prepare(1000.0); // Five-sample edge fades.
    engine.setLoopingAll(true);
    engine.replaceAudio(0, std::vector<float>(128, 0), std::vector<float>(128, 0));
    engine.setPlaying(0, true);
    engine.seek(0, 0.25);
    engine.toggleCapture(1);
    std::vector<float> input(20, 0.25f), output(20), outputRight(20);
    engine.process(block(input, input, output, outputRight));
    engine.stopCapture(1, true);
    require(engine.left(1)[32] == 0 && engine.left(1)[51] == 0 && engine.left(1)[52] == 0,
            "partial capture fades to untouched silence even away from the loop boundary");
    require(engine.left(1)[40] == 0.25f && engine.snapshot(1).playhead == 52,
            "smoothing preserves interior audio and does not move the stop point");

    engine.clear(1);
    engine.seek(0, 0.25);
    engine.toggleCapture(1);
    std::vector<float> passes(148, 0.25f), passesOut(148), passesRight(148);
    engine.process(block(passes, passes, passesOut, passesRight));
    engine.stopCapture(1, true);
    require(engine.left(1)[51] == 0.25f && engine.left(1)[52] == 0.25f,
            "the exit fade removes only the latest contribution, preserving the earlier pass");
    require(engine.snapshot(1).length == 128 && engine.snapshot(1).playhead == engine.snapshot(0).playhead,
            "capture fades never alter the shared period or phase");
}

void mutesIndependentLayersAcrossWraps()
{
    recorder8::TrackEngine engine;
    engine.prepare(100); // A single-sample mute ramp.
    engine.setInputMonitoring(false);
    const std::vector<float> left{0.125f, 0.25f, 0.5f, 0.75f};
    const std::vector<float> right{-0.5f, -0.25f, 0.125f, 0.0f};
    engine.replaceAudio(4, left, right);
    engine.replaceAudio(7, {0.25f, 0.25f, 0.25f, 0.25f}, {0, 0, 0, 0});
    engine.setLoopingAll(true);
    engine.playAll();
    engine.setMuted(4, true);
    std::vector<float> silence(11), l(11), r(11);
    engine.process(block(silence, silence, l, r));
    require(l == std::vector<float>(11, 0.25f) && r == silence, "only the unmuted layer contributes");
    require(engine.snapshot(4).muted && engine.snapshot(4).playhead == 3, "muted layer wraps twice");
    engine.setMuted(7, true);
    engine.setMuted(4, false);
    engine.process(block(silence, silence, l, r));
    for (std::size_t i = 0; i < l.size(); ++i)
        require(l[i] == left[(3+i)%4] && r[i] == right[(3+i)%4], "unmute restores exact stereo phase");
    require(engine.left(4) == left && engine.right(4) == right, "mute preserves export audio");
    engine.setOverdubbing(4, true);
    engine.setMuted(4, true);
    std::vector<float> input(11, 0.125f);
    engine.process(block(input, input, l, r));
    require(l == silence && r == silence && engine.left(4) != left, "muted overdub records inaudibly");
}

void hourLongLoopPlaybackDoesNotGrowTrackStorage()
{
    recorder8::TrackEngine engine;
    constexpr std::size_t loopSamples = 64;
    constexpr std::size_t blockSamples = 32;
    constexpr std::size_t simulatedSampleRate = 8;
    constexpr std::size_t simulatedHourSamples = simulatedSampleRate * 60 * 60;
    engine.prepare(static_cast<double>(simulatedSampleRate));
    engine.replaceAudio(0, std::vector<float>(loopSamples, 0.25f),
                        std::vector<float>(loopSamples, -0.25f));
    engine.setLooping(0, true);
    engine.setPlaying(0, true);

    std::vector<float> silence(blockSamples, 0.0f);
    std::vector<float> leftOut(blockSamples), rightOut(blockSamples);
    for (std::size_t rendered = 0; rendered < simulatedHourSamples; rendered += blockSamples)
        engine.process(block(silence, silence, leftOut, rightOut));

    require(engine.snapshot(0).length == loopSamples,
            "an hour of loop playback does not append samples to the take");
    require(engine.left(0).size() == loopSamples && engine.right(0).size() == loopSamples,
            "long-running loop playback keeps stereo storage bounded");
}

} // namespace

int main()
{
    recordsStereoAndPlaysItBack();
    loopsAndOverdubsWithinTrim();
    canMixLoopsWithoutMonitoringLiveInput();
    stopsRecordingAtTheConfiguredTakeLength();
    preservesExactTakeLengthsAcrossStopControls();
    recordLimitIsIndependentOfExistingLoops();
    discoversTempoOnlyAfterCaptureAndOwnsItsAnalysisInput();
    tempoAnalysisStorageIsBounded();
    discoversTempoFromRhythmicAudioAndIgnoresSilenceEdges();
    midiControlsAddressTracksAndTransport();
    captureToggleRecordsOrOverdubsWithoutStoppingOtherTracks();
    restartsAllTracksAtTheirTrimmedBeginnings();
    publishesCompactIndependentStereoWaveforms();
    validatesImportsAndMakesTheirContentSeekableAndClearable();
    alignsAudioToTheGridWithSilenceWithoutDeletingSamples();
    smoothsLoopAndOneShotBoundaries();
    loopSmoothingPreservesEveryIterationAndTrimLength();
    overdubbingAcrossWrapNeverExtendsTheClip();
    newLayersUseTheFirstTakePeriodAndCurrentPhase();
    additionalPassesAccumulateWithinOnePeriod();
    referenceSelectionSurvivesTrimmingOverdubbingAndClearing();
    savedLayerAudioKeepsItsPhaseWithoutExtraMetadata();
    everyStopControlPreservesLayerTiming();
    layerCaptureRespectsStorageAndDurationLimits();
    partialLayerEdgesAreSmoothedWithoutFadingEarlierPasses();
    mutesIndependentLayersAcrossWraps();
    hourLongLoopPlaybackDoesNotGrowTrackStorage();
    std::cout << "recorder8 tests passed\n";
}
