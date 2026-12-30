#include "core/shell_menu_protocol.h"

#include <algorithm>

namespace core {
namespace {

constexpr size_t kMaxStringLen = 32768;
constexpr size_t kMaxPaths = 4096;
constexpr int kMaxDepth = 4;
constexpr int kMaxIconDim = 256;

class Writer {
public:
    void u8(uint8_t v) { buf_.push_back(v); }
    void u16(uint16_t v)
    {
        buf_.push_back(static_cast<uint8_t>(v & 0xFF));
        buf_.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    }
    void u32(uint32_t v)
    {
        for (int i = 0; i < 4; ++i)
            buf_.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
    }
    void u64(uint64_t v)
    {
        for (int i = 0; i < 8; ++i)
            buf_.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
    }
    void wstr(const std::wstring& s)
    {
        u32(static_cast<uint32_t>(s.size()));
        for (wchar_t c : s)
            u16(static_cast<uint16_t>(c));
    }
    std::vector<uint8_t> take() { return std::move(buf_); }

private:
    std::vector<uint8_t> buf_;
};

class Reader {
public:
    Reader(const uint8_t* data, size_t size) : data_(data), size_(size) {}
    bool u8(uint8_t& v)
    {
        if (pos_ + 1 > size_)
            return false;
        v = data_[pos_++];
        return true;
    }
    bool u16(uint16_t& v)
    {
        if (pos_ + 2 > size_)
            return false;
        v = static_cast<uint16_t>(data_[pos_] | (data_[pos_ + 1] << 8));
        pos_ += 2;
        return true;
    }
    bool u32(uint32_t& v)
    {
        if (pos_ + 4 > size_)
            return false;
        v = 0;
        for (int i = 0; i < 4; ++i)
            v |= static_cast<uint32_t>(data_[pos_ + i]) << (8 * i);
        pos_ += 4;
        return true;
    }
    bool u64(uint64_t& v)
    {
        if (pos_ + 8 > size_)
            return false;
        v = 0;
        for (int i = 0; i < 8; ++i)
            v |= static_cast<uint64_t>(data_[pos_ + i]) << (8 * i);
        pos_ += 8;
        return true;
    }
    bool wstr(std::wstring& s)
    {
        uint32_t len = 0;
        if (!u32(len) || len > kMaxStringLen || static_cast<size_t>(len) * 2 > size_ - pos_)
            return false;
        s.clear();
        s.reserve(len);
        for (uint32_t i = 0; i < len; ++i) {
            uint16_t c = 0;
            if (!u16(c))
                return false;
            s.push_back(static_cast<wchar_t>(c));
        }
        return true;
    }
    bool bytes(std::vector<uint8_t>& out, size_t count)
    {
        if (count > size_ - pos_)
            return false;
        out.assign(data_ + pos_, data_ + pos_ + count);
        pos_ += count;
        return true;
    }
    bool raw(uint8_t* out, size_t count)
    {
        if (count > size_ - pos_)
            return false;
        for (size_t i = 0; i < count; ++i)
            out[i] = data_[pos_ + i];
        pos_ += count;
        return true;
    }
    size_t pos() const { return pos_; }
    size_t size() const { return size_; }

private:
    const uint8_t* data_;
    size_t size_;
    size_t pos_ = 0;
};

void write_entries(Writer& w, const std::vector<ShellMenuEntry>& entries, int depth)
{
    const size_t count = entries.size() > kShellMenuMaxEntries ? kShellMenuMaxEntries : entries.size();
    w.u32(static_cast<uint32_t>(count));
    for (size_t i = 0; i < count; ++i) {
        const ShellMenuEntry& e = entries[i];
        uint8_t flags = 0;
        if (e.separator)
            flags |= 1;
        if (e.enabled)
            flags |= 2;
        if (e.checked)
            flags |= 4;
        if (e.radio)
            flags |= 8;
        if (e.has_submenu)
            flags |= 16;
        w.u8(flags);
        w.u32(e.command_id);
        w.u32(e.menu_index);
        w.wstr(e.label);
        w.wstr(e.shortcut);
        int iw = e.icon_w;
        int ih = e.icon_h;
        if (iw < 0 || ih < 0 || iw > kMaxIconDim || ih > kMaxIconDim ||
            static_cast<size_t>(iw) * static_cast<size_t>(ih) != e.icon_bgra.size()) {
            iw = 0;
            ih = 0;
        }
        w.u32(static_cast<uint32_t>(iw));
        w.u32(static_cast<uint32_t>(ih));
        const size_t pixels = iw > 0 && ih > 0 ? static_cast<size_t>(iw) * static_cast<size_t>(ih) : 0;
        w.u32(static_cast<uint32_t>(pixels));
        for (size_t p = 0; p < pixels; ++p)
            w.u32(e.icon_bgra[p]);
        if (depth < kMaxDepth)
            write_entries(w, e.submenu, depth + 1);
        else
            w.u32(0);
    }
}

bool read_entries(Reader& r, std::vector<ShellMenuEntry>& out, int depth)
{
    out.clear();
    uint32_t count = 0;
    if (!r.u32(count) || count > kShellMenuMaxEntries)
        return false;
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        ShellMenuEntry e;
        uint8_t flags = 0;
        if (!r.u8(flags) || !r.u32(e.command_id) || !r.u32(e.menu_index) || !r.wstr(e.label) ||
            !r.wstr(e.shortcut))
            return false;
        e.separator = (flags & 1) != 0;
        e.enabled = (flags & 2) != 0;
        e.checked = (flags & 4) != 0;
        e.radio = (flags & 8) != 0;
        e.has_submenu = (flags & 16) != 0;
        uint32_t iw = 0, ih = 0, pixels = 0;
        if (!r.u32(iw) || !r.u32(ih) || !r.u32(pixels))
            return false;
        if (iw > kMaxIconDim || ih > kMaxIconDim)
            return false;
        const size_t want = static_cast<size_t>(iw) * static_cast<size_t>(ih);
        if (pixels != want || (want == 0) != (iw == 0 || ih == 0))
            return false;
        if (want > 0) {
            e.icon_w = static_cast<int>(iw);
            e.icon_h = static_cast<int>(ih);
            e.icon_bgra.resize(want);
            for (size_t p = 0; p < want; ++p) {
                if (!r.u32(e.icon_bgra[p]))
                    return false;
            }
        }
        if (depth < kMaxDepth) {
            if (!read_entries(r, e.submenu, depth + 1))
                return false;
        } else {
            uint32_t empty = 0;
            if (!r.u32(empty) || empty != 0)
                return false;
        }
        out.push_back(std::move(e));
    }
    return true;
}

}  // namespace

