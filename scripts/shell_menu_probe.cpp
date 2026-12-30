// Dev-only shell-menu probe (compiled by scripts\shell_menu_probe.ps1).
// Enumerates a real fixture file with a cold helper process and again with the warm helper,
// and fails if the visible top-level labels/count differ. Read-only: never invokes commands.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include <windows.h>

#include "core/platform.h"
#include "platform/shell_menu_host.h"

namespace {

bool same_labels(const std::vector<core::ShellMenuEntry>& a,
                 const std::vector<core::ShellMenuEntry>& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const core::ShellMenuEntry& x = a[i];
        const core::ShellMenuEntry& y = b[i];
        if (x.label != y.label || x.shortcut != y.shortcut || x.separator != y.separator ||
            x.enabled != y.enabled || x.checked != y.checked || x.radio != y.radio ||
            x.has_submenu != y.has_submenu || (!x.separator && x.command_id != y.command_id)) {
            std::wprintf(L"DIFF index=%zu cold=[%ls sep=%d en=%d sub=%d id=%u] "
                         L"warm=[%ls sep=%d en=%d sub=%d id=%u]\n",
                         i, x.label.c_str(), x.separator ? 1 : 0, x.enabled ? 1 : 0,
                         x.has_submenu ? 1 : 0, x.command_id, y.label.c_str(),
                         y.separator ? 1 : 0, y.enabled ? 1 : 0, y.has_submenu ? 1 : 0,
                         y.command_id);
            return false;
        }
    }
    return true;
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc >= 4 && std::wstring(argv[1]) == L"--shell-menu-host") {
        return platform::run_shell_menu_host(
            reinterpret_cast<void*>(_wcstoi64(argv[2], nullptr, 10)),
            reinterpret_cast<void*>(_wcstoi64(argv[3], nullptr, 10)));
    }
    if (argc < 2) {
        std::wprintf(L"usage: shell_menu_probe <fixture-file>\n");
        return 2;
    }
    HWND owner = CreateWindowExW(0, L"STATIC", L"probe", WS_OVERLAPPEDWINDOW, 100, 100, 800, 600,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    platform::ShellMenuHostClient client;
    std::vector<core::ShellMenuEntry> cold, warm;
    auto t0 = std::chrono::steady_clock::now();
    const bool cold_ok = client.enumerate(reinterpret_cast<uint64_t>(owner), { argv[1] }, L"", cold);
    auto t1 = std::chrono::steady_clock::now();
    const bool warm_ok = client.enumerate(reinterpret_cast<uint64_t>(owner), { argv[1] }, L"", warm);
    auto t2 = std::chrono::steady_clock::now();
    const double cold_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double warm_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
    const bool parity = cold_ok && warm_ok && same_labels(cold, warm);
    std::wprintf(L"COLD ok=%d count=%zu ms=%.1f\n", cold_ok ? 1 : 0, cold.size(), cold_ms);
    std::wprintf(L"WARM ok=%d count=%zu ms=%.1f\n", warm_ok ? 1 : 0, warm.size(), warm_ms);
    if (!parity) {
        for (const auto& e : cold)
            if (std::none_of(warm.begin(), warm.end(), [&](const auto& x) { return x.label == e.label; }))
                std::wprintf(L"COLD_ONLY %ls\n", e.label.c_str());
        for (const auto& e : warm)
            if (std::none_of(cold.begin(), cold.end(), [&](const auto& x) { return x.label == e.label; }))
                std::wprintf(L"WARM_ONLY %ls\n", e.label.c_str());
    }
    // A cold/warm parity menu with shell submenus should lazily populate at least one.
    int lazy_ok = 1;
    for (const auto& e : warm) {
        if (!e.has_submenu)
            continue;
        std::vector<core::ShellMenuEntry> children;
        const bool ok = client.enumerate_submenu({ e.menu_index }, children);
        std::wprintf(L"SUBMENU %ls ok=%d count=%zu\n", e.label.c_str(), ok ? 1 : 0, children.size());
        if (!ok || children.empty())
            lazy_ok = 0;
        break;
    }
    client.release();
    std::fflush(stdout);
    if (parity && lazy_ok)
        std::wprintf(L"PROBE_OK\n");
    else
        std::wprintf(L"PROBE_FAIL\n");
    return parity && lazy_ok ? 0 : 1;
}
