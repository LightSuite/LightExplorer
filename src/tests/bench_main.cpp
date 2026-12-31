// Windowless micro benchmark harness for LightExplorer (DEV-only, real filesystem
// fixtures under build\qa\bench\fixtures). Drives the real ExplorerApp paint/layout/input
// pipelines against the real Win32Platform enum/thumbnail/icon workers with a synthetic
// message pump and counting wrappers. Never touches user folders, settings or the registry.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <type_traits>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>

#include "core/model.h"
#include "core/platform.h"
#include "platform/shell_icons.h"
#include "platform/win32_platform.h"
#include "ui/explorer_app.h"
#include "ui/gfx.h"
#include "ui/text.h"

namespace {

uint64_t now_ns()
{
    static const uint64_t freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return static_cast<uint64_t>(f.QuadPart > 0 ? f.QuadPart : 1);
    }();
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<uint64_t>(static_cast<double>(c.QuadPart) * 1e9 / static_cast<double>(freq));
}

double to_ms(uint64_t ns) { return static_cast<double>(ns) / 1e6; }

struct PhaseStats {
    double enum_delivery_ms = -1;
    double first_items_ms = -1;
    double ready_ms = -1;
    double settle_ms = -1;
    double first_paint_ms = -1;
    double first_content_paint_ms = -1;
    double paint_total_ms = 0;
    double paint_max_ms = 0;
    double ui_task_total_ms = 0;
    double ui_task_max_ms = 0;
    double icon_sync_ms = 0;
    double icon_sync_max_ms = 0;
    double close_ms = -1;
    double install_ms = -1;
    double init_ms = -1;
    uint64_t pending_at_deadline = 0;
    uint64_t items = 0;
    uint64_t paints = 0;
    uint64_t loading_paints = 0;
    uint64_t partial_paints = 0;
    uint64_t content_paints = 0;
    uint64_t enum_partials = 0;
    uint64_t invalidates = 0;
    uint64_t dispatch_tasks = 0;
    uint64_t enum_requests = 0;
    uint64_t enum_cancels = 0;
    uint64_t enum_delivered = 0;
    uint64_t enum_cancelled_results = 0;
    uint64_t drives_requests = 0;
    uint64_t thumb_requests = 0;
    uint64_t thumb_unique = 0;
    uint64_t thumb_dups = 0;
    uint64_t thumb_ok = 0;
    uint64_t thumb_fail = 0;
    uint64_t thumb_cancelled = 0;
    uint64_t thumb_bytes = 0;
    uint64_t thumb_cancels = 0;
    uint64_t icon_calls = 0;
    uint64_t icon_hits = 0;
    uint64_t icon_misses = 0;
    uint64_t icon_sync_misses = 0;
    uint64_t icon_requests = 0;
    uint64_t icon_workers = 0;
    uint64_t icon_rejected = 0;
    uint64_t icon_completed = 0;
};

struct Metrics {
    PhaseStats* cur = nullptr;
    uint64_t t0 = 0;
    int pending = 0;
    std::set<std::wstring> thumb_keys;
    std::set<std::wstring> ext_seen;

    void begin(PhaseStats* p, uint64_t start)
    {
        cur = p;
        t0 = start;
        thumb_keys.clear();
        ext_seen.clear();
    }
};

struct Dispatcher {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<std::function<void()>> q;

    void post(std::function<void()> fn)
    {
        {
            std::lock_guard<std::mutex> lock(mu);
            q.push_back(std::move(fn));
        }
        cv.notify_one();
    }
    void take_all(std::vector<std::function<void()>>& out)
    {
        std::lock_guard<std::mutex> lock(mu);
        while (!q.empty()) {
            out.push_back(std::move(q.front()));
            q.pop_front();
        }
    }
    bool empty()
    {
        std::lock_guard<std::mutex> lock(mu);
        return q.empty();
    }
    bool wait_for(double ms)
    {
        std::unique_lock<std::mutex> lock(mu);
        if (!q.empty())
            return true;
        cv.wait_for(lock, std::chrono::duration<double, std::milli>(ms), [&] { return !q.empty(); });
        return !q.empty();
    }
};

// Real Win32Platform (enumerates/decodes real fixture files) with bench-owned settings so
// the user's DEV settings are never read or written.
class BenchPlatform : public platform::Win32Platform {
public:
    BenchPlatform(std::function<void(std::function<void()>)> dispatch, Metrics* metrics)
        : Win32Platform(true, std::move(dispatch)), metrics_(metrics)
    {
    }
    void set_bench_settings(const core::Settings& s) { settings_ = s; }

    core::Settings load_settings() override { return settings_; }
    void save_settings(const core::Settings&) override {}

