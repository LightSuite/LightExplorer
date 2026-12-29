#include "core/preview_formats.h"

#include <algorithm>
#include <cstring>

namespace core {

namespace {

uint16_t rd16be(const unsigned char* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
uint32_t rd32be(const unsigned char* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}
uint32_t rd32le(const unsigned char* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint64_t rd64be(const unsigned char* p)
{
    return (static_cast<uint64_t>(rd32be(p)) << 32) | static_cast<uint64_t>(rd32be(p + 4));
}

bool is_jpeg(const std::vector<unsigned char>& v)
{
    return v.size() >= 4 && v[0] == 0xFF && v[1] == 0xD8 && v[2] == 0xFF;
}
bool is_png(const std::vector<unsigned char>& v)
{
    return v.size() >= 8 && v[0] == 0x89 && v[1] == 'P' && v[2] == 'N' && v[3] == 'G';
}
bool plausible_image(const std::vector<unsigned char>& v)
{
    return is_jpeg(v) || is_png(v) || (v.size() >= 4 && v[0] == 'G' && v[1] == 'I' && v[2] == 'F') ||
           (v.size() >= 4 && v[0] == 'B' && v[1] == 'M') ||
           (v.size() >= 4 && ((v[0] == 'I' && v[1] == 'I') || (v[0] == 'M' && v[1] == 'M')));
}

void put16le(std::vector<unsigned char>& v, uint16_t x)
{
    v.push_back(static_cast<unsigned char>(x & 0xFF));
    v.push_back(static_cast<unsigned char>((x >> 8) & 0xFF));
}
void put32le(std::vector<unsigned char>& v, uint32_t x)
{
    v.push_back(static_cast<unsigned char>(x & 0xFF));
    v.push_back(static_cast<unsigned char>((x >> 8) & 0xFF));
    v.push_back(static_cast<unsigned char>((x >> 16) & 0xFF));
    v.push_back(static_cast<unsigned char>((x >> 24) & 0xFF));
}

int hex_nibble(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool extract_epsi(const std::vector<unsigned char>& data, std::vector<unsigned char>& out)
{
    const char* kMarker = "%%BeginPreview:";
    const size_t marker_len = std::strlen(kMarker);
    size_t pos = std::string::npos;
    for (size_t i = 0; i + marker_len <= data.size(); ++i) {
        if (std::memcmp(data.data() + i, kMarker, marker_len) == 0) {
            pos = i + marker_len;
            break;
        }
    }
    if (pos == std::string::npos)
        return false;
    // Header: width height depth nlines (decimal) followed by newline.
    long vals[4] = { 0, 0, 0, 0 };
    for (int k = 0; k < 4; ++k) {
        while (pos < data.size() && (data[pos] == ' ' || data[pos] == '\t'))
            ++pos;
        long v = 0;
        bool any = false;
        while (pos < data.size() && data[pos] >= '0' && data[pos] <= '9') {
            v = v * 10 + (data[pos] - '0');
            if (v > 100000)
                return false;
            any = true;
            ++pos;
        }
        if (!any)
            return false;
        vals[k] = v;
    }
    while (pos < data.size() && data[pos] != '\n' && data[pos] != '\r')
        ++pos;
    if (pos >= data.size())
        return false;
    const long w = vals[0], h = vals[1], depth = vals[2];
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || (depth != 1 && depth != 8))
        return false;
    const size_t row_bytes = static_cast<size_t>((w * depth + 7) / 8);
    const size_t need = row_bytes * static_cast<size_t>(h);
    if (need == 0 || need > 8u * 1024u * 1024u)
        return false;
    std::vector<unsigned char> raw;
    raw.reserve(need);
    int hi = -1;
    for (size_t i = pos; i < data.size() && raw.size() < need; ++i) {
        const unsigned char c = data[i];
        if (c == '%' && i + 1 < data.size() && data[i + 1] == '%')
            break;
        const int n = hex_nibble(c);
        if (n < 0)
            continue;
        if (hi < 0) {
            hi = n;
        } else {
            raw.push_back(static_cast<unsigned char>((hi << 4) | n));
            hi = -1;
        }
    }
    if (raw.size() < need)
        return false;
    // Emit a 24-bit bottom-up BMP; 1-bit EPS preview treats 1 as white/0 as black.
    const uint32_t out_stride = (static_cast<uint32_t>(w) * 3u + 3u) & ~3u;
    const uint32_t pixel_bytes = out_stride * static_cast<uint32_t>(h);
    out.clear();
    out.reserve(54 + pixel_bytes);
    out.push_back('B');
    out.push_back('M');
    put32le(out, 54 + pixel_bytes);
    put16le(out, 0);
    put16le(out, 0);
    put32le(out, 54);
    put32le(out, 40);
    put32le(out, static_cast<uint32_t>(w));
    put32le(out, static_cast<uint32_t>(h));
    put16le(out, 1);
    put16le(out, 24);
    put32le(out, 0);
    put32le(out, pixel_bytes);
    put32le(out, 2835);
    put32le(out, 2835);
    put32le(out, 0);
    put32le(out, 0);
    out.resize(54 + pixel_bytes, 0);
    for (long y = 0; y < h; ++y) {
        const long src_y = h - 1 - y;
        const unsigned char* src = raw.data() + static_cast<size_t>(src_y) * row_bytes;
        unsigned char* dst = out.data() + 54 + static_cast<size_t>(y) * out_stride;
        for (long x = 0; x < w; ++x) {
            unsigned char v = 0;
            if (depth == 1) {
                const int bit = (src[x / 8] >> (7 - (x % 8))) & 1;
                v = bit ? 255 : 0;
            } else {
                v = src[x];
            }
            dst[x * 3 + 0] = v;
            dst[x * 3 + 1] = v;
            dst[x * 3 + 2] = v;
        }
    }
    return true;
}

}  // namespace

bool preview_bytes_are_pdf(const std::vector<unsigned char>& data)
{
    const size_t limit = std::min<size_t>(data.size(), 1024);
    if (limit < 5)
        return false;
    for (size_t i = 0; i + 5 <= limit; ++i) {
        if (std::memcmp(data.data() + i, "%PDF-", 5) == 0)
            return true;
    }
    return false;
}

bool extract_psd_thumbnail(const std::vector<unsigned char>& data, std::vector<unsigned char>& out)
{
    out.clear();
    if (data.size() < 30 || std::memcmp(data.data(), "8BPS", 4) != 0)
        return false;
    const uint16_t version = rd16be(data.data() + 4);
    if (version != 1 && version != 2)
        return false;
    size_t pos = 26;
    const bool psb = version == 2;
    // Color mode data and image resources always use 4-byte lengths (PSB only widens the
    // layer/mask length and RLE row counts).
    if (pos + 4 > data.size())
        return false;
    uint64_t color_len = rd32be(data.data() + pos);
    pos += 4;
    if (color_len > data.size() - pos)
        return false;
    pos += static_cast<size_t>(color_len);
    if (pos + 4 > data.size())
        return false;
    uint64_t res_len = rd32be(data.data() + pos);
    pos += 4;
    if (res_len > data.size() - pos)
        return false;
    const size_t res_end = pos + static_cast<size_t>(res_len);
    (void)psb;

    std::vector<unsigned char> thumb1036, thumb1033;
    while (pos + 12 <= res_end) {
        if (std::memcmp(data.data() + pos, "8BIM", 4) != 0) {
            // Skip padding byte(s) defensively; scan forward to next 8BIM signature.
            bool found = false;
            for (size_t scan = pos + 1; scan + 12 <= res_end; ++scan) {
                if (std::memcmp(data.data() + scan, "8BIM", 4) == 0) {
                    pos = scan;
                    found = true;
                    break;
                }
            }
            if (!found)
                break;
        }
        const uint16_t id = rd16be(data.data() + pos + 4);
        size_t p = pos + 6;
        if (p >= res_end)
            break;
        const unsigned char name_len = data[p];
        p += 1 + name_len;
        if ((1 + name_len) & 1)
            ++p;  // Pascal string padded to even length
        if (p + 4 > res_end)
            break;
        const uint32_t size = rd32be(data.data() + p);
        p += 4;
        if (size > res_end - p)
            break;
        const size_t block_end = p + size;
        if ((id == 1036 || id == 1033) && size >= 28) {
            // 28-byte thumbnail header: format(4)=1 kJpegRGB, width, height, widthbytes,
            // total_size (raw), compressed JFIF size, bits_per_pixel(2), planes(2), then JFIF.
            const uint32_t format = rd32be(data.data() + p);
            const uint32_t compressed = rd32be(data.data() + p + 20);
            const size_t payload = p + 28;
            const size_t avail = block_end - payload;
            size_t take = (compressed > 8 && compressed <= avail) ? compressed : avail;
            if (take > 8 && (format == 1 || format == 0) && data[payload] == 0xFF && data[payload + 1] == 0xD8) {
                std::vector<unsigned char> cand(data.begin() + static_cast<std::ptrdiff_t>(payload),
                                                data.begin() + static_cast<std::ptrdiff_t>(payload + take));
                // Trim trailing resource padding after the JPEG EOI marker.
                for (size_t j = 2; j + 1 < cand.size(); ++j) {
                    if (cand[j] == 0xFF && cand[j + 1] == 0xD9) {
                        cand.resize(j + 2);
                        break;
                    }
                }
                if (is_jpeg(cand)) {
                    if (id == 1036)
                        thumb1036 = std::move(cand);
                    else
                        thumb1033 = std::move(cand);
                }
            }
        }
        pos = block_end + (size & 1u);
        if (pos > res_end)
            break;
    }
    if (!thumb1036.empty()) {
        out = std::move(thumb1036);
        return true;
    }
    if (!thumb1033.empty()) {
        out = std::move(thumb1033);
        return true;
    }
    return false;
}

bool base64_decode(const char* text, size_t size, std::vector<unsigned char>& out)
{
    out.clear();
    if (!text)
        return false;
    auto val = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+' || c == '-') return 62;
        if (c == '/' || c == '_') return 63;
        return -1;
    };
    int buffer = 0, bits = 0, pad = 0;
    out.reserve(size * 3 / 4 + 4);
    for (size_t i = 0; i < size; ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            continue;
        if (c == '=') {
            ++pad;
            continue;
        }
        if (pad > 0)
            return false;
        const int v = val(c);
        if (v < 0) {
            if (!out.empty())
                break;  // trailing markup after a valid payload
            return false;
        }
        buffer = (buffer << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<unsigned char>((buffer >> bits) & 0xFF));
            if (out.size() > 16u * 1024u * 1024u)
                return false;
        }
    }
    return !out.empty();
}

bool extract_xmp_thumbnail(const std::vector<unsigned char>& data, std::vector<unsigned char>& out)
{
    out.clear();
    if (data.empty())
        return false;
    const std::string text(reinterpret_cast<const char*>(data.data()), data.size());
    auto try_b64 = [&](size_t start, size_t end) -> bool {
        while (start < end && (text[start] == ' ' || text[start] == '\t' || text[start] == '\r' ||
                               text[start] == '\n' || text[start] == '"' || text[start] == '\''))
            ++start;
        std::vector<unsigned char> decoded;
        if (!base64_decode(text.data() + start, end - start, decoded))
            return false;
        if (!plausible_image(decoded))
            return false;
        out = std::move(decoded);
        return true;
    };
    // XML elements ending in ":image" (xapGImg:image / xmpGImg:image) or "<...Thumbnail...>".
    size_t pos = 0;
    while ((pos = text.find(":image", pos)) != std::string::npos) {
        const size_t gt = text.find('>', pos);
        if (gt == std::string::npos)
            break;
        const size_t lt = text.find('<', gt + 1);
        if (lt == std::string::npos)
            break;
        if (try_b64(gt + 1, lt))
            return true;
        pos = lt;
    }
    pos = 0;
    while ((pos = text.find("data:image/", pos)) != std::string::npos) {
        const size_t comma = text.find(',', pos);
        if (comma == std::string::npos)
            break;
        const size_t semi = text.find(';', pos);
        if (semi == std::string::npos || semi > comma || text.compare(semi, 7, ";base64") != 0) {
            pos = comma + 1;
            continue;
        }
        size_t end = text.find_first_of("\"'<> \t\r\n", comma + 1);
        if (end == std::string::npos)
            end = text.size();
        if (try_b64(comma + 1, end))
            return true;
        pos = end;
    }
    return false;
}

bool extract_id3_apic(const std::vector<unsigned char>& data, std::vector<unsigned char>& out)
{
    out.clear();
    if (data.size() < 10 || data[0] != 'I' || data[1] != 'D' || data[2] != '3')
        return false;
    const unsigned char ver_major = data[3];
    const unsigned char flags = data[5];
    if (ver_major < 2 || ver_major > 4)
        return false;
    const size_t tag_size = (static_cast<size_t>(data[6] & 0x7F) << 21) |
                            (static_cast<size_t>(data[7] & 0x7F) << 14) |
                            (static_cast<size_t>(data[8] & 0x7F) << 7) | static_cast<size_t>(data[9] & 0x7F);
    size_t pos = 10;
    if (flags & 0x40) {  // extended header
        if (pos + 4 > data.size())
            return false;
        const size_t ext = ver_major == 4 ? ((static_cast<size_t>(data[pos]) << 21) |
                                              (static_cast<size_t>(data[pos + 1] & 0x7F) << 14) |
                                              (static_cast<size_t>(data[pos + 2] & 0x7F) << 7) |
                                              static_cast<size_t>(data[pos + 3] & 0x7F))
                                          : ((static_cast<size_t>(data[pos]) << 24) |
                                             (static_cast<size_t>(data[pos + 1]) << 16) |
                                             (static_cast<size_t>(data[pos + 2]) << 8) |
                                             static_cast<size_t>(data[pos + 3]));
        if (ext > tag_size || pos + ext > data.size())
            return false;
        pos += ext;
    }
    const size_t tag_end = std::min(data.size(), 10 + std::min(tag_size, data.size() - 10));
    while (pos < tag_end) {
        size_t frame_size = 0;
        size_t header_size = 0;
        bool is_apic = false;
        if (ver_major == 2) {
            if (pos + 6 > tag_end)
                break;
            is_apic = std::memcmp(data.data() + pos, "PIC", 3) == 0;
            frame_size = (static_cast<size_t>(data[pos + 3]) << 16) |
                         (static_cast<size_t>(data[pos + 4]) << 8) | static_cast<size_t>(data[pos + 5]);
            header_size = 6;
        } else {
            if (pos + 10 > tag_end)
                break;
            is_apic = std::memcmp(data.data() + pos, "APIC", 4) == 0;
            if (ver_major == 4) {
                frame_size = (static_cast<size_t>(data[pos + 4] & 0x7F) << 21) |
                             (static_cast<size_t>(data[pos + 5] & 0x7F) << 14) |
                             (static_cast<size_t>(data[pos + 6] & 0x7F) << 7) |
                             static_cast<size_t>(data[pos + 7] & 0x7F);
            } else {
                frame_size = (static_cast<size_t>(data[pos + 4]) << 24) |
                             (static_cast<size_t>(data[pos + 5]) << 16) |
                             (static_cast<size_t>(data[pos + 6]) << 8) |
                             static_cast<size_t>(data[pos + 7]);
            }
            header_size = 10;
        }
        if (frame_size == 0 || pos + header_size + frame_size > tag_end)
            break;
        const size_t body = pos + header_size;
        const size_t body_end = body + frame_size;
        if (is_apic) {
            size_t p = body;
            if (ver_major == 2) {
                if (p + 6 > body_end)
                    return false;
                p += 3;  // 3-byte image format ("JPG"/"PNG")
            } else {
                if (p >= body_end)
                    return false;
                const unsigned char encoding = data[p++];
                (void)encoding;
                // MIME string is latin1 NUL-terminated.
                while (p < body_end && data[p] != 0)
                    ++p;
                if (p >= body_end)
                    return false;
                ++p;  // NUL
            }
            if (p >= body_end)
                return false;
            ++p;  // picture type
            // Description: UTF-16 encodings (1/2) end on an aligned 00 00; others on 00.
            unsigned char encoding = 0;
            if (ver_major != 2 && body < body_end)
                encoding = data[body];
            if (ver_major != 2 && (encoding == 1 || encoding == 2)) {
                while (p + 1 < body_end && !(data[p] == 0 && data[p + 1] == 0))
                    p += 2;
                p = std::min(body_end, p + 2);
            } else {
                while (p < body_end && data[p] != 0)
                    ++p;
                if (p < body_end)
                    ++p;
            }
            if (p < body_end) {
                const unsigned char* img = data.data() + p;
                const size_t len = body_end - p;
                if ((len >= 4 && img[0] == 0xFF && img[1] == 0xD8) ||
                    (len >= 8 && img[0] == 0x89 && img[1] == 'P' && img[2] == 'N' && img[3] == 'G')) {
                    out.assign(img, img + len);
                    return true;
                }
            }
        }
        pos = body_end;
    }
    return false;
}

std::wstring extract_id3_summary(const std::vector<unsigned char>& data)
{
    if (data.size() < 10 || data[0] != 'I' || data[1] != 'D' || data[2] != '3')
        return std::wstring();
    const unsigned char ver = data[3];
    if (ver < 3 || ver > 4)
        return std::wstring();
    const size_t tag_size = (static_cast<size_t>(data[6] & 0x7F) << 21) |
                            (static_cast<size_t>(data[7] & 0x7F) << 14) |
                            (static_cast<size_t>(data[8] & 0x7F) << 7) | static_cast<size_t>(data[9] & 0x7F);
    const size_t tag_end = std::min(data.size(), 10 + std::min(tag_size, data.size() - 10));
    auto decode_text = [](const unsigned char* p, size_t len) -> std::wstring {
        if (len < 2)
            return std::wstring();
        const unsigned char enc = p[0];
        const unsigned char* s = p + 1;
        size_t n = len - 1;
        while (n > 0 && s[n - 1] == 0)
            --n;
        std::wstring out;
        if (enc == 0) {
            for (size_t i = 0; i < n; ++i)
                out.push_back(static_cast<wchar_t>(s[i]));
        } else if (enc == 3) {
            size_t i = 0;
            while (i < n) {
                const unsigned char c = s[i];
                uint32_t cp = 0;
                if (c < 0x80) {
                    cp = c;
                    i += 1;
                } else if ((c & 0xE0) == 0xC0 && i + 1 < n) {
                    cp = ((c & 0x1F) << 6) | (s[i + 1] & 0x3F);
                    i += 2;
                } else if ((c & 0xF0) == 0xE0 && i + 2 < n) {
                    cp = ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
                    i += 3;
                } else {
                    cp = '?';
                    i += 1;
                }
                out.push_back(static_cast<wchar_t>(cp));
            }
        } else if (enc == 1 || enc == 2) {
            size_t i = 0;
            if (n >= 2 && ((enc == 1 && s[0] == 0xFF && s[1] == 0xFE) || (enc == 2 && s[0] == 0xFE && s[1] == 0xFF)))
                i = 2;
            while (i + 1 < n) {
                const uint32_t u = enc == 1 ? (s[i] | (static_cast<uint32_t>(s[i + 1]) << 8))
                                            : ((static_cast<uint32_t>(s[i]) << 8) | s[i + 1]);
                if (u >= 0xD800 && u <= 0xDBFF && i + 3 < n) {
                    const uint32_t lo = enc == 1 ? (s[i + 2] | (static_cast<uint32_t>(s[i + 3]) << 8))
                                                 : ((static_cast<uint32_t>(s[i + 2]) << 8) | s[i + 3]);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        out.push_back(static_cast<wchar_t>(0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00)));
                        i += 4;
                        continue;
                    }
                }
                out.push_back(static_cast<wchar_t>(u));
                i += 2;
            }
        }
        return out;
    };
    std::wstring title, artist, album;
    size_t pos = 10;
    while (pos + 10 <= tag_end) {
        const bool v4 = ver == 4;
        const size_t size = v4 ? ((static_cast<size_t>(data[pos + 4] & 0x7F) << 21) |
                                 (static_cast<size_t>(data[pos + 5] & 0x7F) << 14) |
                                 (static_cast<size_t>(data[pos + 6] & 0x7F) << 7) |
                                 static_cast<size_t>(data[pos + 7] & 0x7F))
                               : ((static_cast<size_t>(data[pos + 4]) << 24) |
                                  (static_cast<size_t>(data[pos + 5]) << 16) |
                                  (static_cast<size_t>(data[pos + 6]) << 8) |
                                  static_cast<size_t>(data[pos + 7]));
        const size_t body = pos + 10;
        if (size == 0 || body + size > tag_end)
            break;
        if (std::memcmp(data.data() + pos, "TIT2", 4) == 0)
            title = decode_text(data.data() + body, size);
        else if (std::memcmp(data.data() + pos, "TPE1", 4) == 0)
            artist = decode_text(data.data() + body, size);
        else if (std::memcmp(data.data() + pos, "TALB", 4) == 0)
            album = decode_text(data.data() + body, size);
        pos = body + size;
    }
    std::wstring out;
    auto add = [&](const std::wstring& v) {
        if (v.empty())
            return;
        if (!out.empty())
            out += L" \u00B7 ";
        out += v;
    };
    add(title);
    add(artist);
    add(album);
    return out;
}