std::vector<uint8_t> encode_shell_menu_request(const ShellMenuRequest& request)
{
    Writer w;
    w.u8(static_cast<uint8_t>(request.type));
    switch (request.type) {
    case ShellMenuRequestType::Enumerate: {
        w.u32(request.session);
        w.u8(request.include_icons ? 1 : 0);
        w.u64(request.owner_hwnd);
        w.wstr(request.folder_path);
        const size_t count = request.paths.size() > kMaxPaths ? kMaxPaths : request.paths.size();
        w.u32(static_cast<uint32_t>(count));
        for (size_t i = 0; i < count; ++i)
            w.wstr(request.paths[i]);
        break;
    }
    case ShellMenuRequestType::Invoke:
        w.u32(request.session);
        w.u32(request.command_id);
        break;
    case ShellMenuRequestType::Quit: break;
    case ShellMenuRequestType::EnumerateSubmenu: {
        w.u32(request.session);
        const size_t count = std::min<size_t>(request.submenu_path.size(), kMaxDepth + 1);
        w.u32(static_cast<uint32_t>(count));
        for (size_t i = 0; i < count; ++i)
            w.u32(request.submenu_path[i]);
        break;
    }
    }
    return w.take();
}

bool decode_shell_menu_request(const uint8_t* data, size_t size, ShellMenuRequest& out)
{
    out = ShellMenuRequest{};
    if (!data || size == 0 || size > kShellMenuMaxMessageBytes)
        return false;
    Reader r(data, size);
    uint8_t type = 0;
    if (!r.u8(type))
        return false;
    switch (static_cast<ShellMenuRequestType>(type)) {
    case ShellMenuRequestType::Enumerate: {
        out.type = ShellMenuRequestType::Enumerate;
        uint8_t icons = 0;
        if (!r.u32(out.session) || out.session >= kShellMenuMaxSessions || !r.u8(icons) ||
            !r.u64(out.owner_hwnd) || !r.wstr(out.folder_path))
            return false;
        out.include_icons = icons != 0;
        uint32_t count = 0;
        if (!r.u32(count) || count > kMaxPaths)
            return false;
        out.paths.resize(count);
        for (uint32_t i = 0; i < count; ++i) {
            if (!r.wstr(out.paths[i]))
                return false;
        }
        break;
    }
    case ShellMenuRequestType::Invoke:
        out.type = ShellMenuRequestType::Invoke;
        if (!r.u32(out.session) || out.session >= kShellMenuMaxSessions ||
            !r.u32(out.command_id))
            return false;
        break;
    case ShellMenuRequestType::Quit: out.type = ShellMenuRequestType::Quit; break;
    case ShellMenuRequestType::EnumerateSubmenu: {
        out.type = ShellMenuRequestType::EnumerateSubmenu;
        uint32_t count = 0;
        if (!r.u32(out.session) || out.session >= kShellMenuMaxSessions || !r.u32(count) ||
            count == 0 || count > static_cast<uint32_t>(kMaxDepth + 1))
            return false;
        out.submenu_path.resize(count);
        for (uint32_t i = 0; i < count; ++i) {
            if (!r.u32(out.submenu_path[i]))
                return false;
        }
        break;
    }
    default: return false;
    }
    return r.pos() == r.size();
}

