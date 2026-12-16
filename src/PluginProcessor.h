#pragma once

#include "TrackEngine.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_osc/juce_osc.h>

#include <atomic>
#include <future>

class Recorder8AudioProcessor final
    : public juce::AudioProcessor,
      private juce::OSCReceiver::Listener<juce::OSCReceiver::MessageLoopCallback>,
      private juce::Timer {
public:
    enum class ExportQuality { wav48k, mp3_192k };

    Recorder8AudioProcessor();
    ~Recorder8AudioProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    using juce::AudioProcessor::processBlock;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override;
    void setStateInformation(const void*, int) override;

    bool exportTrack(std::size_t track, const juce::File& destination, ExportQuality quality,
                     juce::String& error, bool includeHiddenAudio = false);
    bool importTrack(std::size_t track, const juce::File& source, juce::String& error);
    recorder8::TrackEngine& engine() noexcept { return engine_; }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    void oscMessageReceived(const juce::OSCMessage&) override;
    void timerCallback() override;
    juce::AudioBuffer<float> audioAt48k(std::size_t track, bool includeHiddenAudio = false);
    bool writeWav48k(std::size_t track, const juce::File& destination, juce::String& error,
                     bool includeHiddenAudio = false);
    void applyParameterChanges();

    recorder8::TrackEngine engine_;
    mutable juce::CriticalSection engineLock_;
    // One message-thread request at a time. Only bounded work is submitted.
    struct BlockRequest {
        std::function<void()> apply;
        std::atomic<bool> done {false};
    };
    std::atomic<BlockRequest*> pendingRequest_ {nullptr};
    void atBlockBoundary(std::function<void()> apply);
    std::atomic<unsigned> missedBlocks_ {0}, overruns_ {0};
    std::atomic<bool> monitorInput_ {true};
    double blockSecondsPerSample_ = 1.0 / 48000.0;
    juce::AudioBuffer<float> inputCopy_;
    juce::AudioProcessorValueTreeState state_;
    struct Parameters {
        std::atomic<float> *track, *play, *record, *overdub, *loop, *playhead, *trimStart, *trimEnd, *clear;
    } parameters_;
    juce::OSCReceiver oscReceiver_{"recorder8 OSC"};
    juce::File stateFile_;
    std::atomic<bool> prepared_ {false};
    std::atomic<bool> callbackPriorityApplied_ {false};
    bool oscReady_ = false;
    int callbackPriority_ = 0;
    int syncSequence_ = 0;
    int appliedTrack_ = -1;
    float appliedPlayhead_ = -1.0f;
    float appliedTrimStart_ = -1.0f;
    float appliedTrimEnd_ = -1.0f;
    bool appliedPlaying_ = false;
    bool appliedRecording_ = false;
    bool appliedOverdubbing_ = false;
    bool appliedLooping_ = false;
    bool clearWasDown_ = false;
    double recordLimitSeconds_ = 300.0;
    double metronomeTempo_ = 120.0;
    double metronomeSamplesToBeat_ = 0.0;
    int signatureNumerator_ = 4;
    int signatureDenominator_ = 4;
    int countInBars_ = 1;
    int metronomeBeat_ = 0;
    bool clickEnabled_ = false;
    int clickSample_ = -1;
    void resetBeatClock();
    bool countInEnabled_ = false;
    int countInRemainingBeats_ = 0;
    bool pendingPlayAll_ = false;
    std::uint64_t beatSequence_ = 0;
    double beatPhase_ = 0.0;
    std::array<std::uint64_t, recorder8::trackCount> analysedTrackRevisions_ {};
    struct TempoResult {
        std::size_t track = 0;
        std::uint64_t revision = 0;
        std::uint64_t generation = 0;
        double tempo = 0.0;
    };
    recorder8::TempoAnalysis tempoScratch_;
    std::future<TempoResult> tempoAnalysisTask_;
    std::uint64_t tempoAnalysisGeneration_ = 0;
    double discoveredTempo_ = 0.0;

    void playAllFromBeginning();
    void stopAllTransport();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Recorder8AudioProcessor)
};