bool extract_embedded_jpeg(const std::vector<unsigned char>& data, std::vector<unsigned char>& out)
{
    out.clear();
    if (data.size() < 128)
        return false;
    const size_t limit = std::min<size_t>(data.size(), 64u * 1024u * 1024u);
    for (size_t i = 0; i + 3 < limit; ++i) {
        if (!(data[i] == 0xFF && data[i + 1] == 0xD8 && data[i + 2] == 0xFF))
            continue;
        // Find the matching EOI; allow nested? JPEG entropy never contains FFD9 except EOI.
        for (size_t j = i + 3; j + 1 < limit; ++j) {
            if (data[j] == 0xFF && data[j + 1] == 0xD9) {
                const size_t len = j + 2 - i;
                if (len >= 128 && len <= 12u * 1024u * 1024u) {
                    out.assign(data.begin() + static_cast<std::ptrdiff_t>(i),
                               data.begin() + static_cast<std::ptrdiff_t>(j + 2));
                    return true;
                }
                break;
            }
        }
    }
    return false;
}

bool decode_psd_composite(const std::vector<unsigned char>& data, int& w, int& h,
                          std::vector<uint32_t>& bgra)
{
    w = 0;
    h = 0;
    bgra.clear();
    if (data.size() < 30 || std::memcmp(data.data(), "8BPS", 4) != 0)
        return false;
    const uint16_t version = rd16be(data.data() + 4);
    if (version != 1 && version != 2)
        return false;
    const bool psb = version == 2;
    const uint16_t channels = rd16be(data.data() + 12);
    const uint32_t height = rd32be(data.data() + 14);
    const uint32_t width = rd32be(data.data() + 18);
    const uint16_t depth = rd16be(data.data() + 22);
    const uint16_t mode = rd16be(data.data() + 24);
    if (channels < 3 || channels > 6 || width == 0 || height == 0 || width > 16384 || height > 16384 ||
        depth != 8 || mode != 3)  // 8-bit RGB/RGBA only
        return false;
    if (static_cast<uint64_t>(width) * height > 64u * 1024u * 1024u)
        return false;
    size_t pos = 26;
    if (pos + 4 > data.size())
        return false;
    const uint64_t color_len = rd32be(data.data() + pos);
    pos += 4;
    if (color_len > data.size() - pos)
        return false;
    pos += static_cast<size_t>(color_len);
    if (pos + 4 > data.size())
        return false;
    const uint64_t res_len = rd32be(data.data() + pos);
    pos += 4;
    if (res_len > data.size() - pos)
        return false;
    pos += static_cast<size_t>(res_len);
    // Layer and mask information length: 4 bytes PSD, 8 bytes PSB.
    if (psb) {
        if (pos + 8 > data.size())
            return false;
        const uint64_t layer_len = rd64be(data.data() + pos);
        pos += 8;
        if (layer_len > data.size() - pos)
            return false;
        pos += static_cast<size_t>(layer_len);
    } else {
        if (pos + 4 > data.size())
            return false;
        const uint64_t layer_len = rd32be(data.data() + pos);
        pos += 4;
        if (layer_len > data.size() - pos)
            return false;
        pos += static_cast<size_t>(layer_len);
    }
    if (pos + 2 > data.size())
        return false;
    const uint16_t compression = rd16be(data.data() + pos);
    pos += 2;
    if (compression != 0 && compression != 1)
        return false;  // ZIP variants fall back to the embedded thumbnail
    const size_t plane_size = static_cast<size_t>(width) * height;
    std::vector<unsigned char> planes(static_cast<size_t>(channels) * plane_size);
    if (compression == 0) {
        if (data.size() - pos < planes.size())
            return false;
        std::memcpy(planes.data(), data.data() + pos, planes.size());
    } else {
        // Row length table: channels * height entries (2 bytes PSD, 4 bytes PSB).
        const size_t count_bytes = psb ? 4 : 2;
        const size_t rows_entries = static_cast<size_t>(channels) * height;
        if (rows_entries > data.size() / count_bytes)
            return false;
        const size_t table_bytes = rows_entries * count_bytes;
        if (data.size() - pos < table_bytes)
            return false;
        std::vector<uint32_t> row_lengths(rows_entries);
        for (size_t i = 0; i < rows_entries; ++i) {
            const unsigned char* p = data.data() + pos + i * count_bytes;
            row_lengths[i] = psb ? rd32be(p) : rd16be(p);
        }
        pos += table_bytes;
        for (size_t ch = 0; ch < channels; ++ch) {
            unsigned char* out_plane = planes.data() + ch * plane_size;
            for (uint32_t y = 0; y < height; ++y) {
                const uint32_t len = row_lengths[ch * height + y];
                if (len > data.size() - pos)
                    return false;
                const unsigned char* src = data.data() + pos;
                size_t sp = 0;
                size_t dp = 0;
                unsigned char* dst = out_plane + static_cast<size_t>(y) * width;
                while (sp < len && dp < width) {
                    const signed char ctrl = static_cast<signed char>(src[sp++]);
                    if (ctrl >= 0) {
                        const size_t n = static_cast<size_t>(ctrl) + 1;
                        if (sp + n > len || dp + n > width)
                            return false;
                        std::memcpy(dst + dp, src + sp, n);
                        sp += n;
                        dp += n;
                    } else if (ctrl != -128) {
                        const size_t n = static_cast<size_t>(-ctrl) + 1;
                        if (sp >= len || dp + n > width)
                            return false;
                        const unsigned char v = src[sp++];
                        std::memset(dst + dp, v, n);
                        dp += n;
                    }
                }
                // PSD allows short rows; pad remaining bytes with 0 on malformed input.
                if (sp > len || dp < width)
                    return false;
                pos += len;
            }
        }
    }
    const bool has_alpha = channels >= 4;
    bgra.assign(plane_size, 0);
    const unsigned char* rp = planes.data();
    const unsigned char* gp = planes.data() + plane_size;
    const unsigned char* bp = planes.data() + 2 * plane_size;
    const unsigned char* ap = has_alpha ? planes.data() + 3 * plane_size : nullptr;
    for (size_t i = 0; i < plane_size; ++i) {
        uint32_t a = ap ? ap[i] : 255u;
        uint32_t r = rp[i], g = gp[i], b = bp[i];
        if (a != 255u) {
            r = (r * a + 127u) / 255u;
            g = (g * a + 127u) / 255u;
            b = (b * a + 127u) / 255u;
        }
        bgra[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
    w = static_cast<int>(width);
    h = static_cast<int>(height);
    return true;
}

bool extract_eps_preview(const std::vector<unsigned char>& data, std::vector<unsigned char>& out)
{
    out.clear();
    if (data.size() >= 30 && data[0] == 0xC5 && data[1] == 0xD0 && data[2] == 0xD3 && data[3] == 0xC6) {
        const uint32_t tiff_start = rd32le(data.data() + 20);
        const uint32_t tiff_len = rd32le(data.data() + 24);
        if (tiff_len > 4 && static_cast<uint64_t>(tiff_start) + tiff_len <= data.size()) {
            const unsigned char* t = data.data() + tiff_start;
            const bool tiff_sig = (t[0] == 'I' && t[1] == 'I') || (t[0] == 'M' && t[1] == 'M');
            if (tiff_sig) {
                out.assign(data.begin() + static_cast<std::ptrdiff_t>(tiff_start),
                           data.begin() + static_cast<std::ptrdiff_t>(tiff_start + tiff_len));
                return true;
            }
        }
    }
    return extract_epsi(data, out);
}

}  // namespace core
