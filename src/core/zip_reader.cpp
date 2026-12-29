#include "core/zip_reader.h"

#include <algorithm>
#include <cstring>

namespace core {

namespace {

struct BitReader {
    const unsigned char* data = nullptr;
    size_t size = 0;
    size_t pos = 0;
    uint32_t bitbuf = 0;
    int bitcnt = 0;

    bool need(int n)
    {
        while (bitcnt < n) {
            if (pos >= size)
                return false;
            bitbuf |= static_cast<uint32_t>(data[pos++]) << bitcnt;
            bitcnt += 8;
        }
        return true;
    }
    int bits(int n)
    {
        if (!need(n))
            return -1;
        const int v = static_cast<int>(bitbuf & ((1u << n) - 1u));
        bitbuf >>= n;
        bitcnt -= n;
        return v;
    }
    void align() { bitbuf = 0; bitcnt = 0; }
    bool byte(unsigned char& c)
    {
        if (pos >= size)
            return false;
        c = data[pos++];
        return true;
    }
    bool raw(unsigned char* dst, size_t n)
    {
        if (n > size - pos)
            return false;
        std::memcpy(dst, data + pos, n);
        pos += n;
        return true;
    }
};

struct Huffman {
    uint16_t counts[16] = {};
    std::vector<uint16_t> symbols;

    bool build(const uint8_t* lengths, size_t n)
    {
        std::memset(counts, 0, sizeof(counts));
        for (size_t i = 0; i < n; ++i) {
            if (lengths[i] > 15)
                return false;
            ++counts[lengths[i]];
        }
        counts[0] = 0;
        int left = 1;
        for (int len = 1; len <= 15; ++len) {
            left <<= 1;
            left -= counts[len];
            if (left < 0)
                return false;
        }
        uint16_t offs[16] = {};
        for (int len = 1; len < 15; ++len)
            offs[len + 1] = static_cast<uint16_t>(offs[len] + counts[len]);
        symbols.assign(n, 0);
        for (size_t i = 0; i < n; ++i) {
            if (lengths[i] != 0)
                symbols[offs[lengths[i]]++] = static_cast<uint16_t>(i);
        }
        return true;
    }

