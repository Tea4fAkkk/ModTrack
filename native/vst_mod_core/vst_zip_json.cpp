#include "vst_zip_json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <zlib.h>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <windows.h>
#define vst_fseek64 _fseeki64
#define vst_ftell64 _ftelli64
#else
#include <dirent.h>
#include <unistd.h>
#define vst_fseek64 fseeko
#define vst_ftell64 ftello
#endif

namespace vstmod {

static inline uint16_t rd16(const uint8_t* p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static inline uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

std::string to_lower_ascii(const std::string& s) {
    std::string r = s;
    for (char& c : r) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return r;
}

std::string normalize_rel_path(const std::string& p) {
    std::string r;
    r.reserve(p.size());
    for (char c : p) {
        char ch = (c == '\\') ? '/' : c;
        if (ch == '/' && !r.empty() && r.back() == '/') continue;
        r.push_back(ch);
    }
    while (!r.empty() && r.front() == '/') r.erase(r.begin());
    while (r.size() >= 2 && r[0] == '.' && r[1] == '/') r.erase(0, 2);
    return r;
}

// ============================================================
// JSON parser & serializer
// ============================================================
namespace {
struct JsonParser {
    const std::string& s;
    size_t pos = 0;
    std::string err;

    void skip_ws() {
        while (pos < s.size()) {
            unsigned char c = (unsigned char)s[pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                pos++;
            } else if (c == '/' && pos + 1 < s.size() && s[pos + 1] == '/') {
                pos += 2;
                while (pos < s.size() && s[pos] != '\n') pos++;
            } else if (c == '/' && pos + 1 < s.size() && s[pos + 1] == '*') {
                pos += 2;
                while (pos + 1 < s.size() && !(s[pos] == '*' && s[pos + 1] == '/')) pos++;
                if (pos + 1 < s.size()) pos += 2;
            } else {
                break;
            }
        }
    }

    static void append_utf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back((char)cp);
        } else if (cp <= 0x7FF) {
            out.push_back((char)(0xC0 | (cp >> 6)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back((char)(0xE0 | (cp >> 12)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else {
            out.push_back((char)(0xF0 | (cp >> 18)));
            out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        }
    }

    bool parse_hex4(uint32_t& out) {
        if (pos + 4 > s.size()) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s[pos++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
            else return false;
        }
        out = v;
        return true;
    }

    bool parse_string(std::string& out) {
        if (pos >= s.size() || s[pos] != '"') { err = "Expected '\"'"; return false; }
        pos++;
        out.clear();
        while (pos < s.size()) {
            char c = s[pos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos >= s.size()) { err = "Unterminated escape"; return false; }
                char e = s[pos++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parse_hex4(cp)) { err = "Bad \\uXXXX"; return false; }
                        if (cp >= 0xD800 && cp <= 0xDBFF && pos + 2 <= s.size() && s[pos] == '\\' && s[pos + 1] == 'u') {
                            pos += 2;
                            uint32_t lo = 0;
                            if (parse_hex4(lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                            }
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        err = "Unterminated string";
        return false;
    }

    bool parse_value(JsonValue& out, int depth = 0) {
        if (depth > 64) { err = "JSON nesting too deep"; return false; }
        skip_ws();
        if (pos >= s.size()) { err = "Unexpected EOF"; return false; }
        char c = s[pos];
        if (c == '"') {
            out.type = JsonValue::Type::String;
            return parse_string(out.sval);
        }
        if (c == '{') {
            pos++;
            out.type = JsonValue::Type::Object;
            out.oval.clear();
            skip_ws();
            if (pos < s.size() && s[pos] == '}') { pos++; return true; }
            while (pos < s.size()) {
                skip_ws();
                if (pos < s.size() && s[pos] == '}') { pos++; return true; } // tolerate trailing comma
                std::string k;
                if (!parse_string(k)) return false;
                skip_ws();
                if (pos >= s.size() || s[pos] != ':') { err = "Expected ':'"; return false; }
                pos++;
                JsonValue v;
                if (!parse_value(v, depth + 1)) return false;
                out.oval[std::move(k)] = std::move(v);
                skip_ws();
                if (pos < s.size() && s[pos] == ',') { pos++; continue; }
                if (pos < s.size() && s[pos] == '}') { pos++; return true; }
                err = "Expected ',' or '}'";
                return false;
            }
            err = "Unterminated object";
            return false;
        }
        if (c == '[') {
            pos++;
            out.type = JsonValue::Type::Array;
            out.aval.clear();
            skip_ws();
            if (pos < s.size() && s[pos] == ']') { pos++; return true; }
            while (pos < s.size()) {
                skip_ws();
                if (pos < s.size() && s[pos] == ']') { pos++; return true; }
                JsonValue v;
                if (!parse_value(v, depth + 1)) return false;
                out.aval.push_back(std::move(v));
                skip_ws();
                if (pos < s.size() && s[pos] == ',') { pos++; continue; }
                if (pos < s.size() && s[pos] == ']') { pos++; return true; }
                err = "Expected ',' or ']'";
                return false;
            }
            err = "Unterminated array";
            return false;
        }
        if (s.compare(pos, 4, "true") == 0) {
            pos += 4; out.type = JsonValue::Type::Bool; out.bval = true; return true;
        }
        if (s.compare(pos, 5, "false") == 0) {
            pos += 5; out.type = JsonValue::Type::Bool; out.bval = false; return true;
        }
        if (s.compare(pos, 4, "null") == 0) {
            pos += 4; out.type = JsonValue::Type::Null; return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            const char* start = s.c_str() + pos;
            char* endp = nullptr;
            double v = std::strtod(start, &endp);
            if (endp == start) { err = "Invalid number"; return false; }
            pos = (size_t)(endp - s.c_str());
            out.type = JsonValue::Type::Number;
            out.nval = v;
            return true;
        }
        err = std::string("Unexpected token '") + c + "'";
        return false;
    }
};
} // namespace

bool parse_json(const std::string& text, JsonValue& out, std::string& err) {
    size_t start = 0;
    if (text.size() >= 3 && (uint8_t)text[0] == 0xEF && (uint8_t)text[1] == 0xBB && (uint8_t)text[2] == 0xBF) {
        start = 3;
    }
    JsonParser p{text, start, ""};
    if (!p.parse_value(out)) {
        err = p.err;
        return false;
    }
    return true;
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back((char)c);
                }
        }
    }
    out.push_back('"');
    return out;
}

std::string json_stringify(const JsonValue& v) {
    switch (v.type) {
        case JsonValue::Type::Null: return "null";
        case JsonValue::Type::Bool: return v.bval ? "true" : "false";
        case JsonValue::Type::Number: {
            char buf[64];
            if (v.nval == (double)(int64_t)v.nval && v.nval >= -9e15 && v.nval <= 9e15) {
                std::snprintf(buf, sizeof(buf), "%lld", (long long)(int64_t)v.nval);
            } else {
                std::snprintf(buf, sizeof(buf), "%.15g", v.nval);
            }
            return buf;
        }
        case JsonValue::Type::String: return json_escape(v.sval);
        case JsonValue::Type::Array: {
            std::string out = "[";
            for (size_t i = 0; i < v.aval.size(); ++i) {
                if (i) out.push_back(',');
                out += json_stringify(v.aval[i]);
            }
            out.push_back(']');
            return out;
        }
        case JsonValue::Type::Object: {
            std::string out = "{";
            bool first = true;
            for (const auto& kv : v.oval) {
                if (!first) out.push_back(',');
                first = false;
                out += json_escape(kv.first);
                out.push_back(':');
                out += json_stringify(kv.second);
            }
            out.push_back('}');
            return out;
        }
    }
    return "null";
}

// ============================================================
// Streaming ZIP Reader (zlib-backed, 64KB chunks)
// ============================================================
StreamingZipReader::~StreamingZipReader() { close(); }

void StreamingZipReader::close() {
    if (fp_) {
        std::fclose(fp_);
        fp_ = nullptr;
    }
    entries_.clear();
    index_.clear();
    index_ci_.clear();
    file_size_ = 0;
}

bool StreamingZipReader::open(const std::string& path, std::string& err) {
    close();
    fp_ = std::fopen(path.c_str(), "rb");
    if (!fp_) { err = "Cannot open ZIP: " + path; return false; }
    if (vst_fseek64(fp_, 0, SEEK_END) != 0) { close(); err = "Seek failed"; return false; }
    int64_t sz = vst_ftell64(fp_);
    if (sz < 22) { close(); err = "ZIP too small"; return false; }
    file_size_ = (uint64_t)sz;

    // Locate End of Central Directory (last 64KB + 22 bytes)
    uint64_t tail_len = std::min<uint64_t>(file_size_, 65557);
    std::vector<uint8_t> tail(tail_len);
    if (vst_fseek64(fp_, (int64_t)(file_size_ - tail_len), SEEK_SET) != 0 ||
        std::fread(tail.data(), 1, tail_len, fp_) != tail_len) {
        close(); err = "Read EOCD failed"; return false;
    }

    int64_t eocd_pos = -1;
    for (int64_t i = (int64_t)tail_len - 22; i >= 0; --i) {
        if (rd32(tail.data() + i) == 0x06054b50u) {
            eocd_pos = i;
            break;
        }
    }
    if (eocd_pos < 0) { close(); err = "ZIP EOCD signature not found"; return false; }

    uint64_t cd_entries = rd16(tail.data() + eocd_pos + 10);
    uint64_t cd_size    = rd32(tail.data() + eocd_pos + 12);
    uint64_t cd_offset  = rd32(tail.data() + eocd_pos + 16);

    // Handle ZIP64 EOCD locator if present
    if (cd_offset == 0xFFFFFFFFu || cd_size == 0xFFFFFFFFu || cd_entries == 0xFFFFu) {
        if (eocd_pos >= 20 && rd32(tail.data() + eocd_pos - 20) == 0x07064b50u) {
            uint64_t z64_off = (uint64_t)rd32(tail.data() + eocd_pos - 12) |
                               ((uint64_t)rd32(tail.data() + eocd_pos - 8) << 32);
            uint8_t z64[56];
            if (vst_fseek64(fp_, (int64_t)z64_off, SEEK_SET) == 0 &&
                std::fread(z64, 1, sizeof(z64), fp_) == sizeof(z64) &&
                rd32(z64) == 0x06064b50u) {
                cd_entries = (uint64_t)rd32(z64 + 32) | ((uint64_t)rd32(z64 + 36) << 32);
                cd_size    = (uint64_t)rd32(z64 + 40) | ((uint64_t)rd32(z64 + 44) << 32);
                cd_offset  = (uint64_t)rd32(z64 + 48) | ((uint64_t)rd32(z64 + 52) << 32);
            }
        }
    }

    if (cd_offset + cd_size > file_size_ || cd_size > 64ULL * 1024 * 1024) {
        close(); err = "Invalid ZIP central directory"; return false;
    }

    std::vector<uint8_t> cd(cd_size);
    if (vst_fseek64(fp_, (int64_t)cd_offset, SEEK_SET) != 0 ||
        std::fread(cd.data(), 1, cd_size, fp_) != cd_size) {
        close(); err = "Read central directory failed"; return false;
    }

    entries_.reserve((size_t)std::min<uint64_t>(cd_entries, 200000));
    size_t pos = 0;
    while (pos + 46 <= cd.size()) {
        if (rd32(cd.data() + pos) != 0x02014b50u) break;
        uint16_t method   = rd16(cd.data() + pos + 10);
        uint32_t crc      = rd32(cd.data() + pos + 16);
        uint32_t csz      = rd32(cd.data() + pos + 20);
        uint32_t usz      = rd32(cd.data() + pos + 24);
        uint16_t nlen     = rd16(cd.data() + pos + 28);
        uint16_t elen     = rd16(cd.data() + pos + 30);
        uint16_t clen     = rd16(cd.data() + pos + 32);
        uint64_t lhoff    = rd32(cd.data() + pos + 42);
        if (pos + 46 + nlen + elen + clen > cd.size()) break;

        std::string raw_name((const char*)(cd.data() + pos + 46), nlen);
        // Check ZIP64 extra field if needed
        if (lhoff == 0xFFFFFFFFu || csz == 0xFFFFFFFFu || usz == 0xFFFFFFFFu) {
            size_t ep = pos + 46 + nlen;
            size_t eend = ep + elen;
            while (ep + 4 <= eend) {
                uint16_t tag = rd16(cd.data() + ep);
                uint16_t szx = rd16(cd.data() + ep + 2);
                ep += 4;
                if (ep + szx > eend) break;
                if (tag == 0x0001u) {
                    size_t xp = ep;
                    if (usz == 0xFFFFFFFFu && xp + 8 <= ep + szx) { usz = rd32(cd.data() + xp); xp += 8; }
                    if (csz == 0xFFFFFFFFu && xp + 8 <= ep + szx) { csz = rd32(cd.data() + xp); xp += 8; }
                    if (lhoff == 0xFFFFFFFFu && xp + 8 <= ep + szx) {
                        lhoff = (uint64_t)rd32(cd.data() + xp) | ((uint64_t)rd32(cd.data() + xp + 4) << 32);
                    }
                    break;
                }
                ep += szx;
            }
        }

        ZipEntryMeta meta;
        meta.name = normalize_rel_path(raw_name);
        meta.method = method;
        meta.crc32 = crc;
        meta.comp_size = csz;
        meta.uncomp_size = usz;
        meta.local_header_offset = lhoff;
        size_t idx = entries_.size();
        index_[meta.name] = idx;
        index_ci_[to_lower_ascii(meta.name)] = idx;
        entries_.push_back(std::move(meta));
        pos += 46 + nlen + elen + clen;
    }
    return true;
}

const ZipEntryMeta* StreamingZipReader::find(const std::string& name) const {
    auto it = index_.find(normalize_rel_path(name));
    return it == index_.end() ? nullptr : &entries_[it->second];
}

const ZipEntryMeta* StreamingZipReader::find_ci(const std::string& name) const {
    auto it = index_ci_.find(to_lower_ascii(normalize_rel_path(name)));
    return it == index_ci_.end() ? nullptr : &entries_[it->second];
}

bool StreamingZipReader::stream_entry(const ZipEntryMeta& e,
                                      const std::function<bool(const uint8_t*, size_t)>& sink,
                                      std::string& err) const {
    if (!fp_) { err = "ZIP not open"; return false; }
    uint8_t lhdr[30];
    if (vst_fseek64(fp_, (int64_t)e.local_header_offset, SEEK_SET) != 0 ||
        std::fread(lhdr, 1, 30, fp_) != 30 ||
        rd32(lhdr) != 0x04034b50u) {
        err = "Bad local header for " + e.name;
        return false;
    }
    uint16_t nlen = rd16(lhdr + 26);
    uint16_t elen = rd16(lhdr + 28);
    uint64_t data_off = e.local_header_offset + 30 + nlen + elen;
    if (vst_fseek64(fp_, (int64_t)data_off, SEEK_SET) != 0) {
        err = "Seek data failed for " + e.name;
        return false;
    }

    uint64_t emitted = 0;
    uLong checksum = crc32(0, Z_NULL, 0);
    auto deliver = [&](const uint8_t* p, size_t count) {
        if (count > e.uncomp_size - emitted) return false;
        emitted += count;
        checksum = crc32(checksum, p, (uInt)count);
        return sink(p, count);
    };
    auto complete = [&]() {
        if (emitted == e.uncomp_size && checksum == e.crc32) return true;
        err = "ZIP size/CRC mismatch"; return false;
    };
    uint8_t inbuf[65536];
    if (e.method == 0) {
        uint64_t rem = e.uncomp_size;
        while (rem > 0) {
            size_t chunk = (size_t)std::min<uint64_t>(rem, sizeof(inbuf));
            if (std::fread(inbuf, 1, chunk, fp_) != chunk) {
                err = "Unexpected EOF in stored entry " + e.name;
                return false;
            }
            if (!deliver(inbuf, chunk)) { err = "Sink aborted"; return false; }
            rem -= chunk;
        }
        return e.comp_size == emitted && complete();
    }
    if (e.method != 8) {
        err = "Unsupported ZIP compression method " + std::to_string(e.method) + " for " + e.name;
        return false;
    }

    z_stream zs{};
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
        err = "inflateInit2 failed";
        return false;
    }
    uint8_t outbuf[65536];
    uint64_t rem = e.comp_size;
    int zret = Z_OK;
    bool ok = true;
    while (zret != Z_STREAM_END) {
        if (zs.avail_in == 0) {
            if (rem == 0) break;
            size_t chunk = (size_t)std::min<uint64_t>(rem, sizeof(inbuf));
            if (std::fread(inbuf, 1, chunk, fp_) != chunk) {
                err = "Read error in deflated entry " + e.name;
                ok = false; break;
            }
            rem -= chunk;
            zs.next_in = inbuf;
            zs.avail_in = (uInt)chunk;
        }
        zs.next_out = outbuf;
        zs.avail_out = sizeof(outbuf);
        zret = inflate(&zs, Z_NO_FLUSH);
        if (zret != Z_OK && zret != Z_STREAM_END && zret != Z_BUF_ERROR) {
            err = "zlib inflate error " + std::to_string(zret) + " for " + e.name;
            ok = false; break;
        }
        size_t produced = sizeof(outbuf) - zs.avail_out;
        if (produced > 0 && !deliver(outbuf, produced)) {
            err = "Sink aborted";
            ok = false; break;
        }
        if (zret == Z_BUF_ERROR && !produced) break;
    }
    if (ok && (zret != Z_STREAM_END || rem || zs.avail_in)) { ok = false; err = "Incomplete deflate stream"; }
    inflateEnd(&zs);
    return ok && complete();
}

bool StreamingZipReader::read_entry(const ZipEntryMeta& e, std::vector<uint8_t>& out, std::string& err, uint64_t max_bytes) const {
    if (e.uncomp_size > max_bytes) {
        err = "ZIP entry exceeds limit: " + e.name;
        return false;
    }
    out.clear();
    out.reserve(e.uncomp_size);
    return stream_entry(e, [&](const uint8_t* p, size_t n) {
        if (out.size() + n > max_bytes) return false;
        out.insert(out.end(), p, p + n);
        return true;
    }, err);
}

bool StreamingZipReader::read_entry_str(const ZipEntryMeta& e, std::string& out, std::string& err, uint64_t max_bytes) const {
    std::vector<uint8_t> buf;
    if (!read_entry(e, buf, err, max_bytes)) return false;
    out.assign((const char*)buf.data(), buf.size());
    return true;
}

bool StreamingZipReader::extract_to_file(const ZipEntryMeta& e, const std::string& dst_path, std::string& err) const {
    size_t sl = dst_path.find_last_of("/\\");
    if (sl != std::string::npos) ensure_dir_recursive(dst_path.substr(0, sl));
    std::string tmp = dst_path + ".tmp";
    FILE* out = std::fopen(tmp.c_str(), "wb");
    if (!out) { err = "Cannot create " + tmp; return false; }
    bool ok = stream_entry(e, [&](const uint8_t* p, size_t n) {
        return std::fwrite(p, 1, n, out) == n;
    }, err);
    if (std::fclose(out) != 0) { err = "Cannot flush " + tmp; ok = false; }
    if (!ok) {
        remove_file_path(tmp);
        return false;
    }
    if (!replace_file_path(tmp, dst_path)) {
        remove_file_path(tmp);
        err = "Rename failed -> " + dst_path;
        return false;
    }
    return true;
}

// ============================================================
// Filesystem helpers
// ============================================================
bool read_file_bytes(const std::string& path, std::vector<uint8_t>& out, uint64_t max_bytes) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    vst_fseek64(fp, 0, SEEK_END);
    int64_t sz = vst_ftell64(fp);
    if (sz < 0 || (uint64_t)sz > max_bytes) { std::fclose(fp); return false; }
    vst_fseek64(fp, 0, SEEK_SET);
    out.resize((size_t)sz);
    bool ok = (sz == 0) || (std::fread(out.data(), 1, (size_t)sz, fp) == (size_t)sz);
    std::fclose(fp);
    return ok;
}

bool read_file_text(const std::string& path, std::string& out, uint64_t max_bytes) {
    std::vector<uint8_t> buf;
    if (!read_file_bytes(path, buf, max_bytes)) return false;
    out.assign((const char*)buf.data(), buf.size());
    return true;
}

bool replace_file_path(const std::string& tmp, const std::string& path) {
#if defined(_WIN32)
    return MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    return std::rename(tmp.c_str(), path.c_str()) == 0;
#endif
}

bool write_file_bytes_atomic(const std::string& path, const void* data, size_t size) {
    size_t sl = path.find_last_of("/\\");
    if (sl != std::string::npos) ensure_dir_recursive(path.substr(0, sl));
    std::string tmp = path + ".tmp";
    FILE* fp = std::fopen(tmp.c_str(), "wb");
    if (!fp) return false;
    bool ok = (size == 0) || (std::fwrite(data, 1, size, fp) == size);
    if (std::fclose(fp) != 0) ok = false;
    if (!ok || !replace_file_path(tmp, path)) {
        remove_file_path(tmp);
        return false;
    }
    return true;
}

bool ensure_dir_recursive(const std::string& dir) {
    if (dir.empty()) return true;
    std::string cur;
    cur.reserve(dir.size());
    for (size_t i = 0; i < dir.size(); ++i) {
        char c = dir[i];
        cur.push_back(c);
        if (c == '/' || c == '\\' || i + 1 == dir.size()) {
            if (cur.size() == 1 && (cur[0] == '/' || cur[0] == '\\')) continue;
            if (cur.size() == 2 && cur[1] == ':') continue;
            if (cur.size() == 3 && cur[1] == ':' && (cur[2] == '/' || cur[2] == '\\')) continue;
#if defined(_WIN32)
            _mkdir(cur.c_str());
#else
            mkdir(cur.c_str(), 0755);
#endif
        }
    }
    return dir_exists_path(dir);
}

bool file_exists_path(const std::string& path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && (st.st_mode & S_IFREG);
}

bool dir_exists_path(const std::string& path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && (st.st_mode & S_IFDIR);
}

bool remove_file_path(const std::string& path) {
    return std::remove(path.c_str()) == 0;
}

bool remove_dir_recursive(const std::string& path) {
#ifndef _WIN32
    struct stat inode{};
    if (lstat(path.c_str(), &inode) == 0 && S_ISLNK(inode.st_mode)) return remove_file_path(path);
#endif
    if (file_exists_path(path)) return remove_file_path(path);
    if (!dir_exists_path(path)) return true;
    for (const auto& entry : list_dir_entries(path)) {
        std::string child = path + "/" + entry;
        if (dir_exists_path(child)) remove_dir_recursive(child);
        else remove_file_path(child);
    }
#if defined(_WIN32)
    return _rmdir(path.c_str()) == 0;
#else
    return rmdir(path.c_str()) == 0;
#endif
}

std::vector<std::string> list_dir_entries(const std::string& dir) {
    std::vector<std::string> out;
#if defined(_WIN32)
    std::string pat = dir + "\\*";
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::string nm = fd.cFileName;
            if (nm != "." && nm != "..") out.push_back(nm);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR* d = opendir(dir.c_str());
    if (d) {
        while (struct dirent* e = readdir(d)) {
            std::string nm = e->d_name;
            if (nm != "." && nm != "..") out.push_back(nm);
        }
        closedir(d);
    }
#endif
    std::sort(out.begin(), out.end());
    return out;
}

// ============================================================
// SHA-256
// ============================================================
static const uint32_t K256[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};
static inline uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

Sha256::Sha256() {
    state_[0]=0x6a09e667; state_[1]=0xbb67ae85; state_[2]=0x3c6ef372; state_[3]=0xa54ff53a;
    state_[4]=0x510e527f; state_[5]=0x9b05688c; state_[6]=0x1f83d9ab; state_[7]=0x5be0cd19;
    bitlen_ = 0; buflen_ = 0;
}

void Sha256::transform(const uint8_t b[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = ((uint32_t)b[i*4]<<24)|((uint32_t)b[i*4+1]<<16)|((uint32_t)b[i*4+2]<<8)|b[i*4+3];
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i-15],7)^rotr32(w[i-15],18)^(w[i-15]>>3);
        uint32_t s1 = rotr32(w[i-2],17)^rotr32(w[i-2],19)^(w[i-2]>>10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=state_[0],bb=state_[1],c=state_[2],d=state_[3],e=state_[4],f=state_[5],g=state_[6],h=state_[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr32(e,6)^rotr32(e,11)^rotr32(e,25);
        uint32_t ch = (e&f)^((~e)&g);
        uint32_t t1 = h + S1 + ch + K256[i] + w[i];
        uint32_t S0 = rotr32(a,2)^rotr32(a,13)^rotr32(a,22);
        uint32_t maj = (a&bb)^(a&c)^(bb&c);
        uint32_t t2 = S0 + maj;
        h=g; g=f; f=e; e=d+t1; d=c; c=bb; bb=a; a=t1+t2;
    }
    state_[0]+=a; state_[1]+=bb; state_[2]+=c; state_[3]+=d;
    state_[4]+=e; state_[5]+=f; state_[6]+=g; state_[7]+=h;
}

void Sha256::update(const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        buf_[buflen_++] = data[i];
        if (buflen_ == 64) {
            transform(buf_);
            bitlen_ += 512;
            buflen_ = 0;
        }
    }
}

std::string Sha256::final_hex() {
    uint64_t total_bits = bitlen_ + buflen_ * 8;
    buf_[buflen_++] = 0x80;
    if (buflen_ > 56) {
        while (buflen_ < 64) buf_[buflen_++] = 0;
        transform(buf_);
        buflen_ = 0;
    }
    while (buflen_ < 56) buf_[buflen_++] = 0;
    for (int i = 7; i >= 0; --i) buf_[buflen_++] = (uint8_t)((total_bits >> (i * 8)) & 0xFF);
    transform(buf_);
    char hex[65];
    for (int i = 0; i < 8; ++i) std::snprintf(hex + i * 8, 9, "%08x", state_[i]);
    hex[64] = '\0';
    return hex;
}

std::string sha256_string(const std::string& s) {
    Sha256 h;
    h.update((const uint8_t*)s.data(), s.size());
    return h.final_hex();
}

std::string sha256_file_sample(const std::string& path) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return "";
    vst_fseek64(fp, 0, SEEK_END);
    int64_t sz = vst_ftell64(fp);
    if (sz <= 0) { std::fclose(fp); return ""; }
    Sha256 h;
    uint8_t szb[8];
    for (int i = 0; i < 8; ++i) szb[i] = (uint8_t)(((uint64_t)sz >> (i * 8)) & 0xFF);
    h.update(szb, 8);
    uint8_t buf[16384];
    vst_fseek64(fp, 0, SEEK_SET);
    size_t n1 = std::fread(buf, 1, sizeof(buf), fp);
    h.update(buf, n1);
    if (sz > (int64_t)sizeof(buf)) {
        vst_fseek64(fp, sz - (int64_t)sizeof(buf), SEEK_SET);
        size_t n2 = std::fread(buf, 1, sizeof(buf), fp);
        h.update(buf, n2);
    }
    std::fclose(fp);
    return h.final_hex();
}

std::string sha256_file_full(const std::string& path) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return "";
    Sha256 h;
    uint8_t buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), fp)) > 0) {
        h.update(buf, n);
    }
    std::fclose(fp);
    return h.final_hex();
}

