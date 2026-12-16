#include "plugin_state_coordinator.h"
#include "failure_close.h"
#include "failure_close_owner.h"
#include "close_warning.h"
#include "plugin_state_lock.h"
#include "server_composition.h"
#include "hummingbird_profile.h"
#include "local_api.h"
#include "pcm_stream.h"
#include "mcp_adapter.h"
#include <ixwebsocket/IXNetSystem.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>
#define NOMINMAX
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <new>
#include <thread>

namespace
{
static_assert(humming::PcmQueue::frames == humming::PluginRender::blockSize);
class HostApplication;
class EditorPanel final : public juce::Component
{
public:
    EditorPanel(juce::AudioProcessorEditor* editor, std::function<void()> stop)
        : editor_(editor)
    {
        addAndMakeVisible(*editor_);
        addAndMakeVisible(stop_);
        addAndMakeVisible(status_);
        addAndMakeVisible(instructions_);
        stop_.setButtonText("Stop");
        stop_.onClick = std::move(stop);
        status_.setText("Waiting for data: select Stop before saving", juce::dontSendNotification);
        instructions_.setText("Finish editing before Stop. Do not operate the plugin while saving.",
                              juce::dontSendNotification);
        setSize((std::max)(640, editor_->getWidth()), editor_->getHeight() + 64);
    }
    void resized() override
    {
        auto bounds = getLocalBounds();
        auto controls = bounds.removeFromTop(40);
        stop_.setBounds(controls.removeFromLeft(90).reduced(4));
        status_.setBounds(controls.reduced(4));
        instructions_.setBounds(bounds.removeFromTop(24).reduced(4, 0));
        editor_->setTopLeftPosition(bounds.getPosition());
    }
    void childBoundsChanged(juce::Component* child) override
    {
        if (child == editor_.get())
            setSize((std::max)(640, editor_->getWidth()), editor_->getHeight() + 64);
    }
    void setStatus(const juce::String& text) { status_.setText(text, juce::dontSendNotification); }
private:
    std::unique_ptr<juce::AudioProcessorEditor> editor_;
    juce::TextButton stop_;
    juce::Label status_;
    juce::Label instructions_;
};
class EditorWindow final : public juce::DocumentWindow
{
public:
    EditorWindow(juce::AudioProcessorEditor* editor, std::function<void()> close,
                 std::function<void()> stop = {})
        : DocumentWindow("Hummingbird setup", juce::Colours::darkgrey, closeButton),
          close_(std::move(close))
    {
        setUsingNativeTitleBar(true);
        if (stop)
        {
            panel_ = new EditorPanel(editor, std::move(stop));
            setContentOwned(panel_, true);
        }
        else setContentOwned(editor, true);
        centreWithSize(getWidth(), getHeight());
        setVisible(true);
    }
    void closeButtonPressed() override { close_(); }
    void setStatus(const juce::String& text) { if (panel_) panel_->setStatus(text); }
private:
    std::function<void()> close_;
    EditorPanel* panel_ = nullptr;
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
        bool gui = false, controlledShutdown = false;
        bool serve = args.isEmpty(), mcp = false;
        int port = 8765;
        bool portSet = false;
        juce::String path, profilePath;
        for (int i = 0; i < args.size(); ++i)
        {
            if (args[i] == "--gui") gui = true;
            else if (args[i] == "--serve") serve = true;
            else if (args[i] == "--mcp") { serve = true; mcp = true; }
            else if (args[i] == "--controlled-shutdown") controlledShutdown = true;
            else if (args[i] == "--port" && i + 1 < args.size())
            {
                const auto value = args[++i];
                if (value.isEmpty() || !value.containsOnly("0123456789") || value.length() > 5 ||
                    (port = value.getIntValue()) < 1 || port > 65535)
                { fail("invalid port"); return; }
                portSet = true;
            }
            else if (args[i] == "--plugin" && i + 1 < args.size())
            {
                if (path.isNotEmpty() || args[i + 1].isEmpty()) { fail("invalid plugin path"); return; }
                path = args[++i];
            }
            else if (args[i] == "--profile" && i + 1 < args.size())
            {
                if (profilePath.isNotEmpty() || args[i + 1].isEmpty()) { fail("invalid profile path"); return; }
                profilePath = args[++i];
            }
            else { fail("usage: humming_vst_host [--plugin <VST3 path>] [--profile <path>] [--gui] [--serve|--mcp] [--controlled-shutdown] [--port N]"); return; }
        }
        if (controlledShutdown && (!serve || mcp || gui))
        { fail("--controlled-shutdown requires --serve and cannot be combined with --gui or --mcp"); return; }
        if (mcp && !prepareMcpOutput()) { fail("cannot isolate MCP output"); return; }
#ifdef HUMMING_HOST_TESTING
        wchar_t stdoutProbe[2]{};
        if (mcp && GetEnvironmentVariableW(L"HUMMING_TEST_MCP_STDOUT_PROBE", stdoutProbe, 2))
        {
            std::fputs("mcp-stdout-probe-crt\n", stdout);
            std::fflush(stdout);
            static constexpr char message[] = "mcp-stdout-probe-win32\n";
            DWORD written = 0;
            WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), message, sizeof(message) - 1, &written, nullptr);
        }