    int decode(BitReader& br) const
    {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= 15; ++len) {
            const int b = br.bits(1);
            if (b < 0)
                return -1;
            code |= b;
            const int count = counts[len];
            if (code - count < first)
                return symbols[static_cast<size_t>(index + (code - first))];
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }
};

uint16_t rd16(const unsigned char* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t rd32(const unsigned char* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint64_t rd64(const unsigned char* p) { return static_cast<uint64_t>(rd32(p)) | (static_cast<uint64_t>(rd32(p + 4)) << 32); }

const uint16_t kLengthBase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                   35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
const uint8_t kLengthExtra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                   3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
const uint16_t kDistBase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
                                  257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193,
                                  12289, 16385, 24577 };
const uint8_t kDistExtra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                                  7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

bool inflate_codes(BitReader& br, const Huffman& lit, const Huffman& dist, std::vector<unsigned char>& out,
                   size_t max_out)
{
    for (;;) {
        const int sym = lit.decode(br);
        if (sym < 0)
            return false;
        if (sym < 256) {
            if (out.size() >= max_out)
                return false;
            out.push_back(static_cast<unsigned char>(sym));
        } else if (sym == 256) {
            return true;
        } else {
            const int lidx = sym - 257;
            if (lidx < 0 || lidx >= 29)
                return false;
            const int extra = br.bits(kLengthExtra[lidx]);
            if (extra < 0)
                return false;
            const size_t len = static_cast<size_t>(kLengthBase[lidx] + extra);
            const int dsym = dist.decode(br);
            if (dsym < 0 || dsym >= 30)
                return false;
            const int dextra = br.bits(kDistExtra[dsym]);
            if (dextra < 0)
                return false;
            const size_t d = static_cast<size_t>(kDistBase[dsym] + dextra);
            if (d == 0 || d > out.size())
                return false;
            if (len > max_out - out.size())
                return false;
            const size_t start = out.size() - d;
            for (size_t i = 0; i < len; ++i)
                out.push_back(out[start + i]);
        }
    }
}

bool build_fixed(Huffman& lit, Huffman& dist)
{
    uint8_t ll[288];
    for (int i = 0; i < 144; ++i) ll[i] = 8;
    for (int i = 144; i < 256; ++i) ll[i] = 9;
    for (int i = 256; i < 280; ++i) ll[i] = 7;
    for (int i = 280; i < 288; ++i) ll[i] = 8;
    uint8_t dl[30];
    for (int i = 0; i < 30; ++i) dl[i] = 5;
    return lit.build(ll, 288) && dist.build(dl, 30);
}

bool build_dynamic(BitReader& br, Huffman& lit, Huffman& dist)
{
    const int hlit = br.bits(5);
    const int hdist = br.bits(5);
    const int hclen = br.bits(4);
    if (hlit < 0 || hdist < 0 || hclen < 0)
        return false;
    const int nlit = hlit + 257;
    const int ndist = hdist + 1;
    const int nclen = hclen + 4;
    if (nlit > 286 || ndist > 30 || nclen > 19)
        return false;
    static const uint8_t kOrder[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    uint8_t clen[19] = {};
    for (int i = 0; i < nclen; ++i) {
        const int v = br.bits(3);
        if (v < 0)
            return false;
        clen[kOrder[i]] = static_cast<uint8_t>(v);
    }
    Huffman clh;
    if (!clh.build(clen, 19))
        return false;
    uint8_t lengths[320] = {};
    int idx = 0;
    const int total = nlit + ndist;
    while (idx < total) {
        const int sym = clh.decode(br);
        if (sym < 0)
            return false;
        if (sym <= 15) {
            lengths[idx++] = static_cast<uint8_t>(sym);
        } else if (sym == 16) {
            if (idx == 0)
                return false;
            const int rep = br.bits(2);
            if (rep < 0)
                return false;
            const int n = rep + 3;
            if (idx + n > total)
                return false;
            for (int i = 0; i < n; ++i) {
                lengths[idx] = lengths[idx - 1];
                ++idx;
            }
        } else if (sym == 17) {
            const int rep = br.bits(3);
            if (rep < 0)
                return false;
            const int n = rep + 3;
            if (idx + n > total)
                return false;
            for (int i = 0; i < n; ++i)
                lengths[idx++] = 0;
        } else if (sym == 18) {
            const int rep = br.bits(7);
            if (rep < 0)
                return false;
            const int n = rep + 11;
            if (idx + n > total)
                return false;
            for (int i = 0; i < n; ++i)
                lengths[idx++] = 0;
        } else {
            return false;
        }
    }
    if (lengths[256] == 0)
        return false;
    return lit.build(lengths, static_cast<size_t>(nlit)) && dist.build(lengths + nlit, static_cast<size_t>(ndist));
}

}  // namespace

bool inflate_raw_deflate(const unsigned char* data, size_t size, size_t max_out, std::vector<unsigned char>& out)
{
    out.clear();
    if (!data || size == 0)
        return false;
    BitReader br{ data, size, 0, 0, 0 };
    for (;;) {
        const int final = br.bits(1);
        const int type = br.bits(2);
        if (final < 0 || type < 0)
            return false;
        if (type == 0) {
            br.align();
            unsigned char hdr[4];
            if (!br.raw(hdr, 4))
                return false;
            const uint16_t len = rd16(hdr);
            const uint16_t nlen = rd16(hdr + 2);
            if (static_cast<uint16_t>(~len) != nlen)
                return false;
            if (out.size() + len > max_out)
                return false;
            const size_t old = out.size();
            out.resize(old + len);
            if (len && !br.raw(out.data() + old, len))
                return false;
        } else if (type == 1 || type == 2) {
            Huffman lit, dist;
            if (type == 1) {
                if (!build_fixed(lit, dist))
                    return false;
            } else {
                if (!build_dynamic(br, lit, dist))
                    return false;
            }
            if (!inflate_codes(br, lit, dist, out, max_out))
                return false;
        } else {
            return false;
        }
        if (final)
            break;
    }
    return true;
}

std::wstring utf8_to_wstring(const std::string& s)
{
    std::wstring out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        uint32_t cp = 0xFFFD;
        if (c < 0x80) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            const uint32_t cp2 = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
            if (cp2 >= 0x80) {
                cp = cp2;
                i += 2;
            } else {
                ++i;
            }
        } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            const uint32_t cp3 = ((c & 0x0Fu) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
                                 (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
            if (cp3 >= 0x800) {
                cp = cp3;
                i += 3;
            } else {
                ++i;
            }
        } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
            const uint32_t cp4 = ((c & 0x07u) << 18) | ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 12) |
                                 ((static_cast<unsigned char>(s[i + 2]) & 0x3Fu) << 6) |
                                 (static_cast<unsigned char>(s[i + 3]) & 0x3Fu);
            if (cp4 >= 0x10000 && cp4 <= 0x10FFFF) {
                cp = cp4;
                i += 4;
            } else {
                ++i;
            }
        } else {
            ++i;
        }
        out.push_back(static_cast<wchar_t>(cp));
    }
    return out;
}

