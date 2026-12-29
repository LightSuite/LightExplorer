#include "core/picker_protocol.h"

#include <cwchar>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "core/model.h"

namespace core {

namespace {

std::wstring strip_bom(const std::wstring& text)
{
    if (!text.empty() && text[0] == static_cast<wchar_t>(0xFEFF))
        return text.substr(1);
    return text;
}

std::wstring join_lines(const std::vector<std::wstring>& lines)
{
    std::wstring out;
    out.push_back(static_cast<wchar_t>(0xFEFF));
    for (const auto& line : lines) {
        out += line;
        out += L"\r\n";
    }
    return out;
}

std::vector<std::wstring> split_lines(const std::wstring& raw)
{
    std::wstring text = strip_bom(raw);
    std::vector<std::wstring> lines;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring::npos)
            end = text.size();
        std::wstring line = text.substr(start, end - start);
        if (!line.empty() && line.back() == L'\r')
            line.pop_back();
        if (!line.empty())
            lines.push_back(std::move(line));
        if (end == text.size())
            break;
        start = end + 1;
    }
    return lines;
}

bool split_key_value(const std::wstring& line, std::wstring& key, std::wstring& value)
{
    const size_t eq = line.find(L'=');
    if (eq == std::wstring::npos || eq == 0)
        return false;
    key = line.substr(0, eq);
    value = line.substr(eq + 1);
    return true;
}

wchar_t lower_char(wchar_t c)
{
    return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + 32) : c;
}

bool wildcard_match(const std::wstring& pat, const std::wstring& name)
{
    size_t p = 0, n = 0, star = std::wstring::npos, mark = 0;
    while (n < name.size()) {
        if (p < pat.size() && (pat[p] == L'?' || lower_char(pat[p]) == lower_char(name[n]))) {
            ++p;
            ++n;
        } else if (p < pat.size() && pat[p] == L'*') {
            star = p++;
            mark = n;
        } else if (star != std::wstring::npos) {
            p = star + 1;
            n = ++mark;
        } else {
            return false;
        }
    }
    while (p < pat.size() && pat[p] == L'*')
        ++p;
    return p == pat.size();
}

}  // namespace

bool picker_mode_is_folder(int mode)
{
    return mode == static_cast<int>(PickerMode::PickFolder);
}

bool picker_mode_is_save(int mode)
{
    return mode == static_cast<int>(PickerMode::SaveFile);
}

std::wstring picker_default_title(int mode)
{
    if (picker_mode_is_folder(mode))
        return L"Open Folder";
    if (picker_mode_is_save(mode))
        return L"Save As";
    return L"Open";
}

std::wstring picker_default_ok_label(int mode)
{
    if (picker_mode_is_folder(mode))
        return L"Select folder";
    if (picker_mode_is_save(mode))
        return L"Save";
    return L"Open";
}

std::wstring picker_strip_mnemonics(const std::wstring& label)
{
    std::wstring out;
    out.reserve(label.size());
    for (size_t i = 0; i < label.size(); ++i) {
        if (label[i] == L'&') {
            if (i + 1 < label.size() && label[i + 1] == L'&') {
                out.push_back(L'&');
                ++i;
            }
            continue;
        }
        out.push_back(label[i]);
    }
    return out;
}

bool picker_mode_allows_filters(int mode)
{
    return mode == static_cast<int>(PickerMode::OpenFiles) || picker_mode_is_save(mode);
}

std::wstring picker_request_serialize(const PickerRequest& r)
{
    std::vector<std::wstring> lines;
    lines.push_back(L"version=1");
    lines.push_back(L"mode=" + std::to_wstring(r.mode));
    lines.push_back(L"title=" + r.title);
    lines.push_back(L"initial_dir=" + r.initial_dir);
    lines.push_back(L"filename=" + r.filename);
    lines.push_back(L"default_extension=" + r.default_extension);
    lines.push_back(L"ok_label=" + r.ok_label);
    const bool multi = r.multi_select && r.mode == static_cast<int>(PickerMode::OpenFiles);
    lines.push_back(std::wstring(L"multi_select=") + (multi ? L"1" : L"0"));
    lines.push_back(std::wstring(L"overwrite_prompt=") + (r.overwrite_prompt ? L"1" : L"0"));
    lines.push_back(std::wstring(L"show_hidden=") + (r.show_hidden ? L"1" : L"0"));
    lines.push_back(L"owner=" + r.owner);
    lines.push_back(L"result_path=" + r.result_path);
    lines.push_back(L"ready_path=" + r.ready_path);
    lines.push_back(L"legacy_out_path=" + r.legacy_out_path);
    lines.push_back(L"auto_result=" + r.auto_result);
    for (const PickerFilter& f : r.filters)
        lines.push_back(L"filter=" + f.name + L"|" + f.pattern);
    return join_lines(lines);
}