#endif
        if (path.isEmpty())
        {
#ifdef HUMMING_TEST_DEFAULT_PLUGIN
            path = HUMMING_TEST_DEFAULT_PLUGIN;
#else
            path = "C:\\Program Files\\Common Files\\VST3\\Kontakt 8.vst3";
#endif
        }
        if (profilePath.isEmpty())
            profilePath = juce::File::getCurrentWorkingDirectory().getChildFile("vst-host-server")
                              .getChildFile("instruments").getChildFile("hummingbird.yaml").getFullPathName();
        if (portSet && !serve) { fail("--port requires --serve or --mcp"); return; }
        try
        {
            auto profile = humming::loadHummingbirdProfile(std::filesystem::path(profilePath.toWideCharPointer()));
            playbackOptions_ = humming::PlaybackRuntimeOptions{
                std::move(profile), 48000, 0, 64, 4096};
            captureGate_ = std::make_unique<humming::CaptureGate>();
        }
        catch (const std::exception& e) { fail(juce::String("invalid profile: ") + e.what()); return; }
        gui_ = gui;
        serve_ = serve;
        mcp_ = mcp;
        controlledShutdown_ = controlledShutdown;
        port_ = port;
        stateFile_ = juce::File::getCurrentWorkingDirectory().getChildFile("hummingbird_state.bin");
        try { stateLock_ = std::make_unique<humming::PluginStateLock>(stateFile_); }
        catch (const std::exception& e) { fail(juce::String(e.what())); return; }
        unsigned long recoveryError = 0;
        if (!humming::pluginStateRecoveryClear(stateFile_, recoveryError))
        {
            fail("PluginStateRecoveryRequired: " + humming::pluginStateRecoveryMessage(stateFile_, recoveryError));
            return;
        }
        try
        {
            if (!humming::validVst3HostStateFile(stateFile_))
            { fail("PluginStateError: invalid or unreadable VST3 host state; existing file preserved"); return; }
        }
        catch (const std::exception&)
        { fail("PluginStateError: cannot validate VST3 host state; existing file preserved"); return; }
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
                    std::function<void()> stop;
                    if (captureGate_) stop = [this] { captureGate_->requestStop(); };
                    window_ = std::make_unique<EditorWindow>(editor, [this] { saveAndQuit(); }, std::move(stop));
                }
                try
                {
                    if (serve_ && !ix::initNetSystem()) { fail("network initialization failed"); return; }
                    netReady_ = serve_;
                    server_ = std::make_unique<humming::ServerComposition>(
                        "score_stream.db", playbackOptions_, humming::StorageOptions{}, nullptr, captureGate_.get());
                    if (serve_) pcm_ = std::make_unique<humming::PcmQueue>();
                    render_ = std::make_unique<humming::PluginRender>(*plugin_, server_->playback(), pcm_.get());
                    render_->start();
#ifdef HUMMING_HOST_TESTING
                    wchar_t prefix[256]{};
                    if (GetEnvironmentVariableW(L"HUMMING_TEST_PREFIX", prefix, 256))
                    {
                        const std::wstring name(prefix);
                        state_ = std::make_unique<humming::PluginStateCoordinator>(*plugin_, *render_, stateFile_,
                            [name](const juce::MemoryBlock& block, const juce::File& file) {
                                const auto started = OpenEventW(EVENT_MODIFY_STATE, FALSE, (name + L"-started").c_str());
                                const auto release = OpenEventW(SYNCHRONIZE, FALSE, (name + L"-release").c_str());
                                if (!started || !release)
                                {
                                    if (started) CloseHandle(started);
                                    if (release) CloseHandle(release);
                                    return humming::PluginStateWriteResult(false);
                                }
                                const auto expected = file.getSiblingFile("humming-test-expected.bin");
                                const auto output = CreateFileW(expected.getFullPathName().toWideCharPointer(),
                                                                GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                                                FILE_ATTRIBUTE_NORMAL, nullptr);
                                DWORD written = 0;
                                const bool copied = output != INVALID_HANDLE_VALUE && block.getSize() <= MAXDWORD &&
                                    WriteFile(output, block.getData(), static_cast<DWORD>(block.getSize()), &written, nullptr) &&
                                    written == block.getSize();
                                if (output != INVALID_HANDLE_VALUE) CloseHandle(output);
                                if (!copied) { CloseHandle(started); CloseHandle(release); return humming::PluginStateWriteResult(false); }
                                SetEvent(started);
                                const auto waited = WaitForSingleObject(release, 15000);
                                CloseHandle(started);
                                CloseHandle(release);
                                if (waited != WAIT_OBJECT_0)
                                {
                                    const auto timeout = OpenEventW(EVENT_MODIFY_STATE, FALSE,
                                                                    (name + L"-timeout").c_str());
                                    if (timeout) { SetEvent(timeout); CloseHandle(timeout); }
                                }
                                wchar_t failure[2]{};
                                if (waited != WAIT_OBJECT_0 ||
                                    (GetEnvironmentVariableW(L"HUMMING_TEST_WRITE_FAILURE", failure, 2) == 1 &&
                                     failure[0] == L'1'))
                                    return humming::PluginStateWriteResult(false);
                                return humming::writeVst3HostState(block, file);
                            }, server_->playback(), captureGate_.get());
                    }
                    else if (wchar_t semaphore[256]{};
                             GetEnvironmentVariableW(L"HUMMING_TEST_MCP_WRITER_SEMAPHORE", semaphore, 256))
                    {
                        const std::wstring name(semaphore);
                        state_ = std::make_unique<humming::PluginStateCoordinator>(*plugin_, *render_, stateFile_,
                            [name](const juce::MemoryBlock& block, const juce::File& file) {
                                const auto signal = OpenSemaphoreW(SEMAPHORE_MODIFY_STATE, FALSE, name.c_str());
                                if (signal) { ReleaseSemaphore(signal, 1, nullptr); CloseHandle(signal); }
                                wchar_t failure[2]{};
                                if (GetEnvironmentVariableW(L"HUMMING_TEST_MCP_RECOVERY", failure, 2) == 1 &&
                                    failure[0] == L'1')
                                {
                                    wchar_t probe[256]{};
                                    if (GetEnvironmentVariableW(L"HUMMING_TEST_MCP_RECOVERY_PROBE", probe, 256))
                                    {
                                        const auto recovery = humming::pluginStateRecoveryPath(file);
                                        if (recovery.createDirectory().failed() ||
                                            !recovery.getChildFile("writer-marker").replaceWithText("preserve"))
                                            return humming::PluginStateWriteResult(false);
                                    }
                                    return humming::PluginStateWriteResult{
                                        false, "PluginStateRecoveryRequired", "synthetic recovery"};
                                }
                                return humming::writeVst3HostState(block, file);
                            }, server_->playback(), captureGate_.get());
                    }
                    else
#endif
                        state_ = std::make_unique<humming::PluginStateCoordinator>(
                            *plugin_, *render_, stateFile_, humming::writeVst3HostState,
                            server_->playback(), captureGate_.get());
                    if (serve_)
                    {
                        server_->commands().setPluginStateService(state_.get());
                        api_ = std::make_unique<humming::LocalApi>(server_->commands(), port_, pcm_.get());
                        if (!api_->start()) { fail("cannot bind loopback API port"); return; }
                        if (mcp_) startMcp();
                    }
                    bool monitorStatus = gui_;
#ifdef HUMMING_HOST_TESTING
                    wchar_t stopReadyName[256]{};
                    const bool testStopReady = GetEnvironmentVariableW(
                        L"HUMMING_TEST_MCP_STOP_READY_EVENT", stopReadyName, 256) > 0;
                    if (testStopReady) monitorStatus = true;
                    const std::wstring testStopReadyName(stopReadyName);
#endif
                    if (monitorStatus)
                    {
                        statusThread_ = std::thread([this
#ifdef HUMMING_HOST_TESTING
                                                    , testStopReadyName
#endif
                                                    ] {
                            while (!statusStopping_)
                            {
                                auto status = GuiStatus::checking;
                                const auto captureStatus = state_->status();
                                if (render_->failed()) status = GuiStatus::failed;
                                else if (captureStatus == humming::CaptureStatus::recoveryRequired)
                                    status = GuiStatus::recovery;
                                else if (captureStatus == humming::CaptureStatus::busy)
                                    status = GuiStatus::saving;
                                else if (captureStatus == humming::CaptureStatus::unavailable)
                                    status = GuiStatus::unavailable;
                                else if (captureGate_->stopPending()) status = GuiStatus::stopping;
                                else
                                {
                                    const auto readiness = server_->playback()->saveReadiness(false);
                                    if (readiness == humming::SaveReadiness::unavailable) status = GuiStatus::failed;
                                    else if (!server_->playback()->lastError().empty()) status = GuiStatus::playbackError;
                                    else if (readiness == humming::SaveReadiness::notStopped) status = GuiStatus::notStopped;
                                    else if (readiness == humming::SaveReadiness::ready) status = GuiStatus::ready;
                                    else status = GuiStatus::stopping;
                                }
                                guiStatus_ = status;
#ifdef HUMMING_HOST_TESTING
                                if (status == GuiStatus::ready && !testStopReadyName.empty())
                                {
                                    const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE, testStopReadyName.c_str());
                                    if (event) { SetEvent(event); CloseHandle(event); }
                                }
#endif
                                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                            }
                        });
                    }
                    startTimer(100);
                    if (!startControlledShutdown()) { fail("cannot start controlled shutdown input"); return; }
