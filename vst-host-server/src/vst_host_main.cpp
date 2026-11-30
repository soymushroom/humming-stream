#include "plugin_state_coordinator.h"
#include "plugin_state_lock.h"
#include "server_composition.h"
#include "local_api.h"
#include "mcp_adapter.h"
#include <ixwebsocket/IXNetSystem.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>
#define NOMINMAX
#include <windows.h>
#include <atomic>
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
        bool serve = false, mcp = false;
        int port = 8765;
        bool portSet = false;
        juce::String path;
        for (int i = 0; i < args.size(); ++i)
        {
            if (args[i] == "--gui") gui = true;
            else if (args[i] == "--serve") serve = true;
            else if (args[i] == "--mcp") { serve = true; mcp = true; }
            else if (args[i] == "--port" && i + 1 < args.size())
            {
                const auto value = args[++i];
                if (value.isEmpty() || !value.containsOnly("0123456789") || value.length() > 5 ||
                    (port = value.getIntValue()) < 1 || port > 65535)
                { fail("invalid port"); return; }
                portSet = true;
            }
            else if (args[i] == "--plugin" && i + 1 < args.size()) path = args[++i];
            else { fail("usage: humming_vst_host --plugin <VST3 path> [--gui] [--serve|--mcp] [--port N]"); return; }
        }
        if (path.isEmpty()) { fail("an explicit --plugin path is required"); return; }
        if (portSet && !serve) { fail("--port requires --serve or --mcp"); return; }
        gui_ = gui;
        serve_ = serve;
        mcp_ = mcp;
        port_ = port;
        stateFile_ = juce::File::getCurrentWorkingDirectory().getChildFile("hummingbird_state.bin");
        try { stateLock_ = std::make_unique<humming::PluginStateLock>(stateFile_); }
        catch (const std::exception& e) { fail(juce::String(e.what())); return; }
        unsigned long recoveryError = 0;
        if (!humming::pluginStateRecoveryClear(stateFile_, recoveryError))
        {
            fail("PluginStateRecoveryRequired: inspect and preserve " +
                 humming::pluginStateRecoveryPath(stateFile_).getFullPathName() +
                 " (Windows error " + juce::String(static_cast<juce::int64>(recoveryError)) + ")");
            return;
        }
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
                try
                {
                    if (serve_ && !ix::initNetSystem()) { fail("network initialization failed"); return; }
                    netReady_ = serve_;
                    if (serve_) server_ = std::make_unique<humming::ServerComposition>("score_stream.db");
                    render_ = std::make_unique<humming::PluginRender>(*plugin_, server_ ? server_->playback() : nullptr);
                    render_->start();
                    state_ = std::make_unique<humming::PluginStateCoordinator>(*plugin_, *render_, stateFile_);
                    if (serve_)
                    {
                        server_->commands().setPluginStateService(state_.get());
                        api_ = std::make_unique<humming::LocalApi>(server_->commands(), port_);
                        if (!api_->start()) { fail("cannot bind loopback API port"); return; }
                        if (mcp_) startMcp();
                    }
                    startTimer(100);
                }
                catch (const std::exception& e) { fail(juce::String("host initialization failed: ") + e.what()); }
            });
    }
    void systemRequestedQuit() override { saveAndQuit(); }
    void shutdown() override
    {
        stopTimer();
        if (state_) state_->shutdown();
        stoppingMcp_ = true;
        if (api_) api_->stop();
        if (mcpThread_.joinable())
        {
            while (!mcpDone_)
            {
                CancelSynchronousIo(static_cast<HANDLE>(mcpThread_.native_handle()));
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            mcpThread_.join();
        }
        api_.reset();
        if (render_) render_->stop();
        server_.reset();
        state_.reset();
        window_.reset();
        if (prepared_) plugin_->releaseResources();
        render_.reset();
        plugin_.reset();
        stateLock_.reset();
        if (netReady_) ix::uninitNetSystem();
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
        if (!state_) { quit(); return; }
        state_->saveAndClose([this](const std::string& code, const std::string& message) {
            if (!code.empty())
            {
                std::cerr << code << ": " << message << '\n';
                if (window_)
                {
                    juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
                                                           "Save failed",
                                                           juce::String(code) + ": " + juce::String(message));
                    return;
                }
                setApplicationReturnValue(1);
            }
            quit();
        });
    }
    void timerCallback() override
    {
        if (render_->failed()) { fail("render timer failed"); return; }
    }
    void startMcp()
    {
        mcpThread_ = std::thread([this] {
            humming::McpAdapter adapter(server_->commands());
            const HANDLE input = GetStdHandle(STD_INPUT_HANDLE), output = GetStdHandle(STD_OUTPUT_HANDLE);
            std::string line;
            char byte;
            DWORD count = 0;
            while (!stoppingMcp_ && input != INVALID_HANDLE_VALUE && input &&
                   ReadFile(input, &byte, 1, &count, nullptr) && count == 1)
            {
                if (byte != '\n')
                {
                    if (line.size() <= 1024 * 1024) line += byte;
                    continue;
                }
                if (auto response = adapter.handleLine(line))
                {
                    *response += '\n';
                    DWORD written = 0;
                    if (!WriteFile(output, response->data(), static_cast<DWORD>(response->size()), &written, nullptr) ||
                        written != response->size()) break;
                }
                line.clear();
            }
            if (!stoppingMcp_)
                juce::MessageManager::callAsync([] {
                    if (auto* app = dynamic_cast<HostApplication*>(juce::JUCEApplicationBase::getInstance()))
                        app->saveAndQuit();
                });
            mcpDone_ = true;
        });
    }
    bool gui_ = false;
    bool prepared_ = false;
    bool serve_ = false, mcp_ = false, netReady_ = false;
    int port_ = 8765;
    std::atomic<bool> stoppingMcp_{false}, mcpDone_{false};
    std::thread mcpThread_;
    juce::File stateFile_;
    std::unique_ptr<humming::PluginStateLock> stateLock_;
    juce::AudioPluginFormatManager formats_;
    std::unique_ptr<juce::AudioPluginInstance> plugin_;
    std::unique_ptr<EditorWindow> window_;
    std::unique_ptr<humming::PluginRender> render_;
    std::unique_ptr<humming::PluginStateCoordinator> state_;
    std::unique_ptr<humming::ServerComposition> server_;
    std::unique_ptr<humming::LocalApi> api_;
};
}

START_JUCE_APPLICATION(HostApplication)