// ============================================================
// Safe-Mode Circuit Breaker
// ============================================================
static std::string join_path(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (a.back() == '/' || a.back() == '\\') return a + b;
    return a + "/" + b;
}

static void safemode_remove_hotfix(const std::string& mods_root_dir) {
    // Removing only active/game.* is insufficient. The next launch would see
    // hotfix_meta.json and rebuild the same broken code WAD immediately.
    remove_dir_recursive(join_path(mods_root_dir, ".hotfix"));
    remove_dir_recursive(join_path(mods_root_dir, ".hotfix.staging"));
    remove_dir_recursive(join_path(mods_root_dir, ".hotfix.previous"));
}

SafeModeState safemode_begin_boot(const std::string& mods_root_dir, const std::string& wad_filename) {
    SafeModeState st;
    std::string active_dir = join_path(mods_root_dir, "active");
    std::string wad_path = join_path(active_dir, wad_filename);
    std::string pending_path = join_path(active_dir, "boot_pending");
    std::string alert_path = join_path(active_dir, "safe_mode_alert.txt");

    // Previous launch with modded WAD crashed before reaching the main menu!
    if (file_exists_path(pending_path)) {
        remove_file_path(pending_path);
        remove_file_path(wad_path);
        safemode_remove_hotfix(mods_root_dir);
        const char* msg = "SAFE_MODE: Previous launch with code mods crashed before main menu; reverted to stock game data.";
        write_file_bytes_atomic(alert_path, msg, std::strlen(msg));
        st.safe_mode_triggered = true;
        st.reason = msg;
        return st;
    }

    if (!file_exists_path(wad_path)) {
        return st;
    }

    // Verify FORM magic before committing to modded WAD
    FILE* fp = std::fopen(wad_path.c_str(), "rb");
    uint8_t hdr[8]{};
    bool valid_form = false;
    if (fp) {
        if (std::fread(hdr, 1, 8, fp) == 8 && std::memcmp(hdr, "FORM", 4) == 0) {
            if (vst_fseek64(fp, 0, SEEK_END) == 0) {
                const auto length = vst_ftell64(fp);
                valid_form = length > 16 && length < 0x70000000 && uint64_t(rd32(hdr + 4)) + 8 == uint64_t(length);
            }
        }
        std::fclose(fp);
    }
    if (!valid_form) {
        remove_file_path(wad_path);
        safemode_remove_hotfix(mods_root_dir);
        const char* msg = "SAFE_MODE: Modded game data header invalid; reverted to stock.";
        write_file_bytes_atomic(alert_path, msg, std::strlen(msg));
        st.safe_mode_triggered = true;
        st.reason = msg;
        return st;
    }

    // Arm sentinel; cleared once GML reaches main menu
    const char* arm = "1";
    if (!write_file_bytes_atomic(pending_path, arm, 1)) return st;
    st.active_mod_available = true;
    st.active_wad_path = wad_path;
    return st;
}

bool safemode_mark_boot_ok(const std::string& mods_root_dir) {
    std::string pending_path = join_path(join_path(mods_root_dir, "active"), "boot_pending");
    if (file_exists_path(pending_path)) {
        return remove_file_path(pending_path);
    }
    return true;
}

std::string safemode_get_alert(const std::string& mods_root_dir) {
    std::string alert_path = join_path(join_path(mods_root_dir, "active"), "safe_mode_alert.txt");
    std::string txt;
    read_file_text(alert_path, txt, 4096);
    return txt;
}

void safemode_clear_alert(const std::string& mods_root_dir) {
    std::string alert_path = join_path(join_path(mods_root_dir, "active"), "safe_mode_alert.txt");
    remove_file_path(alert_path);
}

} // namespace vstmod
