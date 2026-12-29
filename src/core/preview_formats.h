#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace core {

// Bounded parser helpers for preview extraction from container formats that Windows does
// not decode natively on a clean machine (Adobe PSD/PSB/AI/EPS/INDD and XMP thumbnails).
// All functions are pure byte-in/bytes-out and never throw on truncated/corrupt input.

// True when the buffer begins with a PDF header ("%PDF-") within the first 1024 bytes.
bool preview_bytes_are_pdf(const std::vector<unsigned char>& data);

// Photoshop PSD (v1) / PSB (v2): extracts the embedded JPEG thumbnail from image resource
// 1036 (0x040C) or legacy 1033 (0x0409). Returns false when absent/corrupt.
bool extract_psd_thumbnail(const std::vector<unsigned char>& data, std::vector<unsigned char>& out);

// Photoshop PSD/PSB merged composite image: decodes the flattened image data section for
// 8-bit RGB/RGBA documents with raw (0) or PackBits RLE (1) compression into premultiplied
// BGRA. Used for sharp fullscreen previews when the embedded thumbnail is too small.
bool decode_psd_composite(const std::vector<unsigned char>& data, int& w, int& h,
                          std::vector<uint32_t>& bgra);

// XMP thumbnail: decodes base64 payloads in xmpGImg:image / Thumbnails elements or data: URIs.
bool extract_xmp_thumbnail(const std::vector<unsigned char>& data, std::vector<unsigned char>& out);

// Best-effort JPEG SOI/EOI scan (INDD proprietary containers that carry a raw JPEG preview).
bool extract_embedded_jpeg(const std::vector<unsigned char>& data, std::vector<unsigned char>& out);

// ID3v2 APIC (attached picture) extraction from MP3 tags; returns JPEG/PNG bytes.
bool extract_id3_apic(const std::vector<unsigned char>& data, std::vector<unsigned char>& out);
// ID3v2 basic tags summary (title · artist · album) for the audio preview caption.
std::wstring extract_id3_summary(const std::vector<unsigned char>& data);

// DOS EPS binary header TIFF preview, or EPSI %%BeginPreview hex bitmap converted to BMP.
bool extract_eps_preview(const std::vector<unsigned char>& data, std::vector<unsigned char>& out);

// Base64 decode (whitespace ignored); returns false on invalid characters or overflow.
bool base64_decode(const char* text, size_t size, std::vector<unsigned char>& out);

}  // namespace core