    std::shared_ptr<core::CancelToken> request_enum(uint64_t generation, const std::wstring& path,
                                                    bool show_hidden,
                                                    std::function<void(core::EnumResult)> done) override
    {
        Metrics* m = metrics_;
        if (m->cur)
            m->cur->enum_requests++;
        m->pending++;
        auto wrapped = [m, done = std::move(done)](core::EnumResult result) mutable {
            if (result.partial) {
                if (m->cur)
                    m->cur->enum_partials++;
                if (done)
                    done(std::move(result));
                return;
            }
            m->pending--;
            if (m->cur) {
                m->cur->enum_delivered++;
                m->cur->enum_delivery_ms = to_ms(now_ns() - m->t0);
                if (result.cancelled)
                    m->cur->enum_cancelled_results++;
            }
            if (done)
                done(std::move(result));
        };
        return Win32Platform::request_enum(generation, path, show_hidden, std::move(wrapped));
    }
    void cancel_enum(const std::shared_ptr<core::CancelToken>& token) override
    {
        if (metrics_->cur)
            metrics_->cur->enum_cancels++;
        Win32Platform::cancel_enum(token);
    }
    void request_drives(std::function<void(std::vector<core::DriveInfo>)> done) override
    {
        Metrics* m = metrics_;
        if (m->cur)
            m->cur->drives_requests++;
        m->pending++;
        auto wrapped = [m, done = std::move(done)](std::vector<core::DriveInfo> drives) mutable {
            m->pending--;
            if (done)
                done(std::move(drives));
        };
        Win32Platform::request_drives(std::move(wrapped));
    }
    std::shared_ptr<core::CancelToken> request_thumb(const std::wstring& path, int px,
                                                     std::function<void(core::ThumbResult)> done) override
    {
        Metrics* m = metrics_;
        if (m->cur) {
            m->cur->thumb_requests++;
            const std::wstring key = path + L"|" + std::to_wstring(px);
            if (m->thumb_keys.insert(key).second)
                m->cur->thumb_unique++;
            else
                m->cur->thumb_dups++;
        }
        m->pending++;
        auto wrapped = [m, done = std::move(done)](core::ThumbResult result) mutable {
            m->pending--;
            if (m->cur) {
                if (result.cancelled)
                    m->cur->thumb_cancelled++;
                else if (result.ok)
                    m->cur->thumb_ok++;
                else
                    m->cur->thumb_fail++;
                m->cur->thumb_bytes += static_cast<uint64_t>(result.bgra.size()) * sizeof(uint32_t);
            }
            if (done)
                done(std::move(result));
        };
        return Win32Platform::request_thumb(path, px, std::move(wrapped));
    }
    void cancel_thumb(const std::shared_ptr<core::CancelToken>& token) override
    {
        if (metrics_->cur)
            metrics_->cur->thumb_cancels++;
        Win32Platform::cancel_thumb(token);
    }

private:
    Metrics* metrics_ = nullptr;
    core::Settings settings_;
};

// Wraps the real shell icon provider to count requests and time synchronous UI-thread
// shell work (extension icon misses used to happen inside paint/file_icon).
class CountingIconProvider : public core::IconProvider {
public:
    CountingIconProvider(std::unique_ptr<core::IconProvider> inner, Metrics* metrics)
        : inner_(std::move(inner)), metrics_(metrics)
    {
    }
    const core::IconImage* file_icon(const core::FileEntry& entry, int px) override
    {
        Metrics* m = metrics_;
        const bool path_based = core::icon_path_based(entry);
        const std::wstring key = path_based ? std::wstring() : core::ext_icon_cache_key(entry.name, px);
        const uint64_t t0 = now_ns();
        const core::IconImage* img = inner_->file_icon(entry, px);
        const uint64_t elapsed = now_ns() - t0;
        if (m->cur) {
            m->cur->icon_calls++;
            const bool first_ext = !path_based && m->ext_seen.insert(key).second;
            if (first_ext) {
                // The real provider resolves extension icons synchronously on this (UI) thread.
                m->cur->icon_sync_misses++;
                const double ms = to_ms(elapsed);
                m->cur->icon_sync_ms += ms;
                m->cur->icon_sync_max_ms = std::max(m->cur->icon_sync_max_ms, ms);
            }
            if (img)
                m->cur->icon_hits++;
            else
                m->cur->icon_misses++;
        }
        return img;
    }
    bool request_icon(const core::FileEntry& entry, int px, std::function<void()> done) override
    {
        Metrics* m = metrics_;
        if (m->cur)
            m->cur->icon_requests++;
        m->pending++;
        bool accepted = inner_->request_icon(entry, px, [m, done = std::move(done)]() mutable {
            m->pending--;
            if (m->cur)
                m->cur->icon_completed++;
            if (done)
                done();
        });
        if (!accepted) {
            m->pending--;
            if (m->cur)
                m->cur->icon_rejected++;
        } else if (m->cur) {
            m->cur->icon_workers++;
        }
        return accepted;
    }

private:
    std::unique_ptr<core::IconProvider> inner_;
    Metrics* metrics_ = nullptr;
};

