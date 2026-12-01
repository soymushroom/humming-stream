#include "plugin_state_lock.h"

#define NOMINMAX
#include <windows.h>
#include <stdexcept>
#include <string>

namespace humming
{
PluginStateLock::PluginStateLock(const juce::File& stateFile)
{
    const auto path = stateFile.getFullPathName() + ".humming-stream.lock";
    const auto handle = CreateFileW(path.toWideCharPointer(), GENERIC_READ | GENERIC_WRITE, 0,
                                    nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        throw std::runtime_error("cannot lock plugin state file (Windows error " +
                                 std::to_string(GetLastError()) + ")");
    handle_ = handle;
}

PluginStateLock::~PluginStateLock()
{
    if (handle_) CloseHandle(static_cast<HANDLE>(handle_));
}
}
