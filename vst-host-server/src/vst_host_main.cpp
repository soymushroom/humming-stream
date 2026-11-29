#include "plugin_state.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <iostream>

namespace
{
class HostApplication;
class EditorWindow final : public juce::DocumentWindow
{
public:
    EditorWindow(juce::AudioProcessorEditor* editor, std::function<void()> close)
        : DocumentWindow("Hummingbird setup", juce::Colours::darkgrey, closeButton),
          close_(std::move(close))
    {
        setUsingNativeTitleBar(true);
        setContentOwned(editor, true);
        centreWithSize(getWidth(), getHeight());
        setVisible(true);
    }
    void closeButtonPressed() override { close_(); }
private:
    std::function<void()> close_;
};

class HostApplication final : public juce::JUCEApplication, private juce::Timer
{
public:
    const juce::String getApplicationName() override { return "Humming VST host"; }
    const juce::String getApplicationVersion() override { return "0.1"; }
    bool moreThanOneInstanceAllowed() override { return true; }

    void initialise(const juce::String&) override
    {
        auto args = juce::JUCEApplicationBase::getCommandLineParameterArray();
        bool gui = false;
        juce::String path;
        for (int i = 0; i < args.size(); ++i)
        {
            if (args[i] == "--gui") gui = true;
            else if (args[i] == "--plugin" && i + 1 < args.size()) path = args[++i];
            else { fail("usage: humming_vst_host --plugin <VST3 path> [--gui]"); return; }
        }
        if (path.isEmpty()) { fail("an explicit --plugin path is required"); return; }
        gui_ = gui;
        stateFile_ = juce::File::getCurrentWorkingDirectory().getChildFile("hummingbird_state.bin");
        formats_.addFormat(new juce::VST3PluginFormat());
        juce::OwnedArray<juce::PluginDescription> types;
        formats_.getFormat(0)->findAllTypesForFile(types, path);
        if (types.size() != 1) { fail("VST3 path must contain exactly one plugin"); return; }
        formats_.createPluginInstanceAsync(*types[0], humming::PluginRender::sampleRate,
            humming::PluginRender::blockSize,
            [this](std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String& error) {
                if (!instance) { fail("plugin creation failed: " + error); return; }
                plugin_ = std::move(instance);
                plugin_->setRateAndBufferSizeDetails(humming::PluginRender::sampleRate, humming::PluginRender::blockSize);
                if (!humming::restorePluginState(*plugin_, stateFile_))
                { fail("cannot read plugin state"); return; }
                plugin_->prepareToPlay(humming::PluginRender::sampleRate, humming::PluginRender::blockSize);
                prepared_ = true;
                if (gui_)
                {
                    auto* editor = plugin_->createEditorIfNeeded();
                    if (!editor) { fail("plugin has no editor"); return; }
                    window_ = std::make_unique<EditorWindow>(editor, [this] { saveAndQuit(); });
                }
                render_ = std::make_unique<humming::PluginRender>(*plugin_);
                render_->start();
                startTimer(100);
            });
    }
    void systemRequestedQuit() override { saveAndQuit(); }
    void shutdown() override
    {
        stopTimer();
        if (render_) render_->stop();
        window_.reset();
        if (prepared_) plugin_->releaseResources();
        render_.reset();
        plugin_.reset();
    }
private:
    void fail(const juce::String& text)
    {
        std::cerr << text << '\n';
        setApplicationReturnValue(1);
        quit();
    }
    void saveAndQuit()
    {
        if (!render_) { quit(); return; }
        saving_ = true;
        render_->requestSuspend();
        startTimer(10);
    }
    void timerCallback() override
    {
        if (render_->failed()) { fail("render timer failed"); return; }
        if (!saving_) return;
        if (!render_->suspended()) return;
        stopTimer();
        if (!humming::savePluginState(*plugin_, stateFile_, *render_))
        {
            std::cerr << "cannot save plugin state\n";
            setApplicationReturnValue(1);
        }
        quit();
    }
    bool gui_ = false;
    bool prepared_ = false;
    bool saving_ = false;
    juce::File stateFile_;
    juce::AudioPluginFormatManager formats_;
    std::unique_ptr<juce::AudioPluginInstance> plugin_;
    std::unique_ptr<EditorWindow> window_;
    std::unique_ptr<humming::PluginRender> render_;
};
}

START_JUCE_APPLICATION(HostApplication)