bool ZipArchive::parse(const std::vector<unsigned char>& data, size_t max_entries)
{
    parsed_ = false;
    entries_.clear();
    total_entries_ = 0;
    entries_truncated_ = false;
    data_ = data.data();
    size_ = data.size();
    if (size_ < 22)
        return false;
    // End of central directory: scan backwards bounded by max comment (65535).
    size_t eocd = SIZE_MAX;
    const size_t scan_min = size_ > 22 + 65535 ? size_ - 22 - 65535 : 0;
    for (size_t p = size_ - 22 + 1; p-- > scan_min;) {
        if (rd32(data_ + p) == 0x06054b50u) {
            const uint16_t comment = rd16(data_ + p + 20);
            if (p + 22 + comment <= size_) {
                eocd = p;
                break;
            }
        }
    }
    if (eocd == SIZE_MAX)
        return false;
    uint64_t total = rd16(data_ + eocd + 10);
    uint64_t cd_size = rd32(data_ + eocd + 12);
    uint64_t cd_off = rd32(data_ + eocd + 16);
    if (total == 0xFFFF || cd_size == 0xFFFFFFFFu || cd_off == 0xFFFFFFFFu) {
        if (eocd >= 20 && rd32(data_ + eocd - 20) == 0x07064b50u) {
            const uint64_t z64_off = rd64(data_ + eocd - 12);
            if (z64_off + 56 > size_ || rd32(data_ + z64_off) != 0x06064b50u)
                return false;
            total = rd64(data_ + z64_off + 32);
            cd_size = rd64(data_ + z64_off + 40);
            cd_off = rd64(data_ + z64_off + 48);
        } else {
            return false;
        }
    }
    if (cd_off > size_ || cd_size > size_ - cd_off)
        return false;
    total_entries_ = static_cast<size_t>(std::min<uint64_t>(total, SIZE_MAX));
    const size_t want = static_cast<size_t>(std::min<uint64_t>(total, max_entries));
    size_t pos = static_cast<size_t>(cd_off);
    const size_t cd_end = static_cast<size_t>(cd_off + cd_size);
    for (uint64_t i = 0; i < total; ++i) {
        if (pos + 46 > cd_end || rd32(data_ + pos) != 0x02014b50u)
            return false;
        const uint8_t* h = data_ + pos;
        ZipEntry e;
        e.flags = rd16(h + 8);
        e.method = rd16(h + 10);
        e.crc = rd32(h + 16);
        e.comp_size = rd32(h + 20);
        e.uncomp_size = rd32(h + 24);
        const uint16_t name_len = rd16(h + 28);
        const uint16_t extra_len = rd16(h + 30);
        const uint16_t comment_len = rd16(h + 32);
        e.local_offset = rd32(h + 42);
        const size_t body = pos + 46;
        if (body + name_len + extra_len + comment_len > cd_end)
            return false;
        e.name.assign(reinterpret_cast<const char*>(data_ + body), name_len);
        // ZIP64 extra field (0x0001): fields appear only for saturated 32-bit values.
        const unsigned char* xp = data_ + body + name_len;
        size_t xrem = extra_len;
        while (xrem >= 4) {
            const uint16_t xid = rd16(xp);
            const uint16_t xsz = rd16(xp + 2);
            if (xsz > xrem - 4)
                break;
            if (xid == 0x0001) {
                size_t off = 4;
                if (e.uncomp_size == 0xFFFFFFFFu && off + 8 <= 4u + xsz) {
                    e.uncomp_size = rd64(xp + off);
                    off += 8;
                }
                if (e.comp_size == 0xFFFFFFFFu && off + 8 <= 4u + xsz) {
                    e.comp_size = rd64(xp + off);
                    off += 8;
                }
                if (e.local_offset == 0xFFFFFFFFu && off + 8 <= 4u + xsz) {
                    e.local_offset = rd64(xp + off);
                    off += 8;
                }
            }
            xp += 4 + xsz;
            xrem -= 4 + xsz;
        }
        e.encrypted = (e.flags & 0x0001u) != 0;
        e.is_dir = !e.name.empty() && e.name.back() == '/';
        if (i < want)
            entries_.push_back(std::move(e));
        pos = body + name_len + extra_len + comment_len;
    }
    entries_truncated_ = total_entries_ > entries_.size();
    parsed_ = true;
    return true;
}

