#pragma once

// Deterministic in-memory terminal backend for the windowless render/flow harness.
// Never spawns processes and never calls ShellExecute/ConPTY/pipe APIs.

#include "ui/explorer_app.h"
#include "ui/terminal_backend.h"

#include <string>
#include <utility>
#include <vector>

namespace tests {

class FakeTerminalBackend final : public ui::TerminalBackend {
public:
    struct StartRecord {
        ui::TerminalShell shell = ui::TerminalShell::PowerShell;
        std::wstring cwd;
        int cols = 0;
        int rows = 0;
    };

    std::vector<StartRecord> starts;
    std::vector<std::string> writes;
    std::vector<std::pair<int, int>> resizes;
    std::function<void()> callback;

    bool start_ok = true;
    std::wstring start_error = L"Unable to start the terminal process (fake).";
    bool set_active_ok = true;
    int stops = 0;
    int activations = 0;
    int deactivations = 0;
    bool active = false;

    void set_output_callback(std::function<void()> cb) override { callback = std::move(cb); }
    void request_full_redraw() override { redraw_requests++; }
    int redraw_requests = 0;

    bool start(const ui::TerminalLaunchSpec& spec, int cols, int rows, std::wstring& error) override
    {
        starts.push_back(StartRecord{ spec.shell, spec.cwd, cols, rows });
        if (!start_ok) {
            error = start_error;
            error_ = start_error;
            running_ = false;
            exited_ = true;
            active = false;
            return false;
        }
        error_.clear();
        reset_ = true;
        running_ = true;
        exited_ = false;
        active = true;
        return true;
    }

    void write(const std::string& bytes) override { writes.push_back(bytes); }
    void resize(int cols, int rows) override { resizes.emplace_back(cols, rows); }

    size_t drain(std::string& out) override
    {
        if (pending_.empty())
            return 0;
        out.append(pending_);
        const size_t n = pending_.size();
        pending_.clear();
        return n;
    }

    bool running() const override { return running_; }
    bool exited() const override { return exited_; }
    bool set_active(bool want) override
    {
        if (!set_active_ok)
            return false;
        if (want)
            ++activations;
        else
            ++deactivations;
        active = want && running_;
        return true;
    }
    unsigned long process_id() const override { return running_ ? 1000u + static_cast<unsigned long>(starts.size()) : 0; }
    const std::wstring& last_error() const override { return error_; }

    void stop() override
    {
        ++stops;
        running_ = false;
        exited_ = true;
        active = false;
        pending_.clear();
    }

    // Test drivers: simulate output / shell exit and thread the callback through the app.
    void emit(const std::string& bytes)
    {
        pending_ += bytes;
        if (callback)
            callback();
    }
    void emit_and_tick(ui::ExplorerApp& app, const std::string& bytes)
    {
        pending_ += bytes;
        app.terminal_tick();
    }
    void simulate_exit(ui::ExplorerApp& app)
    {
        running_ = false;
        exited_ = true;
        app.terminal_tick();
    }
    void deliver_notify()
    {
        if (callback)
            callback();
    }
    bool fresh_since_last_reset()
    {
        const bool v = reset_;
        reset_ = false;
        return v;
    }
    void set_pending(const std::string& bytes) { pending_ = bytes; }

private:
    std::string pending_;
    std::wstring error_;
    bool running_ = false;
    bool exited_ = false;
    bool reset_ = false;
};

}  // namespace tests