#ifdef HUMMING_HOST_TESTING
                    if (testStopReady) captureGate_->requestStop();
#endif
                }
                catch (const std::exception& e) { fail(juce::String("host initialization failed: ") + e.what()); }
            });
    }
    void systemRequestedQuit() override { saveAndQuit(); }
    void shutdown() override
    {
#ifdef HUMMING_HOST_TESTING
        pauseAtTestTeardown();
#endif
        stopTimer();
        controlledShutdownStopping_ = true;
        if (controlledShutdownThread_.joinable()) controlledShutdownThread_.join();
        statusStopping_ = true;
        if (statusThread_.joinable()) statusThread_.join();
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
        state_.reset();
        window_.reset();
        render_.reset();
        pcm_.reset();
        server_.reset();
        if (prepared_) plugin_->releaseResources();
        plugin_.reset();
        stateLock_.reset();
        if (mcpOutput_) { CloseHandle(mcpOutput_); mcpOutput_ = nullptr; }
        if (netReady_) ix::uninitNetSystem();
        if (controlledShutdownSucceeded_)
        {
            static constexpr char stopped[] = "\x1e" "HUMMING_HOST_STOPPED" "\x1f";
            static constexpr char rolledBack[] = "\x1e" "HUMMING_HOST_ROLLED_BACK" "\x1f";
            const auto* completion = controlledShutdownRolledBack_ ? rolledBack : stopped;
            const auto completionSize = static_cast<DWORD>(
                controlledShutdownRolledBack_ ? sizeof(rolledBack) - 1 : sizeof(stopped) - 1);
            if (!writeControlMessage(completion, completionSize))
                setApplicationReturnValue(1);
        }
    }