const ZipEntry* ZipArchive::find(const std::string& name) const
{
    for (const ZipEntry& e : entries_) {
        if (e.name.size() == name.size()) {
            bool eq = true;
            for (size_t i = 0; i < name.size(); ++i) {
                char a = e.name[i], b = name[i];
                if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
                if (a != b) {
                    eq = false;
                    break;
                }
            }
            if (eq)
                return &e;
        }
    }
    return nullptr;
}

bool ZipArchive::extract(const std::string& name, std::vector<unsigned char>& out, size_t max_out) const
{
    const ZipEntry* e = find(name);
    if (!e)
        return false;
    return extract_entry(*e, out, max_out);
}

bool ZipArchive::extract_entry(const ZipEntry& entry, std::vector<unsigned char>& out, size_t max_out) const
{
    out.clear();
    if (!parsed_ || !data_ || entry.encrypted)
        return false;
    if (entry.local_offset > size_ || entry.local_offset + 30 > size_ ||
        rd32(data_ + entry.local_offset) != 0x04034b50u)
        return false;
    const unsigned char* lh = data_ + entry.local_offset;
    const uint16_t name_len = rd16(lh + 26);
    const uint16_t extra_len = rd16(lh + 28);
    const uint64_t data_off = entry.local_offset + 30 + name_len + extra_len;
    if (data_off > size_ || entry.comp_size > size_ - data_off)
        return false;
    if (entry.method == 0) {
        if (entry.uncomp_size > max_out)
            return false;
        out.assign(data_ + data_off, data_ + data_off + static_cast<size_t>(entry.uncomp_size));
        return true;
    }
    if (entry.method == 8) {
        const size_t cap = static_cast<size_t>(std::min<uint64_t>(entry.uncomp_size ? entry.uncomp_size : max_out, max_out));
        if (!inflate_raw_deflate(data_ + data_off, static_cast<size_t>(entry.comp_size), cap, out))
            return false;
        if (entry.uncomp_size != 0 && out.size() != entry.uncomp_size)
            return false;
        return true;
    }
    return false;
}

}  // namespace core
