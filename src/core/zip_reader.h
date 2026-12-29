#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace core {

// Minimal raw DEFLATE (RFC 1951) decoder for OOXML/ZIP entries; no zlib dependency.
// `max_out` caps decompressed bytes to protect against zip bombs.
bool inflate_raw_deflate(const unsigned char* data, size_t size, size_t max_out,
                         std::vector<unsigned char>& out);

// UTF-8 -> UTF-16 for ZIP names and XML text (BMP + surrogate pairs; invalid bytes -> U+FFFD).
std::wstring utf8_to_wstring(const std::string& s);

struct ZipEntry {
    std::string name;
    uint16_t flags = 0;
    uint16_t method = 0;
    uint32_t crc = 0;
    uint64_t comp_size = 0;
    uint64_t uncomp_size = 0;
    uint64_t local_offset = 0;
    bool encrypted = false;
    bool is_dir = false;
};

// Central-directory-only ZIP reader (no extraction during parse). Supports standard ZIP and
// ZIP64 EOCD / extra fields, UTF-8 names, encrypted flag, bounded entry capture. The source
// bytes must outlive the archive object.
class ZipArchive {
public:
    bool parse(const std::vector<unsigned char>& data, size_t max_entries = 2048);
    bool parsed() const { return parsed_; }
    size_t total_entries() const { return total_entries_; }
    bool entries_truncated() const { return entries_truncated_; }
    const std::vector<ZipEntry>& entries() const { return entries_; }
    const ZipEntry* find(const std::string& name) const;
    // Extraction is only used by trusted OOXML parsing (never for ZIP listing preview).
    bool extract(const std::string& name, std::vector<unsigned char>& out, size_t max_out = 16u * 1024u * 1024u) const;
    bool extract_entry(const ZipEntry& entry, std::vector<unsigned char>& out, size_t max_out) const;

private:
    const unsigned char* data_ = nullptr;
    size_t size_ = 0;
    bool parsed_ = false;
    size_t total_entries_ = 0;
    bool entries_truncated_ = false;
    std::vector<ZipEntry> entries_;
};

}  // namespace core