private:
    bool startControlledShutdown()
    {
        if (!controlledShutdown_) return true;
        const auto input = GetStdHandle(STD_INPUT_HANDLE);
        if (!input || input == INVALID_HANDLE_VALUE) return false;
        DWORD available = 0;
        if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr)) return false;
        controlledShutdownStopping_ = false;
        controlledShutdownThread_ = std::thread([this, input] {
            std::string command;
            const auto requestShutdown = [this](bool saveState) {
                bool expected = false;
                if (controlledShutdownAccepted_.compare_exchange_strong(expected, true))
                {
                    controlledShutdownSave_ = saveState;
                    controlledShutdownRequested_ = true;
                }
            };
            while (!controlledShutdownStopping_)
            {
                DWORD available = 0;
                if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr))
                {
                    requestShutdown(true);
                    break;
                }
                if (available == 0)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                    continue;
                }
                char buffer[128]{};
                DWORD count = 0;
                if (!ReadFile(input, buffer, std::min<DWORD>(available, static_cast<DWORD>(sizeof(buffer))),
                              &count, nullptr) || count == 0)
                {
                    requestShutdown(true);
                    break;
                }
                for (DWORD i = 0; i < count; ++i)
                {
                    if (buffer[i] == '\n')
                    {
                        if (!command.empty() && command.back() == '\r') command.pop_back();
                        if (command == "stop" || command == "rollback")
                            requestShutdown(command == "stop");
                        else if (!command.empty()) std::cerr << "unknown controlled shutdown command\n";
                        command.clear();
                    }
                    else if (command.size() < 128) command.push_back(buffer[i]);
                    else command.clear();
                }
            }
        });
        static constexpr char ready[] = "HUMMING_HOST_READY\n";
        return writeControlMessage(ready, static_cast<DWORD>(sizeof(ready) - 1));
    }

    static bool writeControlMessage(const char* message, DWORD size)
    {
        const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!output || output == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        return WriteFile(output, message, size, &written, nullptr) && written == size;
    }

#ifdef HUMMING_HOST_TESTING
    static void pauseAtTestTeardown()
    {
        wchar_t prefix[256]{};
        const auto length = GetEnvironmentVariableW(L"HUMMING_TEST_TEARDOWN_PREFIX", prefix, 256);
        if (length == 0 || length >= 256) return;
        const auto name = std::wstring(prefix);
        const auto entered = OpenEventW(EVENT_MODIFY_STATE, FALSE, (name + L"-entered").c_str());
        const auto release = OpenEventW(SYNCHRONIZE, FALSE, (name + L"-release").c_str());
        if (entered) { SetEvent(entered); CloseHandle(entered); }
        if (release)
        {
            WaitForSingleObject(release, INFINITE);
            CloseHandle(release);
        }
    }
#endif

    void fail(const juce::String& text)
    {
        std::cerr << text << '\n';
        setApplicationReturnValue(1);
        quit();
    }
    void saveAndQuit()
    {
        if (gui_ && window_ && state_ && render_)
        {
            if (guiQuitCommitted_ || guiConfirmationActive_ || warning_.active()) return;
            if (guiOwner_.active() && guiFailureMode_ && !guiOwner_.confirmationApplied())
            {
                driveGuiClose();
                if (guiQuitCommitted_ || guiConfirmationActive_ || warning_.active()) return;
                if (guiOwner_.active() && !guiOwner_.confirmationApplied()) driveGuiClose();
                if (guiQuitCommitted_ || guiConfirmationActive_ || warning_.active()) return;
            }
            if (guiOwner_.active())
            {
                if (guiFailureMode_ && guiOwner_.begin()) guiConfirmationNeeded_ = true;
            }
            else guiCloseRequested_ = true;
            driveGuiClose();
            return;
        }
        if (render_ && render_->failed())
        {
            setApplicationReturnValue(1);
            if (!failureClose_.begin(static_cast<bool>(state_))) return;
            if (state_)
                state_->finishPendingAndClose([this](const std::string& code, const std::string& message) {
                    const auto decision = failureClose_.saveFinished(code, message);
#ifdef HUMMING_HOST_TESTING
                    wchar_t prefix[256]{};
                    if (GetEnvironmentVariableW(L"HUMMING_TEST_PREFIX", prefix, 256))
                    {
                        if (code.empty())
                        {
                            const auto success = OpenEventW(EVENT_MODIFY_STATE, FALSE,
                                                            (std::wstring(prefix) + L"-success").c_str());
                            if (success) { SetEvent(success); CloseHandle(success); }
                        }
                        const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE,
                                                      (std::wstring(prefix) + L"-completed").c_str());
                        if (event) { SetEvent(event); CloseHandle(event); }
                    }
#endif
                    finishFailureClose(decision);
                });
            const auto accepted = !window_ ||
                MessageBoxW(static_cast<HWND>(window_->getWindowHandle()),
                            L"Plugin processing failed. No new state save will be started. "
                            L"An existing save will finish and may update the state file. Exit?",
                            L"Plugin processing failed", MB_OKCANCEL | MB_ICONWARNING) == IDOK;
            const auto decision = failureClose_.answer(accepted);
#ifdef HUMMING_HOST_TESTING
            wchar_t prefix[256]{};
            if (GetEnvironmentVariableW(L"HUMMING_TEST_PREFIX", prefix, 256))
            {
                const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE,
                                              (std::wstring(prefix) + L"-answered").c_str());
                if (event) { SetEvent(event); CloseHandle(event); }
            }