template <typename T, typename = void>
struct has_async_invalidate : std::false_type {};
template <typename T>
struct has_async_invalidate<
    T, std::void_t<decltype(std::declval<T&>().set_async_invalidate_callback(std::function<void()>{}))>>
    : std::true_type {};

struct Host {
    static constexpr int kWidth = 1280;
    static constexpr int kHeight = 800;
    static constexpr int kDpi = 96;

    std::shared_ptr<Dispatcher> dispatcher = std::make_shared<Dispatcher>();
    Metrics metrics;
    std::unique_ptr<BenchPlatform> platform;
    std::unique_ptr<CountingIconProvider> icons;
    std::unique_ptr<ui::ExplorerApp> app;
    HDC screen_dc = nullptr;
    HDC mem_dc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ old_bmp = nullptr;
    bool paint_dirty = false;
    bool coalesce_pending = false;
    uint64_t coalesce_due_ns = 0;
    uint64_t last_async_paint_ns = 0;
    bool alive = false;
    uint64_t invalidates_total = 0;
    static constexpr uint64_t kCoalesceInvalidateNs = 15ull * 1000000ull;
    uint64_t paints_total = 0;
    double last_paint_ms = 0;

    Host()
    {
        screen_dc = GetDC(nullptr);
        mem_dc = CreateCompatibleDC(screen_dc);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = kWidth;
        bi.bmiHeader.biHeight = -kHeight;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        dib = CreateDIBSection(screen_dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (dib)
            old_bmp = SelectObject(mem_dc, dib);
    }
    ~Host()
    {
        destroy_all();
        if (dib) {
            SelectObject(mem_dc, old_bmp);
            DeleteObject(dib);
        }
        if (mem_dc)
            DeleteDC(mem_dc);
        if (screen_dc)
            ReleaseDC(nullptr, screen_dc);
    }

    void destroy_all()
    {
        alive = false;
        metrics.cur = nullptr;
        app.reset();
        icons.reset();
        platform.reset();
    }

    void install_app(const core::Settings& s)
    {
        const uint64_t install_t0 = now_ns();
        metrics.pending = 0;
        std::function<void(std::function<void()>)> dispatch = [d = dispatcher](std::function<void()> fn) {
            d->post(std::move(fn));
        };
        platform = std::make_unique<BenchPlatform>(dispatch, &metrics);
        platform->set_bench_settings(s);
        icons = std::make_unique<CountingIconProvider>(platform::create_shell_icon_provider(dispatch), &metrics);
        app = std::make_unique<ui::ExplorerApp>(*platform, icons.get());
        alive = true;
        app->set_dpi(kDpi);
        app->set_size(kWidth, kHeight);
        app->set_invalidate_callback([this]() {
            invalidates_total++;
            if (metrics.cur)
                metrics.cur->invalidates++;
            coalesce_pending = false;
            coalesce_due_ns = 0;
            paint_dirty = true;
        });
        bind_async_invalidate(*app);
        if (metrics.cur)
            metrics.cur->install_ms = to_ms(now_ns() - install_t0);
    }

    template <typename App>
    void bind_async_invalidate(App& app)
    {
        if constexpr (has_async_invalidate<App>::value) {
            app.set_async_invalidate_callback([this]() {
                invalidates_total++;
                if (metrics.cur)
                    metrics.cur->invalidates++;
                if (paint_dirty)
                    return;
                const uint64_t now = now_ns();
                if (now - last_async_paint_ns >= kCoalesceInvalidateNs) {
                    // Leading edge: first completion after a quiet period paints immediately.
                    last_async_paint_ns = now;
                    coalesce_pending = false;
                    coalesce_due_ns = 0;
                    paint_dirty = true;
                } else if (!coalesce_pending) {
                    coalesce_pending = true;
                    coalesce_due_ns = last_async_paint_ns + kCoalesceInvalidateNs;
                }
            });
        }
    }

    void paint_now()
    {
        if (!app || !alive)
            return;
        paint_dirty = false;
        const uint64_t t0 = now_ns();
        Canvas canvas;
        if (canvas.begin(mem_dc, kWidth, kHeight, app->theme().base, kDpi)) {
            app->paint(canvas);
            canvas.end(0, 0);
        }
        const double ms = to_ms(now_ns() - t0);
        last_paint_ms = ms;
        paints_total++;
        PhaseStats* p = metrics.cur;
        if (p) {
            p->paints++;
            p->paint_total_ms += ms;
            p->paint_max_ms = std::max(p->paint_max_ms, ms);
            if (p->first_paint_ms < 0)
                p->first_paint_ms = ms;
            if (app->tab_count() > 0) {
                const ui::TabState& t = app->tab();
                const bool has_items = !t.arrangement.items.empty();
                if (has_items && p->first_items_ms < 0)
                    p->first_items_ms = to_ms(now_ns() - metrics.t0);
                if (t.loading) {
                    if (has_items)
                        p->partial_paints++;
                    else
                        p->loading_paints++;
                } else if (t.loaded) {
                    p->content_paints++;
                    p->items = static_cast<uint64_t>(t.all_entries.size());
                    if (p->ready_ms < 0) {
                        p->ready_ms = to_ms(now_ns() - metrics.t0);
                        p->first_content_paint_ms = ms;
                    }
                }
            }
        }
    }

    void execute_task(std::function<void()>& fn)
    {
        const uint64_t t0 = now_ns();
        fn();
        const double ms = to_ms(now_ns() - t0);
        if (metrics.cur) {
            metrics.cur->dispatch_tasks++;
            metrics.cur->ui_task_total_ms += ms;
            metrics.cur->ui_task_max_ms = std::max(metrics.cur->ui_task_max_ms, ms);
        }
    }

    // Runs queued UI tasks (each batch = one posted-message drain) and one coalesced paint
    // when dirty, mirroring a real message loop where WM_PAINT runs when posted work is done.
    template <typename SettledFn>
    bool pump_until(uint64_t deadline_ns, SettledFn settled)
    {
        std::vector<std::function<void()>> batch;
        while (alive) {
            if (coalesce_pending && now_ns() >= coalesce_due_ns) {
                coalesce_pending = false;
                coalesce_due_ns = 0;
                last_async_paint_ns = now_ns();
                paint_dirty = true;
            }
            batch.clear();
            dispatcher->take_all(batch);
            if (!batch.empty()) {
                for (auto& fn : batch) {
                    if (!alive)
                        break;
                    execute_task(fn);
                }
                if (paint_dirty)
                    paint_now();
                if (settled())
                    return true;
                continue;
            }
            if (paint_dirty) {
                paint_now();
                if (settled())
                    return true;
                continue;
            }
            if (settled())
                return true;
            const uint64_t now = now_ns();
            if (now >= deadline_ns)
                return false;
            uint64_t wake = deadline_ns;
            if (coalesce_pending && coalesce_due_ns < wake)
                wake = coalesce_due_ns;
            double wait_ms = std::min(4.0, to_ms(wake > now ? wake - now : 0));
            if (wait_ms < 0.05)
                wait_ms = 0.05;
            dispatcher->wait_for(wait_ms);
        }
        return false;
    }

    void pump_boot_settle(int timeout_ms)
    {
        metrics.cur = nullptr;
        paint_dirty = false;
        const uint64_t deadline = now_ns() + static_cast<uint64_t>(timeout_ms) * 1000000ull;
        pump_until(deadline, [this]() {
            if (!app || app->tab_count() == 0)
                return false;
            const ui::TabState& t = app->tab();
            return t.loaded && !t.loading && metrics.pending == 0 && !paint_dirty && !coalesce_pending &&
                   dispatcher->empty();
        });
    }

    // Execute `action` and measure a complete phase (ready = first content paint, settle =
    // ready + all async enum/thumb/icon work done and repainted). Returns whether settle hit.
    bool run_phase(PhaseStats& out, int timeout_ms, const std::function<void()>& action)
    {
        out = PhaseStats{};
        paint_dirty = false;
        metrics.begin(&out, now_ns());
        action();
        const uint64_t deadline = now_ns() + static_cast<uint64_t>(timeout_ms) * 1000000ull;
        bool settled = pump_until(deadline, [this, &out]() {
            if (out.content_paints == 0)
                return false;
            return metrics.pending == 0 && !paint_dirty && !coalesce_pending && dispatcher->empty();
        });
        out.settle_ms = to_ms(now_ns() - metrics.t0);
        if (!settled)
            out.pending_at_deadline = static_cast<uint64_t>(std::max(0, metrics.pending));
        if (out.items == 0 && app && app->tab_count() > 0) {
            const ui::TabState& t = app->tab();
            out.items = static_cast<uint64_t>(t.all_entries.size());
        }
        metrics.cur = nullptr;
        return settled;
    }

    // Let late workers finish after a phase deadline without attributing their work to it.
    void drain_pending(int timeout_ms)
    {
        metrics.cur = nullptr;
        const uint64_t deadline = now_ns() + static_cast<uint64_t>(timeout_ms) * 1000000ull;
        pump_until(deadline, [this]() {
            return metrics.pending == 0 && dispatcher->empty() && !coalesce_pending;
        });
        paint_dirty = false;
    }
};

void click(ui::ExplorerApp& app, int x, int y)
{
    app.mouse_move(x, y);
    app.mouse_down(x, y, false, false, false, false);
    app.mouse_up(x, y, false);
}

int rect_cx(const RECT& r) { return static_cast<int>((r.left + r.right) / 2); }
int rect_cy(const RECT& r) { return static_cast<int>((r.top + r.bottom) / 2); }

bool choose_view(ui::ExplorerApp& app, ui::Command command)
{
    const RECT button = app.layout().btn_view;
    click(app, rect_cx(button), rect_cy(button));
    if (app.menus().empty())
        return false;
    const ui::Menu& menu = app.menus().back();
    if (menu.kind != ui::MenuKind::View)
        return false;
    for (const auto& item : menu.items) {
        if (item.kind == ui::MenuItem::Kind::Item && item.command == command && item.enabled) {
            click(app, rect_cx(item.rect), rect_cy(item.rect));
            return true;
        }
    }
    return false;
}

std::wstring fixture_path(const std::filesystem::path& root, const wchar_t* name)
{
    return (root / name).wstring();
}

struct Aggregate {
    std::vector<PhaseStats> runs;
};

double percentile(std::vector<double> values, double p)
{
    if (values.empty())
        return 0;
    std::sort(values.begin(), values.end());
    size_t idx = static_cast<size_t>(std::ceil(p * static_cast<double>(values.size()))) - 1;
    if (idx >= values.size())
        idx = values.size() - 1;
    return values[idx];
}

struct Row {
    std::wstring scenario;
    Aggregate agg;
};

FILE* g_out = nullptr;
int g_failures = 0;

void emit_row(const Row& row)
{
    const auto& runs = row.agg.runs;
    if (runs.empty())
        return;
    auto vals_ms = [&](double PhaseStats::*member) {
        std::vector<double> v;
        for (const auto& r : runs) {
            double x = r.*member;
            if (x >= 0)
                v.push_back(x);
        }
        return v;
    };
    // Counters: representative median run (sorted by settle/setup time).
    std::vector<PhaseStats> sorted = runs;
    std::sort(sorted.begin(), sorted.end(), [](const PhaseStats& a, const PhaseStats& b) {
        const double av = a.settle_ms >= 0 ? a.settle_ms : 1e18;
        const double bv = b.settle_ms >= 0 ? b.settle_ms : 1e18;
        return av < bv;
    });
    const PhaseStats& mid = sorted[sorted.size() / 2];

    const double first_items_p50 = percentile(vals_ms(&PhaseStats::first_items_ms), 0.50);
    const double first_items_p95 = percentile(vals_ms(&PhaseStats::first_items_ms), 0.95);
    const double ready_p50 = percentile(vals_ms(&PhaseStats::ready_ms), 0.50);
    const double ready_p95 = percentile(vals_ms(&PhaseStats::ready_ms), 0.95);
    const double settle_p50 = percentile(vals_ms(&PhaseStats::settle_ms), 0.50);
    const double settle_p95 = percentile(vals_ms(&PhaseStats::settle_ms), 0.95);
    const double enum_p50 = percentile(vals_ms(&PhaseStats::enum_delivery_ms), 0.50);
    const double paint_p50 = percentile(vals_ms(&PhaseStats::first_content_paint_ms), 0.50);
    const double paint_p95 = percentile(vals_ms(&PhaseStats::first_content_paint_ms), 0.95);
    const double close_p50 = vals_ms(&PhaseStats::close_ms).empty() ? 0 : percentile(vals_ms(&PhaseStats::close_ms), 0.50);

    const std::wstring line = [&] {
        wchar_t buf[4096];
        swprintf(buf, 4096,
                 L"BENCH scenario=%ls runs=%zu items=%llu "
                 L"ready_p50_ms=%.2f ready_p95_ms=%.2f settle_p50_ms=%.2f settle_p95_ms=%.2f "
                 L"enum_p50_ms=%.2f paint_p50_ms=%.2f paint_p95_ms=%.2f paint_max_ms=%.2f "
                 L"paints=%llu invalidates=%llu loading_paints=%llu ui_task_max_ms=%.2f "
                 L"icon_sync_ms=%.2f icon_sync_max_ms=%.2f "
                 L"thumb_req=%llu thumb_dup=%llu thumb_bytes=%llu thumb_ok=%llu thumb_fail=%llu thumb_pending=%llu "
                 L"icon_req=%llu icon_workers=%llu icon_rejected=%llu icon_sync_misses=%llu "
                 L"close_p50_ms=%.2f ready_first_ms=%.2f settle_first_ms=%.2f "
                 L"enum_req=%llu enum_cancel=%llu enum_cancelled=%llu thumb_cancel=%llu "
                 L"install_p50_ms=%.2f init_p50_ms=%.2f paint_total_ms=%.2f ui_task_total_ms=%.2f "
                 L"first_items_p50_ms=%.2f first_items_p95_ms=%.2f partial_paints=%llu enum_partials=%llu",
                 row.scenario.c_str(), runs.size(), static_cast<unsigned long long>(mid.items),
                 ready_p50, ready_p95, settle_p50, settle_p95, enum_p50, paint_p50, paint_p95, mid.paint_max_ms,
                 static_cast<unsigned long long>(mid.paints), static_cast<unsigned long long>(mid.invalidates),
                 static_cast<unsigned long long>(mid.loading_paints), mid.ui_task_max_ms, mid.icon_sync_ms,
                 mid.icon_sync_max_ms, static_cast<unsigned long long>(mid.thumb_requests),
                 static_cast<unsigned long long>(mid.thumb_dups),
                 static_cast<unsigned long long>(mid.thumb_bytes), static_cast<unsigned long long>(mid.thumb_ok),
                 static_cast<unsigned long long>(mid.thumb_fail),
                 static_cast<unsigned long long>(mid.pending_at_deadline),
                 static_cast<unsigned long long>(mid.icon_requests),
                 static_cast<unsigned long long>(mid.icon_workers),
                 static_cast<unsigned long long>(mid.icon_rejected),
                 static_cast<unsigned long long>(mid.icon_sync_misses), close_p50,
                 runs.front().ready_ms, runs.front().settle_ms,
                 static_cast<unsigned long long>(mid.enum_requests),
                 static_cast<unsigned long long>(mid.enum_cancels),
                 static_cast<unsigned long long>(mid.enum_cancelled_results),
                 static_cast<unsigned long long>(mid.thumb_cancels), mid.install_ms, mid.init_ms,
                 mid.paint_total_ms, mid.ui_task_total_ms, first_items_p50, first_items_p95,
                 static_cast<unsigned long long>(mid.partial_paints),
                 static_cast<unsigned long long>(mid.enum_partials));
        return std::wstring(buf);
    }();
    // UTF-8 to stdout/file.
    char utf8[4096];
    const int n = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), static_cast<int>(line.size()), utf8,
                                      sizeof(utf8) - 1, nullptr, nullptr);
    if (n > 0) {
        utf8[n] = 0;
        std::printf("%s\n", utf8);
        std::fflush(stdout);
        if (g_out)
            std::fprintf(g_out, "%s\n", utf8);
    }
}

