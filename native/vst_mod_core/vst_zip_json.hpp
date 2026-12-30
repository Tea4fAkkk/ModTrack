#pragma once

#include "vst_mod_types.hpp"
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace vstmod {

// Parse JSON string (tolerates UTF-8 BOM, // and /* */ comments, trailing commas for mod configs)
bool parse_json(const std::string& text, JsonValue& out, std::string& err);
std::string json_escape(const std::string& s);
std::string json_stringify(const JsonValue& v);

// Minimal streaming ZIP reader powered by zlib (never loads whole archive into RAM)
struct ZipEntryMeta {
    std::string name;
    uint16_t method = 0;          // 0=STORE, 8=DEFLATE
    uint32_t crc32 = 0;
    uint32_t comp_size = 0;
    uint32_t uncomp_size = 0;
    uint64_t local_header_offset = 0;
};

class StreamingZipReader {
public:
    StreamingZipReader() = default;
    ~StreamingZipReader();

    bool open(const std::string& path, std::string& err);
    void close();
    bool is_open() const { return fp_ != nullptr; }

    const std::vector<ZipEntryMeta>& entries() const { return entries_; }
    const ZipEntryMeta* find(const std::string& name) const;
    const ZipEntryMeta* find_ci(const std::string& name) const;

    // Extract small entry (< max_bytes) to memory
    bool read_entry(const ZipEntryMeta& e, std::vector<uint8_t>& out, std::string& err, uint64_t max_bytes = 32ULL * 1024 * 1024) const;
    bool read_entry_str(const ZipEntryMeta& e, std::string& out, std::string& err, uint64_t max_bytes = 16ULL * 1024 * 1024) const;

    // Stream large entry (like APK assets/game.droid) directly to callback/file using 64KB buffer
    bool stream_entry(const ZipEntryMeta& e,
                      const std::function<bool(const uint8_t*, size_t)>& sink,
                      std::string& err) const;

    // Extract entry directly to a file on disk
    bool extract_to_file(const ZipEntryMeta& e, const std::string& dst_path, std::string& err) const;

private:
    FILE* fp_ = nullptr;
    uint64_t file_size_ = 0;
    std::vector<ZipEntryMeta> entries_;
    std::unordered_map<std::string, size_t> index_;
    std::unordered_map<std::string, size_t> index_ci_;
};

// File & crypto helpers
bool read_file_bytes(const std::string& path, std::vector<uint8_t>& out, uint64_t max_bytes = 64ULL * 1024 * 1024);
bool read_file_text(const std::string& path, std::string& out, uint64_t max_bytes = 16ULL * 1024 * 1024);
bool replace_file_path(const std::string& tmp, const std::string& path);
bool write_file_bytes_atomic(const std::string& path, const void* data, size_t size);
bool ensure_dir_recursive(const std::string& dir);
bool file_exists_path(const std::string& path);
bool dir_exists_path(const std::string& path);
bool remove_file_path(const std::string& path);
bool remove_dir_recursive(const std::string& path);
std::vector<std::string> list_dir_entries(const std::string& dir);
std::string to_lower_ascii(const std::string& s);
std::string normalize_rel_path(const std::string& p);

// SHA-256 (self-contained, streaming)
class Sha256 {
public:
    Sha256();
    void update(const uint8_t* data, size_t len);
    std::string final_hex();
private:
    void transform(const uint8_t block[64]);
    uint32_t state_[8];
    uint64_t bitlen_;
    uint8_t buf_[64];
    size_t buflen_;
};

std::string sha256_string(const std::string& s);
std::string sha256_file_sample(const std::string& path); // fast header+tail+size hash for quick cache check
std::string sha256_file_full(const std::string& path);   // full streaming SHA-256 (64KB chunks, 0 RAM spike)

// Safe-mode boot circuit breaker (prevents bricking if a code mod crashes on startup)
struct SafeModeState {
    bool active_mod_available = false;
    bool safe_mode_triggered = false;
    std::string active_wad_path;
    std::string reason;
};

// Called by Android/iOS native hook RIGHT BEFORE loading game.droid / game.ios.
// If previous launch left boot_pending uncleared -> trips safe mode and returns false (load stock WAD!).
// Otherwise writes boot_pending and returns true + active_wad_path.
SafeModeState safemode_begin_boot(const std::string& mods_root_dir, const std::string& wad_filename);

// Called by GML once main menu is reached -> clears boot_pending so next launch stays enabled.
bool safemode_mark_boot_ok(const std::string& mods_root_dir);

// Query/clear safe-mode alert flag from GML UI
std::string safemode_get_alert(const std::string& mods_root_dir);
void safemode_clear_alert(const std::string& mods_root_dir);

} // namespace vstmod