#endif
            finishFailureClose(decision);
#ifdef HUMMING_HOST_TESTING
            if (!accepted && decision.action == humming::FailureClose::Action::wait && prefix[0])
            {
                const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE,
                                              (std::wstring(prefix) + L"-cancel-applied").c_str());
                if (event) { SetEvent(event); CloseHandle(event); }
            }
#endif
            return;
        }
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
            else if (render_ && render_->failed()) { saveAndQuit(); return; }
            else if (controlledShutdown_) controlledShutdownSucceeded_ = true;
            quit();
        });
    }

    void startGuiClose()
    {
        if (!guiCloseRequested_ || guiReceipt_ || guiOwner_.active()) return;
        auto receipt = std::make_shared<humming::CloseReceipt>();
        const bool failed = render_->failed();
        if (!(failed ? guiOwner_.begin() : guiOwner_.beginAutomatic())) return;
        const auto operation = guiOwner_.operation();
        try
        {
            const auto mode = failed ? humming::CloseMode::finishPendingOnly : humming::CloseMode::saveAndClose;
            const auto submitted = state_->submitClose(mode, receipt, true);
            if (submitted != humming::CloseSubmit::accepted)
            {
                guiOwner_.submission(operation, false);
                return;
            }
        }
        catch (...)
        {
            guiOwner_.submission(operation, false);
            throw;
        }
        guiReceipt_ = std::move(receipt);
        guiReceiptDelivered_ = false;
        guiFailureMode_ = failed;
        guiConfirmationNeeded_ = failed;
        guiOwner_.submission(operation, true);
        if (!failed) guiOwner_.answer(guiOwner_.epoch(), true);
    }

    void signalGuiTestEvent(const wchar_t* suffix)
    {
#ifdef HUMMING_HOST_TESTING
        wchar_t prefix[256]{};
        if (GetEnvironmentVariableW(L"HUMMING_TEST_PREFIX", prefix, 256))
        {
            const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE, (std::wstring(prefix) + suffix).c_str());
            if (event) { SetEvent(event); CloseHandle(event); }
        }
#else
        (void) suffix;