PickerRequest picker_request_parse(const std::wstring& text)
{
    PickerRequest r;
    for (const std::wstring& line : split_lines(text)) {
        std::wstring key, value;
        if (!split_key_value(line, key, value))
            continue;
        if (key == L"mode") {
            r.mode = _wtoi(value.c_str());
        } else if (key == L"title") {
            r.title = value;
        } else if (key == L"initial_dir") {
            r.initial_dir = value;
        } else if (key == L"filename") {
            r.filename = value;
        } else if (key == L"default_extension") {
            r.default_extension = value;
        } else if (key == L"ok_label") {
            r.ok_label = picker_strip_mnemonics(value);
        } else if (key == L"multi_select") {
            r.multi_select = value == L"1" || iequals(value, L"true");
        } else if (key == L"overwrite_prompt") {
            r.overwrite_prompt = value == L"1" || iequals(value, L"true");
        } else if (key == L"show_hidden") {
            r.show_hidden = value == L"1" || iequals(value, L"true");
        } else if (key == L"owner") {
            r.owner = value;
        } else if (key == L"result_path") {
            r.result_path = value;
        } else if (key == L"ready_path") {
            r.ready_path = value;
        } else if (key == L"legacy_out_path") {
            r.legacy_out_path = value;
        } else if (key == L"auto_result") {
            r.auto_result = value;
        } else if (key == L"filter") {
            const size_t bar = value.find(L'|');
            PickerFilter f;
            if (bar == std::wstring::npos) {
                f.name = value;
                f.pattern = L"*.*";
            } else {
                f.name = value.substr(0, bar);
                f.pattern = value.substr(bar + 1);
            }
            if (!f.name.empty() || !f.pattern.empty())
                r.filters.push_back(std::move(f));
        }
    }
    if (r.mode != static_cast<int>(PickerMode::PickFolder) &&
        r.mode != static_cast<int>(PickerMode::OpenFiles) &&
        r.mode != static_cast<int>(PickerMode::SaveFile))
        r.mode = static_cast<int>(PickerMode::OpenFiles);
    if (picker_mode_is_folder(r.mode) || picker_mode_is_save(r.mode))
        r.multi_select = false;
    if (r.filters.empty() && picker_mode_allows_filters(r.mode))
        r.filters.push_back(PickerFilter{ L"All files (*.*)", L"*.*" });
    if (r.title.empty())
        r.title = picker_default_title(r.mode);
    if (r.ok_label.empty())
        r.ok_label = picker_default_ok_label(r.mode);
    return r;
}

std::wstring picker_result_serialize(const PickerResult& result)
{
    std::vector<std::wstring> lines;
    const wchar_t* status = L"error";
    if (result.status == PickerResult::Status::Ok)
        status = L"ok";
    else if (result.status == PickerResult::Status::Cancel)
        status = L"cancel";
    lines.push_back(std::wstring(L"status=") + status);
    if (result.status == PickerResult::Status::Ok) {
        for (const std::wstring& path : result.paths)
            lines.push_back(L"path=" + path);
    }
    if (!result.error.empty())
        lines.push_back(L"error=" + result.error);
    return join_lines(lines);
}

PickerResult picker_result_parse(const std::wstring& text)
{
    PickerResult r;
    for (const std::wstring& line : split_lines(text)) {
        std::wstring key, value;
        if (!split_key_value(line, key, value))
            continue;
        if (key == L"status") {
            if (value == L"ok")
                r.status = PickerResult::Status::Ok;
            else if (value == L"cancel")
                r.status = PickerResult::Status::Cancel;
            else if (value == L"error")
                r.status = PickerResult::Status::Error;
        } else if (key == L"path") {
            if (!value.empty())
                r.paths.push_back(value);
        } else if (key == L"error") {
            r.error = value;
        }
    }
    if (r.status == PickerResult::Status::Ok && r.paths.empty())
        r.status = PickerResult::Status::Error;
    return r;
}

bool picker_pattern_matches(const std::wstring& name, const std::wstring& pattern)
{
    size_t start = 0;
    while (start <= pattern.size()) {
        size_t end = pattern.find(L';', start);
        if (end == std::wstring::npos)
            end = pattern.size();
        std::wstring part = trim(pattern.substr(start, end - start));
        if (!part.empty() && wildcard_match(part, name))
            return true;
        if (end == pattern.size())
            break;
        start = end + 1;
    }
    return false;
}

bool picker_entry_allowed(const std::wstring& name, bool is_dir, const std::wstring& pattern)
{
    if (is_dir)
        return true;
    const std::wstring p = trim(pattern);
    if (p.empty() || p == L"*.*" || p == L"*")
        return true;
    return picker_pattern_matches(name, p);
}

bool write_picker_text_file(const std::wstring& path, const std::wstring& text)
{
    if (path.empty())
        return false;
    const std::wstring temp = path + L".tmp" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                              std::to_wstring(GetCurrentThreadId());
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    const DWORD bytes = static_cast<DWORD>(text.size() * sizeof(wchar_t));
    DWORD written = 0;
    bool ok = bytes == 0 || (WriteFile(file, text.data(), bytes, &written, nullptr) && written == bytes);
    if (ok)
        ok = FlushFileBuffers(file) != FALSE;
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(temp.c_str());
        return false;
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

bool read_picker_text_file(const std::wstring& path, std::wstring& text)
{
    text.clear();
    if (path.empty())
        return false;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(file);
        return false;
    }
    const DWORD bytes = static_cast<DWORD>(size.QuadPart);
    std::wstring raw(bytes / sizeof(wchar_t), L'\0');
    DWORD read = 0;
    const bool ok = bytes == 0 || (ReadFile(file, raw.data(), bytes, &read, nullptr) && read == bytes);
    CloseHandle(file);
    if (!ok)
        return false;
    if (!raw.empty() && raw[0] == static_cast<wchar_t>(0xFEFF))
        raw.erase(raw.begin());
    text = std::move(raw);
    return true;
}

}  // namespace core