std::vector<uint8_t> encode_shell_menu_entries(bool ok, const std::vector<ShellMenuEntry>& entries,
                                               const ShellMenuTimings* timings)
{
    Writer w;
    w.u8(ok ? 1 : 0);
    if (ok)
        write_entries(w, entries, 0);
    const ShellMenuTimings t = timings ? *timings : ShellMenuTimings{};
    w.u32(t.spawn_us);
    w.u32(t.owner_us);
    w.u32(t.query_us);
    w.u32(t.walk_us);
    w.u32(t.icon_us);
    w.u32(t.host_total_us);
    w.u32(t.pipe_us);
    w.u32(t.decode_us);
    w.u32(t.total_us);
    w.u32(t.submenu_host_us);
    w.u32(t.submenu_total_us);
    return w.take();
}

bool decode_shell_menu_entries(const uint8_t* data, size_t size, bool& ok,
                               std::vector<ShellMenuEntry>& out, ShellMenuTimings* timings)
{
    ok = false;
    out.clear();
    if (!data || size == 0 || size > kShellMenuMaxMessageBytes)
        return false;
    Reader r(data, size);
    uint8_t status = 0;
    if (!r.u8(status) || status > 1)
        return false;
    ok = status != 0;
    if (ok && !read_entries(r, out, 0))
        return false;
    ShellMenuTimings t;
    if (!r.u32(t.spawn_us) || !r.u32(t.owner_us) || !r.u32(t.query_us) || !r.u32(t.walk_us) ||
        !r.u32(t.icon_us) || !r.u32(t.host_total_us) || !r.u32(t.pipe_us) ||
        !r.u32(t.decode_us) || !r.u32(t.total_us) || !r.u32(t.submenu_host_us) ||
        !r.u32(t.submenu_total_us))
        return false;
    if (timings)
        *timings = t;
    return r.pos() == r.size();
}

std::vector<uint8_t> encode_shell_menu_invoke_reply(bool ok)
{
    return { static_cast<uint8_t>(ok ? 1 : 0) };
}

bool decode_shell_menu_invoke_reply(const uint8_t* data, size_t size, bool& ok)
{
    ok = false;
    if (!data || size != 1 || data[0] > 1)
        return false;
    ok = data[0] != 0;
    return true;
}

}  // namespace core