#endif
    }

    void collectGuiResult()
    {
        if (!guiReceipt_ || guiReceiptDelivered_ || !guiReceipt_->ready()) return;
        const auto& result = guiReceipt_->result();
        if (!guiOwner_.acceptResult(guiOwner_.operation(),
                                    std::shared_ptr<const humming::CloseResult>(guiReceipt_, &result))) return;
        guiReceiptDelivered_ = true;
        if (result.code.empty()) signalGuiTestEvent(L"-success");
        signalGuiTestEvent(L"-completed");
    }

    void confirmGuiFailure()
    {
        if (!guiConfirmationNeeded_ || guiConfirmationActive_ || warning_.active()) return;
        const auto epoch = guiOwner_.epoch();
        guiConfirmationNeeded_ = false;
        guiConfirmationActive_ = true;
        const auto accepted =
            MessageBoxW(static_cast<HWND>(window_->getWindowHandle()),
                        L"Plugin processing failed. No new state save will be started. "
                        L"An existing save will finish and may update the state file. Exit?",
                        L"Plugin processing failed", MB_OKCANCEL | MB_ICONWARNING) == IDOK;
        guiConfirmationActive_ = false;
        if (!guiOwner_.answer(epoch, accepted)) return;
        if (!accepted) guiCloseRequested_ = false;
        guiAnswerEventPending_ = true;
        guiCancelEventPending_ = !accepted;
    }

    void driveGuiClose()
    {
        if (guiQuitCommitted_)
        {
            try { quit(); } catch (...) {}
            return;
        }
        try
        {
            startGuiClose();
            collectGuiResult();
            if (guiOwner_.active()) guiOwner_.pump();
            if (guiAnswerEventPending_ && guiOwner_.confirmationApplied())
            {
                signalGuiTestEvent(L"-answered");
                if (guiCancelEventPending_) signalGuiTestEvent(L"-cancel-applied");
                guiAnswerEventPending_ = guiCancelEventPending_ = false;
            }
            if (guiConfirmationActive_) return;

            if (guiReceipt_ && guiOwner_.active() && !guiFailureMode_ && render_->failed())
            {
                if (!guiReceipt_->ready() && !state_->suppressCloseRetry(guiReceipt_)) return;
                if (!guiOwner_.promoteToFailure(guiOwner_.operation())) return;
                guiFailureMode_ = true;
                guiConfirmationNeeded_ = guiOwner_.effect() != humming::FailureClose::Action::reportError;
            }

            if (render_->failed() && !renderFailureNotified_ && !warning_.active())
            {
                if (warning_.prepareRenderNotice(guiOwner_))
                {
                    renderFailureNotified_ = true;
                    std::cerr << "plugin processing failed; restart required; no new state save will be started; "
                                 "an existing save may still finish\n";
                }
            }
            warning_.pump(guiOwner_);
            if (warning_.takeRenderNoticeCompletion()) guiRenderNoticeSettled_ = true;

            if (!warning_.active() && guiOwner_.effect() == humming::FailureClose::Action::reportError)
            {
                guiCloseRequested_ = false;
                warning_.prepare(guiOwner_);
                warning_.pump(guiOwner_);
            }
            if (warning_.active()) return;
            if (guiConfirmationNeeded_)
            {
                confirmGuiFailure();
                return;
            }
            if (guiReceipt_ && guiOwner_.cancelledAndSettled())
            {
                if (!state_->releaseCloseSeal(guiReceipt_)) return;
                guiOwner_.clearCancelled();
                guiReceipt_.reset();
                guiReceiptDelivered_ = false;
                return;
            }
            if (guiReceipt_ && !guiOwner_.active())
            {
                if (!state_->releaseCloseSeal(guiReceipt_)) return;
                guiReceipt_.reset();
                guiReceiptDelivered_ = false;
                return;
            }
            if (guiReceipt_ && guiOwner_.effect() == humming::FailureClose::Action::quit &&
                (!render_->failed() || guiRenderNoticeSettled_))
            {
                const auto effect = guiOwner_.effectId();
                guiOwner_.claim(effect);
                if (state_->commitSealedClose(guiReceipt_, guiOwner_, guiOwner_.operation(), effect, false))
                {
                    guiQuitCommitted_ = true;
                    quit();
                }
            }
        }
        catch (...) {}
    }
    void finishFailureClose(const humming::FailureClose::Decision& decision)
    {
        if (decision.action == humming::FailureClose::Action::reportError)
        {
            std::cerr << decision.code << ": " << decision.message << '\n';
            if (window_)
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
                    "Save failed", juce::String(decision.code) + ": " + juce::String(decision.message));
            else
            {
                setApplicationReturnValue(1);
                quit();
            }
            return;
        }
        if (decision.action == humming::FailureClose::Action::quit) quit();
    }
    void finishMcpSession()
    {
        if (gui_)
        {
#ifdef HUMMING_HOST_TESTING
            wchar_t name[256]{};
            if (GetEnvironmentVariableW(L"HUMMING_TEST_MCP_EOF_EVENT", name, 256))
            {
                const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
                if (event) { SetEvent(event); CloseHandle(event); }
            }
#endif
            return;
        }
        if (!state_) { quit(); return; }
        state_->finishPendingAndClose([this](const std::string& code, const std::string& message) {
            if (!code.empty())
            {
                std::cerr << code << ": " << message << '\n';
                setApplicationReturnValue(1);
            }
            quit();
        }, true);
    }
    void timerCallback() override
    {
        if (controlledShutdownRequested_.exchange(false))
        {
            if (!captureGate_ || !server_ || !server_->playback())
            {
                fail("controlled shutdown cannot request playback stop");
                return;
            }
            if (server_->playback()->saveReadiness() != humming::SaveReadiness::ready &&
                !captureGate_->stopPending())
                captureGate_->requestStop();
            controlledShutdownWaitingForStop_ = true;
        }
        if (controlledShutdownWaitingForStop_)
        {
            if (!server_ || !server_->playback() || !render_ || render_->failed())
            {
                fail("controlled shutdown could not confirm playback stop; plugin state was not saved");
                return;
            }
            const auto readiness = server_->playback()->saveReadiness();
            if (readiness == humming::SaveReadiness::unavailable)
            {
                fail("controlled shutdown could not confirm playback stop; plugin state was not saved");
                return;
            }
            if (readiness == humming::SaveReadiness::ready && !captureGate_->stopPending())
            {
                controlledShutdownWaitingForStop_ = false;
                if (controlledShutdownSave_)
                {
                    saveAndQuit();
                    return;
                }
                if (!state_)
                {
                    fail("startup rollback cannot close plugin state");
                    return;
                }
                if (!state_->finishPendingAndClose([this](const std::string& code, const std::string& message) {
                        if (!code.empty())
                        {
                            std::cerr << code << ": " << message << '\n';
                            setApplicationReturnValue(1);
                        }
                        else
                        {
                            controlledShutdownSucceeded_ = true;
                            controlledShutdownRolledBack_ = true;
                        }
                        quit();
                    }, true))
                    fail("startup rollback could not finish pending plugin state operations");
            }
            return;
        }
#ifdef HUMMING_HOST_TESTING
        wchar_t exitEvent[256]{};
        if (GetEnvironmentVariableW(L"HUMMING_TEST_EXIT_EVENT", exitEvent, 256))
        {
            const auto event = OpenEventW(SYNCHRONIZE, FALSE, exitEvent);
            if (event)
            {
                const bool requested = WaitForSingleObject(event, 0) == WAIT_OBJECT_0;
                CloseHandle(event);
                if (requested) { quit(); return; }
            }
        }
#endif
        if (gui_ && window_ && state_ && render_)
        {
            if (captureGate_)
            {
                switch (guiStatus_.load())
                {
                    case GuiStatus::notStopped: window_->setStatus("Not stopped: select Stop before saving"); break;
                    case GuiStatus::stopping: window_->setStatus("Stopping"); break;
                    case GuiStatus::ready: window_->setStatus("Ready to save (rechecked on save)"); break;
                    case GuiStatus::failed: window_->setStatus("Processing failed: restart required"); break;
                    case GuiStatus::playbackError: window_->setStatus("Playback error: stop or inspect playback status"); break;
                    case GuiStatus::recovery: window_->setStatus("Recovery required before saving"); break;
                    case GuiStatus::saving: window_->setStatus("Saving: do not operate the plugin"); break;
                    case GuiStatus::unavailable: window_->setStatus("Saving unavailable"); break;
                    default: window_->setStatus("Checking save readiness"); break;
                }
#ifdef HUMMING_HOST_TESTING
                wchar_t readyName[256]{};
                if (guiStatus_.load() == GuiStatus::ready &&
                    GetEnvironmentVariableW(L"HUMMING_TEST_GUI_READY_EVENT", readyName, 256))
                {
                    const auto ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, readyName);
                    if (ready) { SetEvent(ready); CloseHandle(ready); }
                }
                wchar_t recoveryName[256]{};
                if (guiStatus_.load() == GuiStatus::recovery &&
                    GetEnvironmentVariableW(L"HUMMING_TEST_GUI_RECOVERY_EVENT", recoveryName, 256))
                {
                    const auto recovery = OpenEventW(EVENT_MODIFY_STATE, FALSE, recoveryName);
                    if (recovery) { SetEvent(recovery); CloseHandle(recovery); }
                }
#endif
            }
            driveGuiClose();
            return;
        }
        if (render_->failed() && !renderFailureNotified_)
        {
            renderFailureNotified_ = true;
            std::cerr << "plugin processing failed; restart required; no new state save will be started; "
                         "an existing save may still finish\n";
            if (window_)
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
                    "Plugin processing failed", "Processing could not be confirmed. Restart required. "
                    "No new save will be started; an existing save may still finish.");
        }
    }
    bool prepareMcpOutput()
    {
        const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
        const int stdoutFd = _fileno(stdout), stderrFd = _fileno(stderr);
        if (!output || output == INVALID_HANDLE_VALUE || stdoutFd < 0 ||
            !DuplicateHandle(GetCurrentProcess(), output, GetCurrentProcess(), &mcpOutput_,
                             0, FALSE, DUPLICATE_SAME_ACCESS))
            return false;
        const auto errorHandle = stderrFd >= 0
            ? reinterpret_cast<HANDLE>(_get_osfhandle(stderrFd)) : INVALID_HANDLE_VALUE;
        using CompareHandles = BOOL (WINAPI*)(HANDLE, HANDLE);
        const auto compare = reinterpret_cast<CompareHandles>(
            GetProcAddress(GetModuleHandleW(L"KernelBase.dll"), "CompareObjectHandles"));
        const bool same = errorHandle == output ||
            (compare && errorHandle != INVALID_HANDLE_VALUE && compare(output, errorHandle));
        const bool needSink = !compare || same || stderrFd < 0 || !errorHandle || errorHandle == INVALID_HANDLE_VALUE;
        const int sink = needSink ? _open("NUL", _O_WRONLY | _O_BINARY) : -1;
        const int destination = needSink ? sink : stderrFd;
        std::fflush(stdout);
        const bool ok = destination >= 0 && _dup2(destination, stdoutFd) == 0 &&
            SetStdHandle(STD_OUTPUT_HANDLE, reinterpret_cast<HANDLE>(_get_osfhandle(stdoutFd)));
        if (sink >= 0) _close(sink);
        return ok;
    }

    void startMcp()
    {
        mcpThread_ = std::thread([this] {
            bool failed = false;
            const HANDLE output = mcpOutput_;
#ifdef HUMMING_HOST_TESTING
            wchar_t recoveryProbe[256]{};
            const bool probeRecovery = GetEnvironmentVariableW(L"HUMMING_TEST_MCP_RECOVERY_PROBE", recoveryProbe, 256) > 0;
            if (probeRecovery)
            {
                const std::wstring name(recoveryProbe);
                humming::setResultExceptionHookForTest([name] {
                    const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE, (name + L"-exception").c_str());
                    if (event) { SetEvent(event); CloseHandle(event); }
                    throw std::bad_alloc();
                });
            }
#endif
            try
            {
                humming::McpAdapter adapter(server_->commands());
                const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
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
                        DWORD writeSize = static_cast<DWORD>(response->size() + 1);
#ifdef HUMMING_HOST_TESTING
                        wchar_t fault[2]{};
                        if (GetEnvironmentVariableW(L"HUMMING_TEST_MCP_RESPONSE_FAILURE", fault, 2) == 1)
                        {
                            if (fault[0] == L'1' && !probeRecovery) throw std::bad_alloc();
                            if (fault[0] == L'2') writeSize = 1;
                        }
#endif
                        *response += '\n';
                        DWORD written = 0;
                        if (!WriteFile(output, response->data(), writeSize, &written, nullptr) ||
                            written != response->size()) { failed = true; break; }
                    }
                    line.clear();
                }
            }
            catch (...) { failed = true; }
