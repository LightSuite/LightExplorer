// Dev-only shell-menu probe (compiled by scripts\shell_menu_probe.ps1).
// Measures cold/warm/prewarm/hover/background/contention/submenu timings and per-stage breakdown.
// Read-only: never invokes commands.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include <windows.h>

#include "core/platform.h"
#include "platform/shell_menu_host.h"

namespace {

using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

bool same_labels(const std::vector<core::ShellMenuEntry>& a,
                 const std::vector<core::ShellMenuEntry>& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const core::ShellMenuEntry& x = a[i];
        const core::ShellMenuEntry& y = b[i];
        // Command ids of lazy shell extensions may shift between independent QueryContextMenu
        // sessions; parity checks the visible label/flags/submenu shape (invoke uses the id from
        // the session that produced the entries).
        if (x.label != y.label || x.shortcut != y.shortcut || x.separator != y.separator ||
            x.enabled != y.enabled || x.checked != y.checked || x.radio != y.radio ||
            x.has_submenu != y.has_submenu) {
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

void print_timings(const wchar_t* tag, const core::ShellMenuTimings& t)
{
    std::wprintf(L"%ls_BREAKDOWN spawn=%.2f owner=%.2f query=%.2f walk=%.2f icon=%.2f "
                 L"pipe=%.2f decode=%.2f host=%.2f total=%.2f submenu_host=%.2f submenu_total=%.2f\n",
                 tag, t.spawn_us / 1000.0, t.owner_us / 1000.0, t.query_us / 1000.0,
                 t.walk_us / 1000.0, t.icon_us / 1000.0, t.pipe_us / 1000.0,
                 t.decode_us / 1000.0, t.host_total_us / 1000.0, t.total_us / 1000.0,
                 t.submenu_host_us / 1000.0, t.submenu_total_us / 1000.0);
}

double wait_prefetch_ready(platform::ShellMenuHostClient& client, int timeout_ms)
{
    const auto t0 = Clock::now();
    while (ms_since(t0) < timeout_ms) {
        if (client.prefetch_ready())
            break;
        Sleep(2);
    }
    return ms_since(t0);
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
    const std::wstring fixture = argv[1];
    const size_t slash = fixture.find_last_of(L"\\/");
    const std::wstring parent = slash == std::wstring::npos ? L"" : fixture.substr(0, slash);
    HWND owner = CreateWindowExW(0, L"STATIC", L"probe", WS_OVERLAPPEDWINDOW, 100, 100, 800, 600,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    const uint64_t owner_hwnd = reinterpret_cast<uint64_t>(owner);

    // --- cold / warm / submenu baseline ------------------------------------------------
    platform::ShellMenuHostClient client;
    std::vector<core::ShellMenuEntry> cold, warm;
    auto t0 = Clock::now();
    const bool cold_ok = client.enumerate(owner_hwnd, { fixture }, L"", cold);
    const double cold_ms = ms_since(t0);
    const core::ShellMenuTimings cold_t = client.last_timings();
    auto t1 = Clock::now();
    const bool warm_ok = client.enumerate(owner_hwnd, { fixture }, L"", warm);
    const double warm_ms = ms_since(t1);
    const core::ShellMenuTimings warm_t = client.last_timings();
    const bool parity = cold_ok && warm_ok && same_labels(cold, warm);
    std::wprintf(L"COLD ok=%d count=%zu ms=%.2f\n", cold_ok ? 1 : 0, cold.size(), cold_ms);
    print_timings(L"COLD", cold_t);
    std::wprintf(L"WARM ok=%d count=%zu ms=%.2f\n", warm_ok ? 1 : 0, warm.size(), warm_ms);
    print_timings(L"WARM", warm_t);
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
    double submenu_ms = 0.0;
    for (const auto& e : warm) {
        if (!e.has_submenu)
            continue;
        std::vector<core::ShellMenuEntry> children;
        const auto ts = Clock::now();
        const bool ok = client.enumerate_submenu({ e.menu_index }, children);
        submenu_ms = ms_since(ts);
        std::wprintf(L"SUBMENU %ls ok=%d count=%zu ms=%.2f\n", e.label.c_str(), ok ? 1 : 0,
                     children.size(), submenu_ms);
        if (!ok || children.empty())
            lazy_ok = 0;
        break;
    }
    print_timings(L"SUBMENU", client.last_timings());
    client.release();

    // --- prewarm (startup prefetch target, first right-click ~1 s later) ----------------
    platform::ShellMenuHostClient pre;
    pre.prefetch(owner_hwnd, { fixture }, L"", 0, true, 0);
    const double pre_ready_ms = wait_prefetch_ready(pre, 4000);
    Sleep(1000);
    std::vector<core::ShellMenuEntry> prewarmed;
    const auto tp = Clock::now();
    const bool pre_ok = pre.enumerate(owner_hwnd, { fixture }, L"", prewarmed);
    const double pre_ms = ms_since(tp);
    const bool pre_hit = pre.last_enumerate_from_cache();
    const bool pre_parity = pre_ok && pre_hit && same_labels(prewarmed, warm);
    std::wprintf(L"PREWARM ready_ms=%.2f ok=%d hit=%d count=%zu ms=%.2f\n", pre_ready_ms,
                 pre_ok ? 1 : 0, pre_hit ? 1 : 0, prewarmed.size(), pre_ms);
    print_timings(L"PREWARM", pre.last_timings());
    pre.release();
    // Warm selected target (helper already warm in this client after prewarm).
    pre.prefetch(owner_hwnd, { fixture }, parent, 0, false, 0);
    const double sel_ready_ms = wait_prefetch_ready(pre, 3000);
    std::vector<core::ShellMenuEntry> sel_out;
    const auto ts0 = Clock::now();
    const bool sel_ok = pre.enumerate(owner_hwnd, { fixture }, parent, sel_out, false, 0);
    const double sel_ms = ms_since(ts0);
    const bool sel_hit = pre.last_enumerate_from_cache();
    std::wprintf(L"SELECTED ready_ms=%.2f ok=%d hit=%d count=%zu ms=%.2f\n", sel_ready_ms,
                 sel_ok ? 1 : 0, sel_hit ? 1 : 0, sel_out.size(), sel_ms);
    pre.release();
    // Warm hover target with the real 90 ms debounce on the warm helper.
    pre.prefetch(owner_hwnd, { fixture }, parent, 90, false, 0);
    const double hov_warm_ready_ms = wait_prefetch_ready(pre, 3000);
    std::vector<core::ShellMenuEntry> hovw_out;
    const auto thw = Clock::now();
    const bool hovw_ok = pre.enumerate(owner_hwnd, { fixture }, parent, hovw_out, false, 0);
    const double hovw_ms = ms_since(thw);
    const bool hovw_hit = pre.last_enumerate_from_cache();
    std::wprintf(L"HOVER_WARM ready_ms=%.2f ok=%d hit=%d count=%zu ms=%.2f\n", hov_warm_ready_ms,
                 hovw_ok ? 1 : 0, hovw_hit ? 1 : 0, hovw_out.size(), hovw_ms);
    pre.release();

    // --- hover (debounced 90 ms hover-prefetch, modern no-shell-icons) ------------------
    platform::ShellMenuHostClient hover;
    const auto th0 = Clock::now();
    hover.prefetch(owner_hwnd, { fixture }, parent, 90, false, 0);
    const double hover_ready_ms = wait_prefetch_ready(hover, 4000);
    std::vector<core::ShellMenuEntry> hovered;
    const auto th = Clock::now();
    const bool hover_ok = hover.enumerate(owner_hwnd, { fixture }, parent, hovered, false, 0);
    const double hover_ms = ms_since(th);
    const bool hover_hit = hover.last_enumerate_from_cache();
    std::wprintf(L"HOVER ready_ms=%.2f ok=%d hit=%d count=%zu ms=%.2f\n", hover_ready_ms,
                 hover_ok ? 1 : 0, hover_hit ? 1 : 0, hovered.size(), hover_ms);
    hover.release();

    // --- background (folder background prefetch) ----------------------------------------
    platform::ShellMenuHostClient bg;
    bg.prefetch(owner_hwnd, {}, parent, 0, false, 0);
    const double bg_ready_ms = wait_prefetch_ready(bg, 4000);
    std::vector<core::ShellMenuEntry> bg_entries;
    const auto tb = Clock::now();
    const bool bg_ok = bg.enumerate(owner_hwnd, {}, parent, bg_entries, false, 0);
    const double bg_ms = ms_since(tb);
    const bool bg_hit = bg.last_enumerate_from_cache();
    std::wprintf(L"BACKGROUND ready_ms=%.2f ok=%d hit=%d count=%zu ms=%.2f\n", bg_ready_ms,
                 bg_ok ? 1 : 0, bg_hit ? 1 : 0, bg_entries.size(), bg_ms);
    bg.release();

    // --- contention: warm interactive client while background prefetch runs in another ----
    platform::ShellMenuHostClient interactive;
    std::vector<core::ShellMenuEntry> iwarm;
    const bool iwarm_ok = interactive.enumerate(owner_hwnd, { fixture }, L"", iwarm);
    platform::ShellMenuHostClient prefetching;
    prefetching.prefetch(owner_hwnd, {}, parent, 0, true, 0);
    bool saw_busy = false;
    for (int i = 0; i < 200 && !saw_busy; ++i) {
        saw_busy = prefetching.is_prefetch_busy();
        if (!saw_busy)
            Sleep(1);
    }
    std::vector<core::ShellMenuEntry> contention_out;
    const auto tc = Clock::now();
    const bool contention_ok =
        iwarm_ok && interactive.enumerate(owner_hwnd, { fixture }, L"", contention_out);
    const double contention_ms = ms_since(tc);
    const bool busy_after = prefetching.is_prefetch_busy();
    // Right-click must not wait on the in-flight prefetch: warm interactive stays near warm ms.
    const bool no_stall = contention_ok && contention_ms < 300.0;
    std::wprintf(L"CONTENTION ok=%d saw_busy=%d busy_after=%d ms=%.2f\n", contention_ok ? 1 : 0,
                 saw_busy ? 1 : 0, busy_after ? 1 : 0, contention_ms);
    prefetching.cancel_prefetch();
    interactive.release();
    prefetching.release();

    const bool all_ok = parity && lazy_ok && pre_parity && pre_ok && pre_hit &&
                        sel_ok && sel_hit && sel_out.size() > 0 && hovw_ok && hovw_hit &&
                        hovw_out.size() > 0 && hover_ok && hover_hit && hovered.size() > 0 &&
                        bg_ok && bg_hit && bg_entries.size() > 0 && no_stall;
    std::fflush(stdout);
    if (all_ok)
        std::wprintf(L"PROBE_OK\n");
    else
        std::wprintf(L"PROBE_FAIL\n");
    if (owner)
        DestroyWindow(owner);
    return all_ok ? 0 : 1;
}