core::Settings make_settings(const std::wstring& tab, core::ViewMode view, bool seed_pinned = false)
{
    core::Settings s;
    s.theme_mode = 0;
    s.view_mode = static_cast<int>(view);
    s.sort_field = static_cast<int>(core::SortField::Name);
    s.sort_dir = 0;
    s.group_field = 0;
    s.preview_pane = false;
    s.details_pane = false;
    s.nav_pane_width = 222;
    s.pane_width = 275;
    s.show_nav_pane = true;
    s.show_hidden = false;
    s.show_extensions = false;
    s.tabs.clear();
    s.tabs.push_back(tab);
    s.active_tab = 0;
    if (seed_pinned)
        s.pinned = { L"C:\\Windows" };
    s.columns = core::default_column_prefs();
    return s;
}

// ---- scenario drivers ---------------------------------------------------------------

void scenario_app_open(const std::filesystem::path& root, const wchar_t* name, const wchar_t* folder,
                       core::ViewMode view, int runs, int timeout_ms, std::vector<Row>& rows)
{
    Row row;
    row.scenario = name;
    const std::wstring tab = fixture_path(root, folder);
    for (int i = 0; i < runs; ++i) {
        Host host;
        PhaseStats stats;
        const core::Settings s = make_settings(tab, view);
        host.run_phase(
            stats, timeout_ms,
            [&]() {
                host.install_app(s);
                const uint64_t t = now_ns();
                host.app->initialize();
                if (host.metrics.cur)
                    host.metrics.cur->init_ms = to_ms(now_ns() - t);
            });
        // Measure app shutdown (settings save is a no-op in bench platform).
        const uint64_t t0 = now_ns();
        host.app->shutdown();
        stats.close_ms = to_ms(now_ns() - t0);
        host.drain_pending(8000);
        row.agg.runs.push_back(stats);
    }
    rows.push_back(std::move(row));
}