#ifdef HUMMING_HOST_TESTING
            if (failed && probeRecovery)
            {
                humming::setResultExceptionHookForTest({});
                try { state_->save(); }
                catch (const humming::ScoreError& error)
                {
                    if (error.code == "PluginStateRecoveryRequired")
                    {
                        const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE, recoveryProbe);
                        if (event) { SetEvent(event); CloseHandle(event); }
                    }
                }
                catch (...) {}
            }
#endif
            if (failed && output && output != INVALID_HANDLE_VALUE)
            {
                const int stdoutFd = _fileno(stdout), stderrFd = _fileno(stderr);
                const auto stderrHandle = stderrFd >= 0
                    ? reinterpret_cast<HANDLE>(_get_osfhandle(stderrFd)) : INVALID_HANDLE_VALUE;
                using CompareHandles = BOOL (WINAPI*)(HANDLE, HANDLE);
                const auto compare = reinterpret_cast<CompareHandles>(
                    GetProcAddress(GetModuleHandleW(L"KernelBase.dll"), "CompareObjectHandles"));
                const bool stderrShares = stderrFd >= 0 && (!compare || stderrHandle == output ||
                    (stderrHandle != INVALID_HANDLE_VALUE && compare(output, stderrHandle)));
                const int sink = _open("NUL", _O_WRONLY | _O_BINARY);
                if (sink >= 0)
                {
                    SetStdHandle(STD_OUTPUT_HANDLE, nullptr);
                    bool safe = true;
                    if (stderrShares)
                    {
                        safe = _dup2(sink, stderrFd) == 0;
                        if (safe) SetStdHandle(STD_ERROR_HANDLE, reinterpret_cast<HANDLE>(_get_osfhandle(stderrFd)));
                    }
                    if (safe && stdoutFd >= 0)
                    {
                        safe = _dup2(sink, stdoutFd) == 0;
                        if (safe) SetStdHandle(STD_OUTPUT_HANDLE, reinterpret_cast<HANDLE>(_get_osfhandle(stdoutFd)));
                    }
                    _close(sink);
                }
                CloseHandle(output);
                mcpOutput_ = nullptr;
            }
