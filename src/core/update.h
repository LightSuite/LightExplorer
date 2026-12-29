#pragma once

#include <string>
#include <vector>

// Pure update/release helpers (no Win32/network). Used by the in-app updater.
namespace core {

constexpr wchar_t kUpdateApiUrl[] =
    L"https://api.github.com/repos/LightSuite/LightExplorer/releases/latest";
constexpr wchar_t kUpdateRepoUrl[] = L"https://github.com/LightSuite/LightExplorer";
constexpr wchar_t kUpdateReleasesPrefix[] = L"https://github.com/LightSuite/LightExplorer/releases/";

struct UpdateAsset {
    std::wstring name;
    std::wstring url;
    unsigned long long size = 0;
};

struct UpdateReleaseInfo {
    std::wstring tag;
    std::wstring html_url;
    std::vector<UpdateAsset> assets;
    bool valid = false;
};

bool parse_version_int(const std::wstring& text, int& major, int& minor, int& patch);
// Returns -1, 0 or 1 comparing version strings such as "v0.1.9" / "0.1.8".
int compare_versions(const std::wstring& a, const std::wstring& b);

// Parses the flat GitHub "releases/latest" payload. html_url must start with
// kUpdateReleasesPrefix and the release must ship a setup (or portable zip) asset.
UpdateReleaseInfo parse_latest_release_json(const std::wstring& json);
const UpdateAsset* pick_setup_asset(const UpdateReleaseInfo& info);
const UpdateAsset* pick_zip_asset(const UpdateReleaseInfo& info);
// Prefers the per-user setup .exe; falls back to the portable win64 zip.
const UpdateAsset* pick_install_asset(const UpdateReleaseInfo& info, bool& is_setup);
const UpdateAsset* find_checksum_asset(const UpdateReleaseInfo& info, const UpdateAsset& asset);
bool is_allowed_update_url(const std::wstring& url);
std::wstring extract_sha256_hex(const std::wstring& text);
bool sha256_equal_hex(const std::wstring& a, const std::wstring& b);

}  // namespace core