void scenario_folder_open(const std::filesystem::path& root, const wchar_t* folder, core::ViewMode view,
                          int runs, int timeout_ms, std::vector<Row>& rows)
{
    Row row;
    row.scenario = std::wstring(L"folder_") + folder;
    const std::wstring target = fixture_path(root, folder);
    const std::wstring start = fixture_path(root, L"few");
    for (int i = 0; i < runs; ++i) {
        Host host;
        const core::Settings s = make_settings(start, view);
        host.install_app(s);
        host.app->initialize();
        host.pump_boot_settle(5000);
        PhaseStats stats;
        host.run_phase(stats, timeout_ms, [&]() { host.app->navigate(target); });
        host.drain_pending(8000);
        row.agg.runs.push_back(stats);
    }
    rows.push_back(std::move(row));
}

void scenario_view_switches(const std::filesystem::path& root, int runs, int settle_timeout_ms,
                            std::vector<Row>& rows)
{
    struct ViewSpec {
        const wchar_t* name;
        ui::Command command;
        core::ViewMode mode;
    };
    const ViewSpec views[] = {
        { L"details", ui::Command::ViewDetails, core::ViewMode::Details },
        { L"large", ui::Command::ViewLarge, core::ViewMode::Large },
        { L"medium", ui::Command::ViewMedium, core::ViewMode::Medium },
        { L"small", ui::Command::ViewSmall, core::ViewMode::Small },
        { L"list", ui::Command::ViewList, core::ViewMode::List },
        { L"content", ui::Command::ViewContent, core::ViewMode::Content },
        { L"tiles", ui::Command::ViewTiles, core::ViewMode::Tiles },
        { L"xlarge", ui::Command::ViewExtraLarge, core::ViewMode::ExtraLarge },
    };
    const std::wstring target = fixture_path(root, L"many-1500");
    for (const auto& spec : views) {
        Row row;
        row.scenario = std::wstring(L"view_") + spec.name;
        for (int i = 0; i < runs; ++i) {
            Host host;
            const core::Settings s = make_settings(target, spec.mode == core::ViewMode::Details
                                                                 ? core::ViewMode::Tiles
                                                                 : core::ViewMode::Details);
            host.install_app(s);
            host.app->initialize();
            host.pump_boot_settle(5000);
            PhaseStats stats;
            const bool ok = host.run_phase(stats, settle_timeout_ms,
                                           [&]() { choose_view(*host.app, spec.command); });
            if (!ok) {
                // Deadline reached only matters for diagnostics; keep metrics.
            }
            host.drain_pending(8000);
            row.agg.runs.push_back(stats);
        }
        rows.push_back(std::move(row));
    }
}

