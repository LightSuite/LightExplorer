#pragma once

#include <string>
#include <vector>

// Picker request/result protocol shared by the host app (LightExplorer picker process) and
// the global file-dialog hook DLL. Pure serialization + Win32 file helpers (UTF-16LE files).
namespace core {

// Legacy CLI --pick-folder = 1, --pick-files = 2 (unchanged); SaveFile is the new third mode.
enum class PickerMode {
    PickFolder = 1,
    OpenFiles = 2,
    SaveFile = 3,
};

struct PickerFilter {
    std::wstring name;
    std::wstring pattern;  // semicolon separated patterns, e.g. "*.txt;*.md"
};

struct PickerRequest {
    int mode = static_cast<int>(PickerMode::OpenFiles);
    std::wstring title;
    std::wstring initial_dir;
    std::wstring filename;
    std::wstring default_extension;
    std::wstring ok_label;
    bool multi_select = true;
    bool overwrite_prompt = true;
    bool show_hidden = false;
    std::vector<PickerFilter> filters;
    std::wstring owner;  // decimal HWND of the owning window (0 when none)
    // File-based transport used by the hook bridge (UTF-16LE text files).
    std::wstring result_path;
    std::wstring ready_path;
    std::wstring legacy_out_path;  // --pick-folder/--pick-files backward-compatible output
    std::wstring auto_result;      // DEV/test only: "ok:<path>" / "cancel" / "error:<msg>"
};

struct PickerResult {
    enum class Status { None, Ok, Cancel, Error };
    Status status = Status::None;
    std::vector<std::wstring> paths;
    std::wstring error;
};

bool picker_mode_is_folder(int mode);
bool picker_mode_is_save(int mode);
std::wstring picker_default_title(int mode);
std::wstring picker_default_ok_label(int mode);
bool picker_mode_allows_filters(int mode);

// Converts Win32 control-label mnemonics to display text (`&&` -> `&`, single `&` removed).
std::wstring picker_strip_mnemonics(const std::wstring& label);

// Line protocol: `key=value` lines (filters as repeated `filter=<name>|<pattern>` lines).
std::wstring picker_request_serialize(const PickerRequest& request);
PickerRequest picker_request_parse(const std::wstring& text);
std::wstring picker_result_serialize(const PickerResult& result);
PickerResult picker_result_parse(const std::wstring& text);

// Semicolon-separated wildcard patterns matched against a file name (case-insensitive).
bool picker_pattern_matches(const std::wstring& name, const std::wstring& pattern);
bool picker_entry_allowed(const std::wstring& name, bool is_dir, const std::wstring& pattern);

// UTF-16LE text files with BOM; writes atomically via a temp sibling + MoveFileExW.
bool write_picker_text_file(const std::wstring& path, const std::wstring& text);
bool read_picker_text_file(const std::wstring& path, std::wstring& text);

}  // namespace core
