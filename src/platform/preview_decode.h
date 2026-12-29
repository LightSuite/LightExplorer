#pragma once

#include <string>

#include "core/platform.h"

namespace platform {

// Worker-safe preview decode: text, native images (WIC), PDF first page (Windows.Data.Pdf),
// embedded Adobe previews (PSD/PSB/AI/EPS/INDD) and shell thumbnail handlers for audio/video/
// office/Adobe shell providers. Never touches the UI; checks `cancel` between stages.
bool decode_preview_file(const std::wstring& path, int max_w, int max_h, core::CancelToken* cancel,
                         core::PreviewResult& result);

}  // namespace platform