void scenario_rapid_navigate(const std::filesystem::path& root, int runs, int timeout_ms,
                             std::vector<Row>& rows)
{
    Row row;
    row.scenario = L"navigate_rapid";
    const std::wstring start = fixture_path(root, L"few");
    const std::wstring many = fixture_path(root, L"many-1500");
    const std::wstring empty = fixture_path(root, L"empty");
    const std::wstring mixed = fixture_path(root, L"mixed");
    for (int i = 0; i < runs; ++i) {
        Host host;
        const core::Settings s = make_settings(start, core::ViewMode::Tiles);
        host.install_app(s);
        host.app->initialize();
        host.pump_boot_settle(5000);
        PhaseStats stats;
        const bool settled = host.run_phase(stats, timeout_ms, [&]() {
            host.app->navigate(many);
            host.app->navigate(empty);
            host.app->navigate(mixed);
        });
        if (!settled || !core::iequals(host.app->tab().path, mixed) || host.app->tab().entries.empty()) {
            std::printf("BENCH_FAIL scenario=navigate_rapid settled=%d\n", settled ? 1 : 0);
            g_failures++;
        }
        host.drain_pending(8000);
        row.agg.runs.push_back(stats);
    }
    rows.push_back(std::move(row));
}

void scenario_cancel_thumbs(const std::filesystem::path& root, int runs, int timeout_ms,
                            std::vector<Row>& rows)
{
    Row row;
    row.scenario = L"navigate_cancel_thumbs";
    const std::wstring start = fixture_path(root, L"empty");
    const std::wstring photos = fixture_path(root, L"photos");
    const std::wstring docs = fixture_path(root, L"documents");
    for (int i = 0; i < runs; ++i) {
        Host host;
        const core::Settings s = make_settings(start, core::ViewMode::Tiles);
        host.install_app(s);
        host.app->initialize();
        host.pump_boot_settle(5000);
        // Start a thumbnail-heavy folder and stop right after its first content paint while
        // its thumbnails are still in flight, then navigate away to a document folder.
        PhaseStats pre;
        host.metrics.begin(&pre, now_ns());
        host.paint_dirty = false;
        host.app->navigate(photos);
        const uint64_t deadline = now_ns() + 2000ull * 1000000ull;
        host.pump_until(deadline, [&]() { return pre.content_paints > 0; });
        host.metrics.cur = nullptr;
        host.metrics.t0 = 0;
        host.paint_dirty = false;
        PhaseStats stats;
        host.run_phase(stats, timeout_ms, [&]() { host.app->navigate(docs); });
        host.drain_pending(8000);
        row.agg.runs.push_back(stats);
    }
    rows.push_back(std::move(row));
}