#ifdef HUMMING_HOST_TESTING
            wchar_t streamEvent[256]{};
            wchar_t separateError[2]{};
            const bool separate = GetEnvironmentVariableW(L"HUMMING_TEST_MCP_SEPARATE_ERROR", separateError, 2) == 1 &&
                                  separateError[0] == L'1';
            constexpr char marker[] = "separate-stderr-intact";
            if (failed && GetEnvironmentVariableW(L"HUMMING_TEST_MCP_STREAM_EVENT", streamEvent, 256) &&
                _fileno(stdout) >= 0 && _fileno(stderr) >= 0 &&
                GetFileType(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stdout)))) == FILE_TYPE_CHAR &&
                GetFileType(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stderr)))) ==
                    (separate ? FILE_TYPE_PIPE : FILE_TYPE_CHAR) &&
                (!separate || _write(_fileno(stderr), marker, sizeof(marker) - 1) == sizeof(marker) - 1))
            {
                const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE, streamEvent);
                if (event) { SetEvent(event); CloseHandle(event); }
            }
#endif
            if (!stoppingMcp_ && !failed)
            {
                try
                {
                    juce::MessageManager::callAsync([] {
                        if (auto* app = dynamic_cast<HostApplication*>(juce::JUCEApplicationBase::getInstance()))
                            app->finishMcpSession();
                    });
                }
                catch (...) {}
            }
            mcpDone_ = true;
        });
    }
    bool gui_ = false;
    bool prepared_ = false;
    bool renderFailureNotified_ = false;
    humming::FailureClose failureClose_;
    humming::FailureCloseOwner guiOwner_;
    humming::CloseWarning warning_;
    std::shared_ptr<humming::CloseReceipt> guiReceipt_;
    bool guiCloseRequested_ = false, guiReceiptDelivered_ = false, guiFailureMode_ = false;
    bool guiConfirmationNeeded_ = false, guiConfirmationActive_ = false;
    bool guiAnswerEventPending_ = false, guiCancelEventPending_ = false;
    bool guiRenderNoticeSettled_ = false, guiQuitCommitted_ = false;
    bool serve_ = false, mcp_ = false, netReady_ = false, controlledShutdown_ = false;
    bool controlledShutdownSucceeded_ = false, controlledShutdownRolledBack_ = false;
    std::atomic<bool> controlledShutdownStopping_{false}, controlledShutdownRequested_{false};
    std::atomic<bool> controlledShutdownAccepted_{false};
    std::atomic<bool> controlledShutdownSave_{true};
    bool controlledShutdownWaitingForStop_ = false;
    std::thread controlledShutdownThread_;
    enum class GuiStatus { checking, notStopped, stopping, ready, failed, playbackError, recovery, saving, unavailable };
    std::atomic<GuiStatus> guiStatus_{GuiStatus::checking};
    std::atomic<bool> statusStopping_{false};
    std::thread statusThread_;
    int port_ = 8765;
    HANDLE mcpOutput_ = nullptr;
    std::atomic<bool> stoppingMcp_{false}, mcpDone_{false};
    std::thread mcpThread_;
    juce::File stateFile_;
    std::unique_ptr<humming::PluginStateLock> stateLock_;
    juce::AudioPluginFormatManager formats_;
    std::unique_ptr<juce::AudioPluginInstance> plugin_;
    std::unique_ptr<EditorWindow> window_;
    std::optional<humming::PlaybackRuntimeOptions> playbackOptions_;
    std::unique_ptr<humming::CaptureGate> captureGate_;
    std::unique_ptr<humming::ServerComposition> server_;
    std::unique_ptr<humming::PcmQueue> pcm_;
    std::unique_ptr<humming::PluginRender> render_;
    std::unique_ptr<humming::PluginStateCoordinator> state_;
    std::unique_ptr<humming::LocalApi> api_;
};
}

START_JUCE_APPLICATION(HostApplication)
