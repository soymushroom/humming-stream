#define NOMINMAX
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace
{
bool rejected(const std::wstring& host, const std::wstring& plugin,
              const std::filesystem::path& cwd, const std::wstring& option)
{
    auto command = L"\"" + host + L"\" --plugin \"" + plugin + L"\" " + option;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                        nullptr, cwd.c_str(), &startup, &process)) return false;
    bool ok = WaitForSingleObject(process.hProcess, 15000) == WAIT_OBJECT_0;
    if (!ok)
    {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
    }
    DWORD code = 0;
    ok &= GetExitCodeProcess(process.hProcess, &code) && code != 0;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    std::ifstream input(cwd / L"hummingbird_state.bin", std::ios::binary);
    const std::string contents{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    return ok && contents == "untouched" && !std::filesystem::exists(cwd / L"score_stream.db");
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3) return 1;
    const auto cwd = std::filesystem::current_path() /
        (L"profile-host-" + std::to_wstring(GetCurrentProcessId()));
    if (!std::filesystem::create_directory(cwd)) return 1;
    { std::ofstream out(cwd / L"hummingbird_state.bin", std::ios::binary); out << "untouched"; }
    { std::ofstream out(cwd / L"bad.yaml", std::ios::binary); out << "invalid: ["; }
    const bool ok = rejected(argv[1], argv[2], cwd, L"") &&
                    rejected(argv[1], argv[2], cwd, L"--profile missing.yaml") &&
                    rejected(argv[1], argv[2], cwd, L"--profile bad.yaml") &&
                    rejected(argv[1], argv[2], cwd, L"--profile \"\"");
    std::filesystem::remove(cwd / L"hummingbird_state.bin");
    std::filesystem::remove(cwd / L"bad.yaml");
    std::filesystem::remove(cwd);
    if (!ok) std::cerr << "invalid profile modified state or allowed startup\n";
    return ok ? 0 : 1;
}