void scenario_revisit(const std::filesystem::path& root, int runs, int timeout_ms, std::vector<Row>& rows)
{
    Row row;
    row.scenario = L"revisit_mixed";
    const std::wstring mixed = fixture_path(root, L"mixed");
    const std::wstring empty = fixture_path(root, L"empty");
    for (int i = 0; i < runs; ++i) {
        Host host;
        const core::Settings s = make_settings(mixed, core::ViewMode::Tiles);
        host.install_app(s);
        host.app->initialize();
        host.pump_boot_settle(8000);
        const size_t first_count = host.app->tab().all_entries.size();
        PhaseStats warm;
        host.run_phase(warm, 3000, [&]() { host.app->navigate(empty); });
        host.drain_pending(8000);
        PhaseStats stats;
        host.run_phase(stats, timeout_ms, [&]() { host.app->navigate(mixed); });
        host.drain_pending(8000);
        const size_t revisit_count = host.app->tab().all_entries.size();
        if (revisit_count != first_count) {
            std::printf("BENCH_FAIL enum_cache_revisit first=%zu revisit=%zu\n", first_count,
                        revisit_count);
            ++g_failures;
        } else {
            std::printf("ENUM_CACHE_OK entries=%zu\n", revisit_count);
        }
        row.agg.runs.push_back(stats);
    }
    rows.push_back(std::move(row));
}

