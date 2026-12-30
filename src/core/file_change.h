#pragma once

#include <string>

namespace core {

// Pure mapping of shell change notifications -> "does this event affect the folder shown
// in the active tab?". Win32 maps SHCNE_* bits / PIDLs to these values in the host.
enum class FileChangeKind {
    Delete,
    Create,
    Mkdir,
    Rmdir,
    UpdateItem,
    Attributes,
    UpdateDir,
    RenameItem,
    RenameFolder,
};

// item1/item2 are filesystem paths converted from the notification PIDLs (may be empty).
// folder is the active tab path. Matching is case-insensitive, normalizes '/' to '\' and
// ignores trailing separators (except drive roots like C:\).
bool file_change_affects_folder(FileChangeKind kind, const std::wstring& item1,
                                const std::wstring& item2, const std::wstring& folder);

}  // namespace core
