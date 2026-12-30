#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/platform.h"

namespace core {

// Messages exchanged between the UI process and the hidden --shell-menu-host helper process
// that owns the real shell IContextMenu session (still one self-contained byte blob per message;
// the pipe transport prefixes each blob with a little-endian u32 length).
enum class ShellMenuRequestType : uint8_t {
    Enumerate = 1,
    Invoke = 2,
    Quit = 3,
    EnumerateSubmenu = 4,
};

struct ShellMenuRequest {
    ShellMenuRequestType type = ShellMenuRequestType::Quit;
    uint32_t session = 0;      // helper session slot (0..3) so the prefetch LRU can hold several live menus
    uint64_t owner_hwnd = 0;   // UI window handle value (used only to position the helper's owner)
    bool include_icons = true; // false for fast modern prefetch (built-in vector icons are used)
    std::wstring folder_path;
    std::vector<std::wstring> paths;
    std::vector<uint32_t> submenu_path;
    uint32_t command_id = 0;
};

constexpr size_t kShellMenuMaxMessageBytes = 32u * 1024u * 1024u;
constexpr size_t kShellMenuMaxEntries = 512;
constexpr uint32_t kShellMenuMaxSessions = 4;

std::vector<uint8_t> encode_shell_menu_request(const ShellMenuRequest& request);
bool decode_shell_menu_request(const uint8_t* data, size_t size, ShellMenuRequest& out);

std::vector<uint8_t> encode_shell_menu_entries(bool ok, const std::vector<ShellMenuEntry>& entries,
                                               const ShellMenuTimings* timings = nullptr);
bool decode_shell_menu_entries(const uint8_t* data, size_t size, bool& ok,
                               std::vector<ShellMenuEntry>& out,
                               ShellMenuTimings* timings = nullptr);

std::vector<uint8_t> encode_shell_menu_invoke_reply(bool ok);
bool decode_shell_menu_invoke_reply(const uint8_t* data, size_t size, bool& ok);

}  // namespace core
