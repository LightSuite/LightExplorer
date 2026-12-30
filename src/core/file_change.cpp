#include "core/file_change.h"

#include <cwctype>

#include "core/model.h"

namespace core {
namespace {

std::wstring normalize_watch_path(const std::wstring& raw)
{
    if (raw.empty())
        return {};
    std::wstring p;
    p.reserve(raw.size());
    for (wchar_t ch : raw)
        p.push_back(ch == L'/' ? L'\\' : ch);
    p = trim(p);
    // Extended-length prefix from shell PIDLs is not useful for folder comparison.
    if (p.rfind(L"\\\\?\\", 0) == 0)
        p.erase(0, 4);
    while (p.size() > 1 && p.back() == L'\\') {
        // Keep drive roots ("C:\") and UNC share roots intact enough for case-insensitive compare.
        if (p.size() == 3 && p[1] == L':')
            break;
        p.pop_back();
    }
    return to_lower(p);
}

bool same_folder(const std::wstring& a, const std::wstring& b)
{
    if (a.empty() || b.empty())
        return false;
    return normalize_watch_path(a) == normalize_watch_path(b);
}

bool parent_is_folder(const std::wstring& item, const std::wstring& folder)
{
    if (item.empty())
        return false;
    return same_folder(parent_path(item), folder);
}

}  // namespace

bool file_change_affects_folder(FileChangeKind kind, const std::wstring& item1,
                                const std::wstring& item2, const std::wstring& folder)
{
    if (folder.empty() || is_this_pc(folder))
        return false;
    switch (kind) {
    case FileChangeKind::Delete:
    case FileChangeKind::Create:
    case FileChangeKind::Mkdir:
    case FileChangeKind::Rmdir:
    case FileChangeKind::UpdateItem:
    case FileChangeKind::Attributes:
        return parent_is_folder(item1, folder);
    case FileChangeKind::UpdateDir:
        return same_folder(item1, folder);
    case FileChangeKind::RenameItem:
    case FileChangeKind::RenameFolder:
        return parent_is_folder(item1, folder) || parent_is_folder(item2, folder);
    }
    return false;
}

}  // namespace core
