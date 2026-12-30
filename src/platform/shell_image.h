#pragma once

#include <atomic>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "core/platform.h"

namespace platform::shell_image {

// Converts shell icons/bitmaps into premultiplied BGRA images (what Canvas::blend_premul
// expects). DrawIconEx returns premultiplied pixels; IShellItemImageFactory HBITMAPs carry
// straight alpha and are premultiplied here.
bool hicon_to_premul(HICON hicon, int px, core::IconImage& out);
bool hbitmap_to_premul(HBITMAP hbmp, core::IconImage& out);

// Resizes a premultiplied image (bilinear); scale_to_fit keeps aspect ratio.
core::IconImage scale_to_fit(const core::IconImage& src, int max_px);
core::IconImage scale_square(const core::IconImage& src, int px);

// Shell calls; invoke on a COM-initialized thread (STA recommended for shell extensions).
// Path icons resolve .lnk target icons (optional shortcut overlay), program icons, folder
// icons and registered shell handlers. Extension icons use SHGFI_USEFILEATTRIBUTES (in-memory
// system image list, no per-file disk access).
bool shell_icon_from_path(const std::wstring& path, int px, bool link_overlay, core::IconImage& out);
bool shell_icon_from_extension(const std::wstring& name, int px, core::IconImage& out);
// Stock Windows 11 folder icon (SHGFI_USEFILEATTRIBUTES directory) from the system image list.
bool shell_folder_icon(int px, core::IconImage& out);
// Returns real thumbnails for images/videos/documents and content previews for folders
// (SIIGBF_THUMBNAILONLY); fails when the shell has no thumbnail for the item.
// `cancel` is checked after acquiring the serialized shell slot so queued stale requests bail
// out without blocking newer folder icons/thumbnails behind them.
bool shell_thumbnail_from_path(const std::wstring& path, int px, core::IconImage& out,
                               const std::atomic<bool>* cancel = nullptr);

}  // namespace platform::shell_image
