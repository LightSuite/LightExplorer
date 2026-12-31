#pragma once

#include <string>
#include <vector>

#include "core/model.h"
#include "core/platform.h"

namespace platform {

// Enumerates the real Windows Recycle Bin shell namespace read-only (IShellItem2 properties:
// display name, original location, date deleted, size, item type, date modified). The returned
// FileEntry::path is the item's desktop absolute parsing name, used by restore/delete.
std::vector<core::FileEntry> enumerate_recycle_bin(std::wstring& error);

// Restores shell Recycle Bin items (parsing names) to their original folders via IFileOperation.
core::OpResult restore_recycle_items(const std::vector<std::wstring>& parsing_names, void* owner);

// Permanently deletes specific Recycle Bin items after a native TaskDialog confirmation.
core::OpResult delete_recycle_items(const std::vector<std::wstring>& parsing_names, void* owner);

// Permanently empties the Recycle Bin after a native TaskDialog confirmation.
core::OpResult empty_recycle_bin(void* owner);

}  // namespace platform