void print_usage()
{
    std::printf("usage: LightExplorerBench <fixtures_dir> [--runs N] [--out file] [--quick] [--focus] [--enum-cache]\n");
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2) {
        print_usage();
        return 1;
    }
    const std::filesystem::path root = argv[1];
    int runs = 3;
    bool quick = false;
    bool focus = false;
    bool enum_cache_probe = false;
    std::wstring out_path;
    for (int i = 2; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--runs" && i + 1 < argc)
            runs = std::max(1, _wtoi(argv[++i]));
        else if (a == L"--out" && i + 1 < argc)
            out_path = argv[++i];
        else if (a == L"--quick")
            quick = true;
        else if (a == L"--focus")
            focus = true;
        else if (a == L"--enum-cache")
            enum_cache_probe = true;
        else {
            print_usage();
            return 1;
        }
    }
    if (!out_path.empty())
        g_out = _wfopen(out_path.c_str(), L"wb");
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (!text_init()) {
        std::printf("BENCH_FAIL text_init\n");
        if (SUCCEEDED(com))
            CoUninitialize();
        return 1;
    }
    std::vector<Row> rows;
    const int timeout = 4000;
    const int view_runs = std::max(1, std::min(runs, 2));

    if (enum_cache_probe) {
        scenario_revisit(root, runs, timeout, rows);
    } else {
        scenario_app_open(root, L"app_open_mixed", L"mixed", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_app_open(root, L"app_open_photos", L"photos", core::ViewMode::Large, runs, timeout, rows);
    }
    if (!quick && focus && !enum_cache_probe) {
        scenario_folder_open(root, L"many-300", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"many-1500", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"mixed", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"photos", core::ViewMode::Large, runs, timeout, rows);
        scenario_folder_open(root, L"audio", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"links", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"folders", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_view_switches(root, std::max(1, view_runs), 1500, rows);
        scenario_cancel_thumbs(root, runs, timeout, rows);
        scenario_revisit(root, runs, timeout, rows);
    } else if (!quick && !enum_cache_probe) {
        scenario_folder_open(root, L"empty", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"few", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"many-300", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"many-1500", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"photos", core::ViewMode::Large, runs, timeout, rows);
        scenario_folder_open(root, L"audio", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"videos", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"documents", core::ViewMode::Details, runs, timeout, rows);
        scenario_folder_open(root, L"archives", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"links", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"folders", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_folder_open(root, L"deep", core::ViewMode::Details, runs, timeout, rows);
        scenario_folder_open(root, L"mixed", core::ViewMode::Tiles, runs, timeout, rows);
        scenario_view_switches(root, view_runs, 1500, rows);
        scenario_rapid_navigate(root, runs, timeout, rows);
        scenario_cancel_thumbs(root, runs, timeout, rows);
        scenario_revisit(root, runs, timeout, rows);
    }
    for (const auto& row : rows)
        emit_row(row);
    std::printf("BENCH_DONE scenarios=%zu failures=%d\n", rows.size(), g_failures);
    if (g_out)
        std::fclose(g_out);
    text_shutdown();
    if (SUCCEEDED(com))
        CoUninitialize();
    return g_failures == 0 ? 0 : 1;
}
