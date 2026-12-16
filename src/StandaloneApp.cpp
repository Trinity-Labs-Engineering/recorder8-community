#if JucePlugin_Build_Standalone

#include <memory>

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>

namespace {

class Recorder8StandaloneApp final : public juce::JUCEApplication {
public:
    Recorder8StandaloneApp()
    {
        juce::PropertiesFile::Options options;
        options.applicationName = JucePlugin_Name;
        options.filenameSuffix = ".settings";
        options.osxLibrarySubFolder = "Application Support";
       #if JUCE_LINUX || JUCE_BSD
        options.folderName = "~/.config";
       #endif
        properties_.setStorageParameters(options);
    }

    const juce::String getApplicationName() override { return JucePlugin_Name; }
    const juce::String getApplicationVersion() override { return JucePlugin_VersionString; }
    bool moreThanOneInstanceAllowed() override
    {
        return juce::SystemStats::getEnvironmentVariable("RECORDER8_ALLOW_MULTIPLE_INSTANCES", "0") == "1";
    }

    void initialise(const juce::String&) override
    {
        // The generic JUCE standalone host remembers a desktop-device setup and
        // mutes plug-in inputs to prevent feedback. That turns the recorder's
        // JACK input into silence and can split its ports over two PipeWire
        // nodes. Pin both directions to the Groovebox bridge instead.
        auto* settings = properties_.getUserSettings();
        settings->setValue("shouldMuteInput", false);
        juce::XmlElement jackSetup("DEVICESETUP");
        jackSetup.setAttribute("deviceType", "JACK");
        jackSetup.setAttribute("audioInputDeviceName", "groovebox");
        jackSetup.setAttribute("audioOutputDeviceName", "groovebox");
        jackSetup.setAttribute("audioDeviceInChans", "11");
        jackSetup.setAttribute("audioDeviceOutChans", "11");
        settings->setValue("audioSetup", &jackSetup);

        constexpr juce::StandalonePluginHolder::PluginInOuts channels[] {{2, 2}};
        const juce::Array<juce::StandalonePluginHolder::PluginInOuts> channelConfig(
            channels, juce::numElementsInArray(channels));
        holder_ = std::make_unique<juce::StandalonePluginHolder>(settings, false, juce::String{},
                                                                   nullptr, channelConfig, false);
        // StandalonePluginHolder intentionally resets this value to `true` in
        // its constructor for any effect with both inputs and outputs. Do this
        // after construction so JACK samples reach the recorder processor.
        holder_->getMuteInputValue() = false;
    }

    void shutdown() override
    {
        holder_ = nullptr;
        properties_.saveIfNeeded();
    }

    void systemRequestedQuit() override { quit(); }

private:
    juce::ApplicationProperties properties_;
    std::unique_ptr<juce::StandalonePluginHolder> holder_;
};

} // namespace

JUCE_CREATE_APPLICATION_DEFINE(Recorder8StandaloneApp)

#endif
