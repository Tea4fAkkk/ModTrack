#include "vst_form_patcher.hpp"
#include "vst_gml_compiler.hpp"
#include "vst_zip_json.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

#if defined(_WIN32)
#define vst_fseek64 _fseeki64
#define vst_ftell64 _ftelli64
#else
#define vst_fseek64 fseeko
#define vst_ftell64 ftello
#endif

namespace vstmod {

namespace {

static inline uint32_t r32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline int32_t rs32(const uint8_t* p) {
    return static_cast<int32_t>(r32(p));
}
static inline void w16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back((uint8_t)(v & 0xFF));
    b.push_back((uint8_t)((v >> 8) & 0xFF));
}
static inline void w32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back((uint8_t)(v & 0xFF));
    b.push_back((uint8_t)((v >> 8) & 0xFF));
    b.push_back((uint8_t)((v >> 16) & 0xFF));
    b.push_back((uint8_t)((v >> 24) & 0xFF));
}
static inline void patch32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    b[off]     = (uint8_t)(v & 0xFF);
    b[off + 1] = (uint8_t)((v >> 8) & 0xFF);
    b[off + 2] = (uint8_t)((v >> 16) & 0xFF);
    b[off + 3] = (uint8_t)((v >> 24) & 0xFF);
}
static inline void pad_align(std::vector<uint8_t>& b, size_t align) {
    while (b.size() % align != 0) b.push_back(0);
}

struct ChunkSpan {
    std::string id;
    uint32_t header_off = 0; // offset of 4CC
    uint32_t data_off = 0;   // header_off + 8
    uint32_t size = 0;
};

struct OrigCodeEntry {
    uint32_t name_ptr = 0;
    std::string name;
    uint32_t bc_len = 0;
    uint32_t locals_args = 0;
    uint32_t blob_abs = 0; // absolute file offset of bytecode blob
    uint32_t offset = 0;
    bool replaced = false;
};

struct OrigVariEntry {
    uint32_t name_ptr = 0;
    std::string name;
    int32_t inst = 0;
    uint32_t var_id = 0;
    uint32_t occ = 0;
    uint32_t first_addr = 0;
};

struct OrigFuncEntry {
    uint32_t name_ptr = 0;
    std::string name;
    uint32_t occ = 0;
    uint32_t first_addr = 0;
};

struct OrigScptEntry {
    uint32_t name_ptr = 0;
    std::string name;
    uint32_t code_id = 0;
};

struct NewAudioAsset {
    std::string name;
    std::string ext;      // ".ogg" or ".wav"
    std::string filename;
    std::vector<uint8_t> data;
    uint32_t audo_index = 0;
    uint32_t sond_index = 0;
};

struct NewSpriteAsset {
    std::string name;
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<std::vector<uint8_t>> png_frames;
    std::vector<uint32_t> txtr_indices;
    std::vector<uint32_t> tpag_indices;
    int32_t existing_sprt_idx = -1;
    uint32_t sprt_index = 0;
};

struct NewObjectDef {
    std::string name;
    std::string parent;
    bool awake = true;
    uint32_t obj_index = 0;
};

struct NewShaderDef {
    std::string name;
    uint32_t type = 1; // 1=GLSL_ES, 2=GLSL, 3=HLSL9, 4=HLSL11, 5=PSSL, 6=Cg_PSVita, 7=Cg_PS3
    std::string glsl_es_vert, glsl_es_frag;
    std::string glsl_vert, glsl_frag;
    std::string hlsl9_vert, hlsl9_frag;
    std::vector<uint8_t> hlsl11_vert, hlsl11_pix;
    std::vector<uint8_t> pssl_vert, pssl_pix;
    std::vector<uint8_t> vita_vert, vita_pix;
    std::vector<uint8_t> ps3_vert, ps3_pix;
    std::vector<std::string> attrs;
    int32_t existing_idx = -1;
    uint32_t shdr_index = 0;
};

struct FontGlyphDef {
    uint16_t ch = 0, sx = 0, sy = 0, sw = 0, sh = 0;
    int16_t shift = 0, offset = 0;
};

struct NewFontDef {
    std::string name;
    std::string display_name;
    float em_size = 12.0f;
    bool bold = false, italic = false;
    uint8_t charset = 0, antialiasing = 0;
    float scale_x = 1.0f, scale_y = 1.0f;
    uint16_t range_start = 32;
    uint32_t range_end = 127;
    uint16_t tex_w = 0, tex_h = 0;
    uint16_t txtr_index = 0;
    uint32_t tpag_slot = 0;
    int32_t existing_idx = -1;
    uint32_t font_index = 0;
    std::vector<FontGlyphDef> glyphs;
};

struct ExtSpriteFrameMeta {
    int frame = 0;
    uint16_t sx = 0, sy = 0, sw = 0, sh = 0;
    uint16_t tx = 0, ty = 0, bw = 0, bh = 0;
    uint16_t txtr_index = 0;
    uint32_t tpag_slot = 0;
};

struct ExtSpriteMeta {
    std::string name;
    bool is_background = false;
    int32_t existing_idx = -1;
    uint32_t asset_index = 0;
    std::vector<ExtSpriteFrameMeta> frames;
};

struct ExtAudioMeta {
    std::string name;
    std::string filename;
    std::string ext;
    uint32_t audo_index = 0;
    float duration_sec = 1.0f;
    uint32_t sond_index = 0;
};

struct AppendedTpag {
    uint16_t sx = 0, sy = 0, sw = 0, sh = 0;
    uint16_t tx = 0, ty = 0, tw = 0, th = 0;
    uint16_t bw = 0, bh = 0, sheet = 0;
};

static inline uint32_t float_bits(float v) {
    uint32_t u = 0;
    std::memcpy(&u, &v, 4);
    return u;
}

static bool try_insert_in_function(const std::string& code, const std::string& fn_name,
                                   int patch_type, const std::string& insert_code, std::string& out) {
    size_t n = code.size();
    size_t open_paren = std::string::npos;
    bool in_str = false, in_line_cmt = false, in_blk_cmt = false, esc = false;
    for (size_t i = 0; i < n; ++i) {
        char c = code[i];
        if (in_line_cmt) { if (c == '\n') in_line_cmt = false; continue; }
        if (in_blk_cmt) { if (c == '*' && i + 1 < n && code[i + 1] == '/') { in_blk_cmt = false; ++i; } continue; }
        if (in_str) {
            if (esc) { esc = false; continue; }
            if (c == '\\') { esc = true; continue; }
            if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') { in_str = true; continue; }
        if (c == '/' && i + 1 < n) {
            if (code[i + 1] == '/') { in_line_cmt = true; ++i; continue; }
            if (code[i + 1] == '*') { in_blk_cmt = true; ++i; continue; }
        }
        if (i + 8 <= n && code.compare(i, 8, "function") == 0) {
            bool left_ok = (i == 0) || !(std::isalnum((unsigned char)code[i - 1]) || code[i - 1] == '_');
            bool right_ws = (i + 8 < n) && std::isspace((unsigned char)code[i + 8]);
            if (left_ok && right_ws) {
                size_t p = i + 8;
                while (p < n && std::isspace((unsigned char)code[p])) ++p;
                if (p + fn_name.size() <= n && code.compare(p, fn_name.size(), fn_name) == 0) {
                    size_t q = p + fn_name.size();
                    if (q < n && !(std::isalnum((unsigned char)code[q]) || code[q] == '_')) {
                        while (q < n && std::isspace((unsigned char)code[q])) ++q;
                        if (q < n && code[q] == '(') {
                            open_paren = q;
                            break;
                        }
                    }
                }
            }
        }
    }
    if (open_paren == std::string::npos) return false;

    auto find_matching = [&](size_t start, char open_ch, char close_ch) -> size_t {
        int depth = 1;
        bool s = false, lc = false, bc = false, e = false;
        for (size_t i = start + 1; i < n; ++i) {
            char c = code[i];
            if (lc) { if (c == '\n') lc = false; continue; }
            if (bc) { if (c == '*' && i + 1 < n && code[i + 1] == '/') { bc = false; ++i; } continue; }
            if (s) {
                if (e) { e = false; continue; }
                if (c == '\\') { e = true; continue; }
                if (c == '"') s = false;
                continue;
            }
            if (c == '"') { s = true; continue; }
            if (c == '/' && i + 1 < n) {
                if (code[i + 1] == '/') { lc = true; ++i; continue; }
                if (code[i + 1] == '*') { bc = true; ++i; continue; }
            }
            if (c == open_ch) depth++;
            else if (c == close_ch) {
                depth--;
                if (depth == 0) return i;
            }
        }
        return std::string::npos;
    };

    size_t close_paren = find_matching(open_paren, '(', ')');
    if (close_paren == std::string::npos) return false;

    size_t open_brace = std::string::npos;
    {
        bool s = false, lc = false, bc = false, e = false;
        for (size_t i = close_paren + 1; i < n; ++i) {
            char c = code[i];
            if (lc) { if (c == '\n') lc = false; continue; }
            if (bc) { if (c == '*' && i + 1 < n && code[i + 1] == '/') { bc = false; ++i; } continue; }
            if (s) {
                if (e) { e = false; continue; }
                if (c == '\\') { e = true; continue; }
                if (c == '"') s = false;
                continue;
            }
            if (c == '"') { s = true; continue; }
            if (c == '/' && i + 1 < n) {
                if (code[i + 1] == '/') { lc = true; ++i; continue; }
                if (code[i + 1] == '*') { bc = true; ++i; continue; }
            }
            if (c == '{') { open_brace = i; break; }
        }
    }
    if (open_brace == std::string::npos) return false;
    size_t close_brace = find_matching(open_brace, '{', '}');
    if (close_brace == std::string::npos) return false;

    out = code;
    if (patch_type == 2) {
        out.insert(open_brace + 1, "\n" + insert_code + "\n");
        return true;
    } else if (patch_type == 3) {
        out.insert(close_brace, "\n" + insert_code + "\n");
        return true;
    }
    return false;
}

struct CompatRules {
    std::unordered_set<std::string> blocked_mod_ids;
    // entry_name -> list of (old_find, new_find) alias replacements
    std::unordered_map<std::string, std::vector<std::pair<std::string, std::string>>> find_aliases;
};

static std::string join_p(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (a.back() == '/' || a.back() == '\\') return a + b;
    return a + "/" + b;
}

static std::string stem_no_ext(const std::string& fn) {
    size_t dot = fn.rfind('.');
    return dot == std::string::npos ? fn : fn.substr(0, dot);
}

static std::string ext_lower(const std::string& fn) {
    size_t dot = fn.rfind('.');
    return dot == std::string::npos ? "" : to_lower_ascii(fn.substr(dot));
}

static bool parse_png_dims(const std::vector<uint8_t>& png, uint32_t& w, uint32_t& h) {
    static const uint8_t sig[8] = {0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A};
    if (png.size() < 24 || std::memcmp(png.data(), sig, 8) != 0) return false;
    if (std::memcmp(png.data() + 12, "IHDR", 4) != 0) return false;
    w = ((uint32_t)png[16]<<24)|((uint32_t)png[17]<<16)|((uint32_t)png[18]<<8)|png[19];
    h = ((uint32_t)png[20]<<24)|((uint32_t)png[21]<<16)|((uint32_t)png[22]<<8)|png[23];
    return w > 0 && h > 0 && w <= 8192 && h <= 8192;
}

static uint32_t estimate_audio_length_f32_bits(const std::string& ext, const std::vector<uint8_t>& data) {
    float sec = 1.0f;
    if (ext == ".wav" && data.size() >= 44 && std::memcmp(data.data(), "RIFF", 4) == 0 && std::memcmp(data.data() + 8, "WAVE", 4) == 0) {
        uint32_t byte_rate = 0, data_len = 0;
        size_t pos = 12;
        while (pos + 8 <= data.size()) {
            uint32_t clen = r32(data.data() + pos + 4);
            size_t body = pos + 8;
            if (std::memcmp(data.data() + pos, "fmt ", 4) == 0 && body + 12 <= data.size()) {
                byte_rate = r32(data.data() + body + 8);
            } else if (std::memcmp(data.data() + pos, "data", 4) == 0) {
                data_len = std::min<uint32_t>(clen, (uint32_t)(data.size() - body));
                break;
            }
            pos = body + clen + (clen & 1u);
        }
        if (byte_rate > 0 && data_len > 0) {
            sec = (float)data_len / (float)byte_rate;
            if (sec < 0.01f) sec = 0.01f;
        }
    }
    uint32_t bits = 0;
    std::memcpy(&bits, &sec, 4);
    return bits;
}

static std::string strip_unknown_enum_refs(const std::string& s) {
    // Normalize UTMT decompiled `UnknownEnum.Value_42` -> `42` so PC mods match YYP source
    const std::string pfx = "UnknownEnum.Value_";
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        if (s.compare(i, pfx.size(), pfx) == 0) {
            size_t j = i + pfx.size();
            size_t d0 = j;
            while (j < s.size() && s[j] >= '0' && s[j] <= '9') j++;
            if (j > d0) {
                out.append(s, d0, j - d0);
                i = j;
                continue;
            }
        }
        out.push_back(s[i++]);
    }
    return out;
}

static bool replace_trimmed_single_line(std::string& src, const std::string& find_line, const std::string& repl, bool replace_all) {
    if (find_line.find('\n') != std::string::npos) return false;
    auto trim = [](const std::string& x) -> std::string {
        size_t a = 0, b = x.size();
        while (a < b && (x[a] == ' ' || x[a] == '\t')) a++;
        while (b > a && (x[b - 1] == ' ' || x[b - 1] == '\t')) b--;
        return x.substr(a, b - a);
    };
    std::string want = trim(find_line);
    if (want.empty()) return false;
    bool hit = false;
    size_t pos = 0;
    while (pos <= src.size()) {
        size_t nl = src.find('\n', pos);
        size_t end = (nl == std::string::npos) ? src.size() : nl;
        std::string line = src.substr(pos, end - pos);
        if (trim(line) == want) {
            size_t indent = 0;
            while (indent < line.size() && (line[indent] == ' ' || line[indent] == '\t')) indent++;
            std::string rep_indented = line.substr(0, indent) + repl;
            src.replace(pos, end - pos, rep_indented);
            hit = true;
            if (!replace_all) return true;
            pos += rep_indented.size();
            if (pos < src.size() && src[pos] == '\n') pos++;
            continue;
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return hit;
}

static bool parse_event_entry_name(const std::string& entry, std::string& obj_name, uint32_t& ev_type, uint32_t& ev_sub) {
    // Format: gml_Object_<obj>_<EventName>_<Sub>
    const std::string pfx = "gml_Object_";
    if (entry.compare(0, pfx.size(), pfx) != 0) return false;
    std::string rest = entry.substr(pfx.size());
    size_t last_u = rest.rfind('_');
    if (last_u == std::string::npos) return false;
    std::string sub_s = rest.substr(last_u + 1);
    if (sub_s.empty()) return false;
    for (char c : sub_s) if (c < '0' || c > '9') return false;
    ev_sub = (uint32_t)std::strtoul(sub_s.c_str(), nullptr, 10);
    std::string before_sub = rest.substr(0, last_u);
    size_t ev_u = before_sub.rfind('_');
    if (ev_u == std::string::npos) return false;
    std::string ev_name = before_sub.substr(ev_u + 1);
    obj_name = before_sub.substr(0, ev_u);

    static const std::unordered_map<std::string, uint32_t> EV_MAP = {
        {"Create", 0}, {"Destroy", 1}, {"Alarm", 2}, {"Step", 3},
        {"Collision", 4}, {"Keyboard", 5}, {"Mouse", 6}, {"Other", 7},
        {"Draw", 8}, {"KeyPress", 9}, {"KeyRelease", 10}, {"Trigger", 11},
        {"CleanUp", 12}, {"Gesture", 13}, {"PreCreate", 14}
    };
    auto it = EV_MAP.find(ev_name);
    if (it == EV_MAP.end()) return false;
    ev_type = it->second;
    return !obj_name.empty();
}

static CompatRules parse_compat_rules(const std::string& json_text) {
    CompatRules rules;
#ifndef VST_PC_PREFIX
    // Built-in safety defaults: mods already integrated into vivid/silent mobile
    rules.blocked_mod_ids.insert("01-vstcrossplay");
    rules.blocked_mod_ids.insert("vstcrossplay");
    rules.blocked_mod_ids.insert("custom songs mod");
    rules.blocked_mod_ids.insert("0cntranslation");
#endif

    if (json_text.empty()) return rules;
    JsonValue root;
    std::string err;
    if (!parse_json(json_text, root, err) || !root.is_object()) return rules;
    if (const JsonValue* blk = root.get("blocked_mods"); blk && blk->is_array()) {
        for (const auto& v : blk->aval) {
            if (v.is_string()) rules.blocked_mod_ids.insert(to_lower_ascii(v.sval));
        }
    }
    if (const JsonValue* al = root.get("find_aliases"); al && al->is_object()) {
        for (const auto& kv : al->oval) {
            if (!kv.second.is_array()) continue;
            auto& vec = rules.find_aliases[kv.first];
            for (const auto& pair : kv.second.aval) {
                if (pair.is_object()) {
                    std::string f = pair.str("find");
                    std::string r = pair.str("replace");
                    if (!f.empty()) vec.push_back({f, r});
                }
            }
        }
    }
    return rules;
}

static std::string read_str_at_file(FILE* fp, uint32_t str_data_ptr) {
    if (str_data_ptr < 4) return "";
    uint8_t lb[4];
    if (vst_fseek64(fp, (int64_t)(str_data_ptr - 4), SEEK_SET) != 0 || std::fread(lb, 1, 4, fp) != 4) return "";
    uint32_t slen = r32(lb);
    if (slen > 1024 * 1024) return "";
    std::string s(slen, '\0');
    if (slen > 0 && std::fread(&s[0], 1, slen, fp) != slen) return "";
    return s;
}

static std::string read_str_from_strg_buf(const std::vector<uint8_t>& strg_buf, uint32_t strg_data_off, uint32_t str_data_ptr) {
    if (str_data_ptr < strg_data_off + 4) return "";
    uint32_t rel = str_data_ptr - strg_data_off;
    if (rel > strg_buf.size() || rel < 4) return "";
    uint32_t slen = r32(strg_buf.data() + rel - 4);
    if (rel + slen > strg_buf.size()) return "";
    return std::string((const char*)(strg_buf.data() + rel), slen);
}

static bool read_chunk_bytes(FILE* fp, const ChunkSpan& sp, std::vector<uint8_t>& out) {
    out.resize(sp.size);
    if (sp.size == 0) return true;
    return vst_fseek64(fp, (int64_t)sp.data_off, SEEK_SET) == 0 &&
           std::fread(out.data(), 1, sp.size, fp) == sp.size;
}

static bool replace_all_str(std::string& s, const std::string& from, const std::string& to) {
    if (from.empty()) return false;
    bool hit = false;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
        hit = true;
    }
    return hit;
}

static bool replace_first_str(std::string& s, const std::string& from, const std::string& to) {
    if (from.empty()) return false;
    size_t pos = s.find(from);
    if (pos == std::string::npos) return false;
    s.replace(pos, from.size(), to);
    return true;
}

static std::string normalize_newlines(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r') {
            if (i + 1 < s.size() && s[i + 1] == '\n') continue;
            out.push_back('\n');
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

// Resolve a patch root folder inside a mod dir (some PC mods wrap files one folder deep, e.g. BugFix v1.9.2/BugFix/)
static std::string find_mod_payload_root(const std::string& mod_dir) {
    auto has_markers = [](const std::string& d) {
        return file_exists_path(join_p(d, "codepatches.json")) ||
               dir_exists_path(join_p(d, "codes")) ||
               dir_exists_path(join_p(d, "audios")) ||
               dir_exists_path(join_p(d, "sprites")) ||
               dir_exists_path(join_p(d, "raw")) ||
               file_exists_path(join_p(d, "mod.json"));
    };
    if (has_markers(mod_dir)) return mod_dir;
    auto kids = list_dir_entries(mod_dir);
    for (const auto& k : kids) {
        std::string sub = join_p(mod_dir, k);
        if (dir_exists_path(sub) && has_markers(sub)) return sub;
    }
    // Two levels deep (e.g. "冰冰冰！/mods/Ice")
    for (const auto& k : kids) {
        std::string sub = join_p(mod_dir, k);
        if (!dir_exists_path(sub)) continue;
        for (const auto& k2 : list_dir_entries(sub)) {
            std::string sub2 = join_p(sub, k2);
            if (dir_exists_path(sub2) && has_markers(sub2)) return sub2;
        }
    }
    return mod_dir;
}

} // namespace

bool mod_dir_requires_bytecode_patch(const std::string& mod_dir) {
    std::string root = find_mod_payload_root(mod_dir);
    if (file_exists_path(join_p(root, "codepatches.json"))) return true;
    std::string codes_dir = join_p(root, "codes");
    if (dir_exists_path(codes_dir)) {
        for (const auto& f : list_dir_entries(codes_dir)) {
            if (ext_lower(f) == ".gml") return true;
        }
    }
    return false;
}

ModBuildReport build_patched_wad(const PatchBuildRequest& req) {
    auto t0 = std::chrono::steady_clock::now();
    ModBuildReport rep;
    rep.output_path = req.out_wad_path;

    auto finish = [&]() -> ModBuildReport {
        auto t1 = std::chrono::steady_clock::now();
        rep.elapsed_ms = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        return rep;
    };

    CompatRules compat = parse_compat_rules(req.compat_rules_json);

    // 1. Collect mods & inspect what needs bytecode patching
    struct ModWork {
        std::string id;
        std::string root;
        std::vector<std::string> code_files;     // full paths to codes/*.gml
        std::vector<CodePatchOp> patches;
        std::vector<std::string> audio_files;    // full paths to audios/*.ogg|wav
        std::vector<std::string> sprite_files;   // full paths to sprites/*.png
        std::vector<std::string> object_files;   // full paths to objects/*.json
        std::vector<std::string> shader_dirs;    // full paths to shaders/<name>
        std::string fonts_meta_file;
        std::string sprites_meta_file;
        std::string audios_meta_file;
        std::string string_repl_file;
        bool is_gameplay_code = false;
    };

    std::vector<ModWork> active_mods;
    bool any_code_mod = false;

    // Build ordered input list: optional official hotfix first (bypassing blocked_mods), then user mods
    struct ModInput { std::string dir; bool is_hotfix; };
    std::vector<ModInput> ordered_inputs;
    if (!req.hotfix_dir.empty() && dir_exists_path(req.hotfix_dir)) {
        ordered_inputs.push_back({req.hotfix_dir, true});
    }
    for (const auto& mdir : req.enabled_mod_dirs) {
        ordered_inputs.push_back({mdir, false});
    }

    for (const auto& minp : ordered_inputs) {
        const std::string& mdir = minp.dir;
        std::string root = find_mod_payload_root(mdir);
        size_t sl = mdir.find_last_of("/\\");
        std::string id = minp.is_hotfix ? std::string("hotfix") : ((sl == std::string::npos) ? mdir : mdir.substr(sl + 1));
        std::string id_lo = to_lower_ascii(id);

        // Read optional mod.json / hotfix_meta.json for display/id
        std::string mjson_txt;
        if (read_file_text(join_p(root, minp.is_hotfix ? "hotfix_meta.json" : "mod.json"), mjson_txt)) {
            JsonValue mj; std::string jerr;
            if (parse_json(mjson_txt, mj, jerr) && mj.is_object()) {
                std::string mid = mj.str("id");
                if (!mid.empty()) {
                    id = minp.is_hotfix ? ("hotfix:" + mid) : mid;
                    id_lo = to_lower_ascii(id);
                }
            }
        }

        // Check built-in conflict blocklist (never blocks official hotfix)
        if (!minp.is_hotfix) {
            bool blocked = false;
            for (const auto& blk : compat.blocked_mod_ids) {
                if (id_lo.find(blk) != std::string::npos) {
                    rep.warnings.push_back("Skipped built-in conflicting mod: " + id);
                    blocked = true;
                    break;
                }
            }
            if (blocked) continue;
        }

        ModWork mw;
        mw.id = id;
        mw.root = root;

        // codes/*.gml
        std::string codes_dir = join_p(root, "codes");
        if (dir_exists_path(codes_dir)) {
            for (const auto& f : list_dir_entries(codes_dir)) {
                if (ext_lower(f) == ".gml") {
                    mw.code_files.push_back(join_p(codes_dir, f));
                    mw.is_gameplay_code = true;
                }
            }
        }

        // codepatches.json
        std::string cp_path = join_p(root, "codepatches.json");
        if (file_exists_path(cp_path)) {
            std::string cp_txt;
            if (!read_file_text(cp_path, cp_txt)) {
                rep.errors.push_back("Cannot read " + cp_path);
                return finish();
            }
            JsonValue arr; std::string jerr;
            if (!parse_json(cp_txt, arr, jerr) || !arr.is_array()) {
                rep.errors.push_back("Invalid JSON in " + id + "/codepatches.json: " + jerr);
                return finish();
            }
            for (const auto& item : arr.aval) {
                if (!item.is_object()) continue;
                CodePatchOp op;
                op.entry = item.str("Entry");
                if (op.entry.empty()) op.entry = item.str("entry");
                op.type = (int)item.i64("Type", item.i64("type", 0));
                op.find_str = item.str("Find");
                if (op.find_str.empty()) op.find_str = item.str("find");
                op.value_str = item.str("Value");
                if (op.value_str.empty()) op.value_str = item.str("value");
                op.external_file = item.str("ExternalFile");
                if (op.external_file.empty()) op.external_file = item.str("external_file");
                op.function_name = item.str("Function");
                if (op.function_name.empty()) op.function_name = item.str("function");
                op.on_miss = 1;
                if (const JsonValue* om = item.get("OnMiss") ? item.get("OnMiss") : item.get("onmiss")) {
                    if (om->is_number()) op.on_miss = (int)om->nval;
                    else if (om->is_string()) {
                        std::string s = to_lower_ascii(om->sval);
                        if (s == "notice" || s == "0") op.on_miss = 0;
                        else if (s == "error" || s == "2") op.on_miss = 2;
                        else op.on_miss = 1;
                    }
                }
                op.mod_id = id;
                if (!op.external_file.empty()) {
                    std::string extp = join_p(join_p(root, "codepatches"), op.external_file);
                    if (!file_exists_path(extp)) extp = join_p(root, op.external_file);
                    if (!read_file_text(extp, op.value_str)) {
                        rep.errors.push_back("Missing ExternalFile '" + op.external_file + "' in mod " + id);
                        return finish();
                    }
                }
                if (!op.entry.empty()) {
                    mw.patches.push_back(std::move(op));
                    mw.is_gameplay_code = true;
                }
            }
        }

        // audios/*.ogg|wav
        std::string aud_dir = join_p(root, "audios");
        if (dir_exists_path(aud_dir)) {
            for (const auto& f : list_dir_entries(aud_dir)) {
                std::string e = ext_lower(f);
                if (e == ".ogg" || e == ".wav") {
                    mw.audio_files.push_back(join_p(aud_dir, f));
                }
            }
        }

        // sprites/*.png (only bundled into B-layer if this mod is also a B-layer code mod)
        std::string spr_dir = join_p(root, "sprites");
        if (dir_exists_path(spr_dir)) {
            for (const auto& f : list_dir_entries(spr_dir)) {
                if (ext_lower(f) == ".png") {
                    mw.sprite_files.push_back(join_p(spr_dir, f));
                }
            }
        }

        // objects/*.json (VSML ObjectPatcher)
        std::string obj_dir = join_p(root, "objects");
        if (dir_exists_path(obj_dir)) {
            for (const auto& f : list_dir_entries(obj_dir)) {
                if (ext_lower(f) == ".json") {
                    mw.object_files.push_back(join_p(obj_dir, f));
                    mw.is_gameplay_code = true;
                }
            }
        }

        // shaders/<name>/* (VSML ShaderReplacer)
        std::string sh_dir = join_p(root, "shaders");
        if (dir_exists_path(sh_dir)) {
            for (const auto& d : list_dir_entries(sh_dir)) {
                std::string full = join_p(sh_dir, d);
                if (dir_exists_path(full)) {
                    mw.shader_dirs.push_back(full);
                    mw.is_gameplay_code = true;
                }
            }
        }

        // Pre-staged VSML metadata from PC installer (fonts, sprites, audios, excel strings)
        if (file_exists_path(join_p(root, "fonts_meta.json"))) {
            mw.fonts_meta_file = join_p(root, "fonts_meta.json");
            mw.is_gameplay_code = true;
        }
        if (file_exists_path(join_p(root, "sprites_meta.json"))) {
            mw.sprites_meta_file = join_p(root, "sprites_meta.json");
            mw.is_gameplay_code = true;
        }
        if (file_exists_path(join_p(root, "audios_meta.json"))) {
            mw.audios_meta_file = join_p(root, "audios_meta.json");
            mw.is_gameplay_code = true;
        }
        if (file_exists_path(join_p(root, "string_replacements.json"))) {
            mw.string_repl_file = join_p(root, "string_replacements.json");
            mw.is_gameplay_code = true;
        }

        if (mw.is_gameplay_code) {
            any_code_mod = true;
            active_mods.push_back(std::move(mw));
        }
    }

    if (!any_code_mod) {
        // No B-layer code mods enabled -> remove any stale active WAD so game loads stock!
        if (file_exists_path(req.out_wad_path) && !remove_file_path(req.out_wad_path)) {
            rep.errors.push_back("Cannot remove previous WAD");
            return finish();
        }
        rep.ok = true;
        rep.modded_code = false;
        return finish();
    }

    // 2. Open source index ZIP (~1.4 MB, on-demand per-script decompression)
    StreamingZipReader src_zip;
    std::string src_zip_local = req.src_index_zip_path;
    if (!req.src_index_apk_member.empty() && !req.src_index_zip_path.empty()) {
        StreamingZipReader apk_for_src;
        std::string zerr;
        if (apk_for_src.open(req.src_index_zip_path, zerr)) {
            const ZipEntryMeta* me = apk_for_src.find_ci(req.src_index_apk_member);
            if (me) {
                std::string staged = join_p(req.work_dir, "vst_mod_src.zip");
                if (apk_for_src.extract_to_file(*me, staged, zerr)) {
                    src_zip_local = staged;
                }
            }
        }
    }
    if (!src_zip_local.empty() && file_exists_path(src_zip_local)) {
        std::string zerr;
        if (!src_zip.open(src_zip_local, zerr)) {
            rep.warnings.push_back("Could not open source index ZIP: " + zerr);
        }
    }

    // 3. Stream base WAD (131 MB) once into out_wad.tmp using 64KB chunks!
    //    NEVER loads 110 MB TXTR or 5.9 MB AUDO into RAM!
    size_t sl_out = req.out_wad_path.find_last_of("/\\");
    if (sl_out != std::string::npos) ensure_dir_recursive(req.out_wad_path.substr(0, sl_out));
    std::string tmp_wad = req.out_wad_path + ".building";
    FILE* out_fp = std::fopen(tmp_wad.c_str(), "wb+");
    if (!out_fp) {
        rep.errors.push_back("Cannot create output WAD: " + tmp_wad);
        return finish();
    }

    uint64_t orig_file_size = 0;
    Sha256 base_hasher;
    uint64_t hashed_bytes = 0;
    auto stream_sink = [&](const uint8_t* p, size_t n) -> bool {
        if (std::fwrite(p, 1, n, out_fp) != n) return false;
        if (hashed_bytes < 65536) {
            size_t take = (size_t)std::min<uint64_t>(n, 65536 - hashed_bytes);
            base_hasher.update(p, take);
            hashed_bytes += take;
        }
        orig_file_size += n;
        return true;
    };

    if (!req.base_wad_zip_member.empty()) {
        StreamingZipReader apk;
        std::string zerr;
        if (!apk.open(req.base_wad_path, zerr)) {
            std::fclose(out_fp); remove_file_path(tmp_wad);
            rep.errors.push_back("Open base APK failed: " + zerr);
            return finish();
        }
        const ZipEntryMeta* e = apk.find_ci(req.base_wad_zip_member);
        if (!e) {
            std::fclose(out_fp); remove_file_path(tmp_wad);
            rep.errors.push_back("Missing " + req.base_wad_zip_member + " in APK");
            return finish();
        }
        if (!apk.stream_entry(*e, stream_sink, zerr)) {
            std::fclose(out_fp); remove_file_path(tmp_wad);
            rep.errors.push_back("Stream base game.droid failed: " + zerr);
            return finish();
        }
    } else {
        FILE* in_fp = std::fopen(req.base_wad_path.c_str(), "rb");
        if (!in_fp) {
            std::fclose(out_fp); remove_file_path(tmp_wad);
            rep.errors.push_back("Cannot open base WAD: " + req.base_wad_path);
            return finish();
        }
        uint8_t buf[65536];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), in_fp)) > 0) {
            if (!stream_sink(buf, n)) {
                std::fclose(in_fp); std::fclose(out_fp); remove_file_path(tmp_wad);
                rep.errors.push_back("Disk write failed while copying base WAD");
                return finish();
            }
        }
        std::fclose(in_fp);
    }
    std::fflush(out_fp);
    rep.base_sha256 = base_hasher.final_hex();

    // The PC installer passes only the metadata prefix. Appending CODE after
    // a multi-GiB texture/audio tail overflows signed bytecode displacements.
    if (orig_file_size < 16 || orig_file_size > 0x70000000ULL) {
        std::fclose(out_fp); remove_file_path(tmp_wad);
        rep.errors.push_back("Base WAD size invalid");
        return finish();
    }

    // 4. Scan FORM chunk headers directly from out_fp (takes < 0.2ms, 0 RAM!)
    std::unordered_map<std::string, ChunkSpan> chunks;
    ChunkSpan last_chunk;
    {
        uint8_t hdr[8];
        vst_fseek64(out_fp, 0, SEEK_SET);
        if (std::fread(hdr, 1, 8, out_fp) != 8 || std::memcmp(hdr, "FORM", 4) != 0) {
            std::fclose(out_fp); remove_file_path(tmp_wad);
            rep.errors.push_back("Base WAD is not a FORM file");
            return finish();
        }
        uint64_t pos = 8;
        while (pos + 8 <= orig_file_size) {
            vst_fseek64(out_fp, (int64_t)pos, SEEK_SET);
            if (std::fread(hdr, 1, 8, out_fp) != 8) break;
            ChunkSpan sp;
            sp.id.assign((const char*)hdr, 4);
            sp.header_off = (uint32_t)pos;
            sp.data_off = (uint32_t)(pos + 8);
            sp.size = r32(hdr + 4);
            chunks[sp.id] = sp;
            last_chunk = sp;
            pos += 8ULL + sp.size;
        }
    }

    for (const char* req_c : {"STRG", "CODE", "VARI", "FUNC", "SCPT", "OBJT"}) {
        if (chunks.find(req_c) == chunks.end()) {
            std::fclose(out_fp); remove_file_path(tmp_wad);
            rep.errors.push_back(std::string("Missing required chunk: ") + req_c);
            return finish();
        }
    }

    // 5. Load ONLY small structural chunks (~10 MB total! TXTR 110MB & AUDO 5.9MB stay on disk!)
    std::vector<uint8_t> strg_buf, vari_buf, func_buf, scpt_buf, glob_buf, objt_buf, sond_buf, sprt_buf, tpag_buf, shdr_buf, font_buf, bgnd_buf;
    if (!read_chunk_bytes(out_fp, chunks["STRG"], strg_buf) ||
        !read_chunk_bytes(out_fp, chunks["VARI"], vari_buf) ||
        !read_chunk_bytes(out_fp, chunks["FUNC"], func_buf) ||
        !read_chunk_bytes(out_fp, chunks["SCPT"], scpt_buf) ||
        !read_chunk_bytes(out_fp, chunks["OBJT"], objt_buf)) {
        std::fclose(out_fp); remove_file_path(tmp_wad);
        rep.errors.push_back("Failed to read core WAD metadata chunks");
        return finish();
    }
    if (chunks.count("GLOB")) read_chunk_bytes(out_fp, chunks["GLOB"], glob_buf);
    if (chunks.count("SOND")) read_chunk_bytes(out_fp, chunks["SOND"], sond_buf);
    if (chunks.count("SPRT")) read_chunk_bytes(out_fp, chunks["SPRT"], sprt_buf);
    if (chunks.count("TPAG")) read_chunk_bytes(out_fp, chunks["TPAG"], tpag_buf);
    if (chunks.count("SHDR")) read_chunk_bytes(out_fp, chunks["SHDR"], shdr_buf);
    if (chunks.count("FONT")) read_chunk_bytes(out_fp, chunks["FONT"], font_buf);
    if (chunks.count("BGND")) read_chunk_bytes(out_fp, chunks["BGND"], bgnd_buf);

    uint32_t strg_data_off = chunks["STRG"].data_off;
    auto get_str = [&](uint32_t str_data_ptr) -> std::string {
        std::string s = read_str_from_strg_buf(strg_buf, strg_data_off, str_data_ptr);
        if (s.empty() && str_data_ptr > 4) s = read_str_at_file(out_fp, str_data_ptr);
        return s;
    };

    // Parse STRG pointer table + value -> index map
    uint32_t orig_strg_cnt = r32(strg_buf.data());
    std::vector<uint32_t> strg_offs(orig_strg_cnt);
    std::unordered_map<std::string, uint32_t> str_to_idx;
    str_to_idx.reserve(orig_strg_cnt + 2048);
    for (uint32_t i = 0; i < orig_strg_cnt; ++i) {
        uint32_t off = r32(strg_buf.data() + 4 + i * 4);
        strg_offs[i] = off;
        std::string val = read_str_from_strg_buf(strg_buf, strg_data_off, off + 4);
        str_to_idx.emplace(std::move(val), i);
    }

    std::vector<std::string> added_strings;
    auto intern_string = [&](const std::string& val) -> uint32_t {
        auto it = str_to_idx.find(val);
        if (it != str_to_idx.end()) return it->second;
        uint32_t idx = orig_strg_cnt + (uint32_t)added_strings.size();
        added_strings.push_back(val);
        str_to_idx.emplace(val, idx);
        return idx;
    };

    // Build AssetLookup for GML compiler (objects, sprites, sounds, rooms, fonts, scripts, etc.)
    AssetLookup assets;
    populate_gm_builtins(assets);

    auto index_named_chunk = [&](const std::string& cid, std::unordered_map<std::string, uint32_t>& dst) {
        if (!chunks.count(cid)) return;
        std::vector<uint8_t> b;
        // For huge chunks (none of these are huge except ROOM 514KB & FONT 2.8MB), read only pointer table + first 4 bytes of each record!
        const ChunkSpan& sp = chunks[cid];
        uint8_t cb[4];
        vst_fseek64(out_fp, (int64_t)sp.data_off, SEEK_SET);
        if (std::fread(cb, 1, 4, out_fp) != 4) return;
        uint32_t cnt = r32(cb);
        if (cnt > 200000) return;
        std::vector<uint32_t> offs(cnt);
        if (cnt > 0 && std::fread(offs.data(), 4, cnt, out_fp) != cnt) return;
        for (uint32_t i = 0; i < cnt; ++i) {
            uint8_t np[4];
            if (vst_fseek64(out_fp, (int64_t)offs[i], SEEK_SET) == 0 && std::fread(np, 1, 4, out_fp) == 4) {
                std::string nm = get_str(r32(np));
                if (!nm.empty()) dst[nm] = i;
            }
        }
    };
    index_named_chunk("OBJT", assets.objects);
    index_named_chunk("SPRT", assets.sprites);
    index_named_chunk("SOND", assets.sounds);
    index_named_chunk("ROOM", assets.rooms);
    index_named_chunk("BGND", assets.backgrounds);
    index_named_chunk("PATH", assets.paths);
    index_named_chunk("FONT", assets.fonts);
    index_named_chunk("TMLN", assets.timelines);
    index_named_chunk("SHDR", assets.shaders);

    // Parse SCPT entries
    uint32_t orig_scpt_cnt = r32(scpt_buf.data());
    std::vector<OrigScptEntry> scpt_entries(orig_scpt_cnt);
    for (uint32_t i = 0; i < orig_scpt_cnt; ++i) {
        uint32_t ptr = r32(scpt_buf.data() + 4 + i * 4);
        uint32_t rel = ptr - chunks["SCPT"].data_off;
        scpt_entries[i].name_ptr = r32(scpt_buf.data() + rel);
        scpt_entries[i].name = get_str(scpt_entries[i].name_ptr);
        scpt_entries[i].code_id = r32(scpt_buf.data() + rel + 4);
        std::string sname = scpt_entries[i].name;
        if (sname.compare(0, 11, "gml_Script_") == 0) {
            assets.scripts[sname.substr(11)] = i;
        } else {
            assets.scripts[sname] = i;
        }
    }

    // Parse CODE entry headers ONLY (NOT the 6.4 MB bytecode blobs!)
    std::vector<OrigCodeEntry> code_entries;
    std::unordered_map<std::string, uint32_t> code_name_to_idx;
    {
        const ChunkSpan& csp = chunks["CODE"];
        uint8_t cb[4];
        vst_fseek64(out_fp, (int64_t)csp.data_off, SEEK_SET);
        std::fread(cb, 1, 4, out_fp);
        uint32_t ccnt = r32(cb);
        std::vector<uint32_t> coffs(ccnt);
        std::fread(coffs.data(), 4, ccnt, out_fp);
        code_entries.resize(ccnt);
        code_name_to_idx.reserve(ccnt + 256);
        for (uint32_t i = 0; i < ccnt; ++i) {
            uint8_t rec[20];
            vst_fseek64(out_fp, (int64_t)coffs[i], SEEK_SET);
            std::fread(rec, 1, 20, out_fp);
            OrigCodeEntry& e = code_entries[i];
            e.name_ptr = r32(rec);
            e.name = get_str(e.name_ptr);
            e.bc_len = r32(rec + 4);
            e.locals_args = r32(rec + 8);
            int32_t rel_off = rs32(rec + 12);
            e.blob_abs = (uint32_t)((int64_t)(coffs[i] + 12) + (int64_t)rel_off);
            e.offset = r32(rec + 16);
            code_name_to_idx[e.name] = i;
        }
    }

    // Parse VARI existing table to map (name, inst) -> var_id & track max var_id
    uint32_t vari_cnt1 = r32(vari_buf.data());
    uint32_t vari_cnt2 = r32(vari_buf.data() + 4);
    uint32_t vari_max_locals = r32(vari_buf.data() + 8);
    uint32_t orig_vari_count = (vari_buf.size() >= 12) ? (uint32_t)((vari_buf.size() - 12) / 20) : 0;
    std::vector<OrigVariEntry> orig_varis(orig_vari_count);
    std::unordered_map<std::string, uint32_t> known_var_ids; // key: name + "#" + inst
    std::unordered_set<std::string> base_self_vari_names;
    uint32_t next_var_id = std::max(vari_cnt1, vari_cnt2);
    for (uint32_t i = 0; i < orig_vari_count; ++i) {
        const uint8_t* p = vari_buf.data() + 12 + i * 20;
        OrigVariEntry& v = orig_varis[i];
        v.name_ptr = r32(p);
        v.name = get_str(v.name_ptr);
        v.inst = rs32(p + 4);
        v.var_id = r32(p + 8);
        v.occ = r32(p + 12);
        v.first_addr = r32(p + 16);
        if (v.inst == -1) base_self_vari_names.insert(v.name);
        if (v.inst != -6 && v.var_id < 0x10000000u && v.var_id >= next_var_id) next_var_id = v.var_id + 1;
        known_var_ids[v.name + "#" + std::to_string(v.inst)] = v.var_id;
        // Also remember any non-builtin var_id by name for cross-scope resolution
        if (v.inst != -6 && v.var_id < 0x10000000u) {
            known_var_ids.emplace(v.name + "#ANY", v.var_id);
        }
    }

    // Parse FUNC existing table + preserve any platform-specific trailing bytes (0B Android, 8B iOS)
    uint32_t orig_func_count = r32(func_buf.data());
    std::vector<OrigFuncEntry> orig_funcs(orig_func_count);
    std::unordered_set<std::string> base_func_names;
    base_func_names.reserve(orig_func_count + 64);
    for (uint32_t i = 0; i < orig_func_count; ++i) {
        const uint8_t* p = func_buf.data() + 4 + i * 12;
        orig_funcs[i].name_ptr = r32(p);
        orig_funcs[i].name = get_str(orig_funcs[i].name_ptr);
        orig_funcs[i].occ = r32(p + 4);
        orig_funcs[i].first_addr = r32(p + 8);
        base_func_names.insert(orig_funcs[i].name);
        // Every non-gml_Script_ entry in base FUNC is a verified VM built-in or extension function!
        if (orig_funcs[i].name.compare(0, 11, "gml_Script_") != 0) {
            assets.builtin_funcs.insert(orig_funcs[i].name);
            // Allow passing non-gml_Script_ FUNC entries (e.g. TGMX EaseOutQuint,
            // callback_system_filter_func) as first-class function values unless
            // shadowed by an existing self instance variable name.
            if (orig_funcs[i].name.compare(0, 2, "@@") != 0 &&
                !base_self_vari_names.count(orig_funcs[i].name)) {
                assets.direct_func_refs.insert(orig_funcs[i].name);
            }
        }
    }
#ifdef VST_PC_PREFIX
    static const char *desktop_builtins[] = {
#include "pc_functions.inc"
    };
    for (const char *name : desktop_builtins) assets.builtin_funcs.insert(name);
    for (const auto &fn : base_func_names) {
        // Desktop legacy scripts sometimes use direct FUNC names without a gml_Script_ alias.
        if (!base_func_names.count("gml_Script_" + fn)) assets.scripts.erase(fn);
    }
#endif
    std::vector<uint8_t> orig_func_tail;
    size_t func_entries_end = 4 + (size_t)orig_func_count * 12;
    if (func_buf.size() > func_entries_end) {
        orig_func_tail.assign(func_buf.begin() + func_entries_end, func_buf.end());
    }

    // Read AUDO and TXTR pointer tables ONLY (tiny! 633*4 B and 120*4 B — never read payloads!)
    std::vector<uint32_t> orig_audo_offs;
    if (chunks.count("AUDO")) {
        uint8_t cb[4];
        vst_fseek64(out_fp, (int64_t)chunks["AUDO"].data_off, SEEK_SET);
        std::fread(cb, 1, 4, out_fp);
        uint32_t acnt = r32(cb);
        orig_audo_offs.resize(acnt);
        if (acnt > 0) std::fread(orig_audo_offs.data(), 4, acnt, out_fp);
    }
    std::vector<uint32_t> orig_txtr_offs;
    if (chunks.count("TXTR")) {
        uint8_t cb[4];
        vst_fseek64(out_fp, (int64_t)chunks["TXTR"].data_off, SEEK_SET);
        std::fread(cb, 1, 4, out_fp);
        uint32_t tcnt = r32(cb);
        orig_txtr_offs.resize(tcnt);
        if (tcnt > 0) std::fread(orig_txtr_offs.data(), 4, tcnt, out_fp);
    }

    // 6. Stage mod audios, sprites, objects, shaders, fonts, and string replacements first
    //    so ALL newly created asset IDs exist in AssetLookup before compiling GML!
    std::vector<NewAudioAsset> new_audios;
    std::vector<NewSpriteAsset> new_sprites;
    std::vector<NewObjectDef> new_objects;
    std::vector<NewShaderDef> new_shaders;
    std::vector<NewFontDef> new_fonts;
    std::vector<ExtSpriteMeta> ext_sprites;
    std::vector<ExtAudioMeta> ext_audios;
    std::vector<AppendedTpag> extra_tpags;
    std::unordered_map<std::string, std::string> string_replacements;

    uint32_t orig_sond_cnt = sond_buf.empty() ? 0 : r32(sond_buf.data());
    uint32_t orig_sprt_cnt = sprt_buf.empty() ? 0 : r32(sprt_buf.data());
    uint32_t orig_tpag_cnt = tpag_buf.empty() ? 0 : r32(tpag_buf.data());
    uint32_t orig_objt_cnt = objt_buf.empty() ? 0 : r32(objt_buf.data());
    uint32_t orig_shdr_cnt = shdr_buf.empty() ? 0 : r32(shdr_buf.data());
    uint32_t orig_font_cnt = font_buf.empty() ? 0 : r32(font_buf.data());
    uint32_t orig_bgnd_cnt = bgnd_buf.empty() ? 0 : r32(bgnd_buf.data());

    uint32_t added_obj_cnt = 0;
    uint32_t added_shdr_cnt = 0;
    uint32_t added_font_cnt = 0;
    uint32_t added_ext_sprt_cnt = 0;
    uint32_t added_ext_bgnd_cnt = 0;
    uint32_t added_ext_sond_cnt = 0;

    auto ensure_object_exists = [&](const std::string& name, const std::string& parent, bool awake) {
        if (name.empty()) return;
        if (assets.objects.count(name)) return;
        NewObjectDef od;
        od.name = name;
        od.parent = parent;
        od.awake = awake;
        od.obj_index = orig_objt_cnt + added_obj_cnt++;
        assets.objects[name] = od.obj_index;
        intern_string(name);
        new_objects.push_back(std::move(od));
    };

    for (const auto& mw : active_mods) {
        // 6a. Excel string replacements (VSML StringReplacer)
        if (!mw.string_repl_file.empty()) {
            std::string txt;
            if (read_file_text(mw.string_repl_file, txt)) {
                JsonValue root; std::string jerr;
                if (parse_json(txt, root, jerr) && root.is_object()) {
                    for (const auto& kv : root.oval) {
                        if (kv.second.is_string()) {
                            string_replacements[kv.first] = kv.second.sval;
                        }
                    }
                }
            }
        }

        // 6b. objects/*.json (VSML ObjectPatcher)
        for (const auto& of : mw.object_files) {
            std::string txt;
            if (!read_file_text(of, txt)) continue;
            JsonValue obj; std::string jerr;
            if (!parse_json(txt, obj, jerr) || !obj.is_object()) {
                rep.errors.push_back("Invalid object JSON: " + of + " (" + jerr + ")");
                std::fclose(out_fp); remove_file_path(tmp_wad);
                return finish();
            }
            std::string oname = obj.str("Name");
            if (oname.empty()) oname = obj.str("name");
            std::string oparent = obj.str("Parent");
            if (oparent.empty()) oparent = obj.str("parent");
            bool oawake = obj.flag("Awake", obj.flag("awake", true));
            ensure_object_exists(oname, oparent, oawake);
        }

        // Auto-create objects referenced by codes/gml_Object_<obj>_<Ev>_<Sub>.gml (VSML AutoCreateAssets)
        for (const auto& cf : mw.code_files) {
            size_t sl = cf.find_last_of("/\\");
            std::string entry = stem_no_ext((sl == std::string::npos) ? cf : cf.substr(sl + 1));
            std::string obj_nm; uint32_t et = 0, es = 0;
            if (parse_event_entry_name(entry, obj_nm, et, es)) {
                ensure_object_exists(obj_nm, "", true);
            }
        }

        // 6c. shaders/<name>/* (VSML ShaderReplacer)
        for (const auto& sd : mw.shader_dirs) {
            size_t sl = sd.find_last_of("/\\");
            std::string sname = (sl == std::string::npos) ? sd : sd.substr(sl + 1);
            if (sname.empty()) continue;
            NewShaderDef sh;
            sh.name = sname;
            std::string ttxt;
            if (read_file_text(join_p(sd, "Type.txt"), ttxt)) {
                if (ttxt.find("GLSL_ES") != std::string::npos) sh.type = 1;
                else if (ttxt.find("GLSL") != std::string::npos) sh.type = 2;
                else if (ttxt.find("HLSL9") != std::string::npos) sh.type = 3;
                else if (ttxt.find("HLSL11") != std::string::npos) sh.type = 4;
                else if (ttxt.find("PSSL") != std::string::npos) sh.type = 5;
                else if (ttxt.find("Cg_PSVita") != std::string::npos) sh.type = 6;
                else if (ttxt.find("Cg_PS3") != std::string::npos) sh.type = 7;
            }
            read_file_text(join_p(sd, "GLSL_ES_Vertex.txt"), sh.glsl_es_vert);
            read_file_text(join_p(sd, "GLSL_ES_Fragment.txt"), sh.glsl_es_frag);
            read_file_text(join_p(sd, "GLSL_Vertex.txt"), sh.glsl_vert);
            read_file_text(join_p(sd, "GLSL_Fragment.txt"), sh.glsl_frag);
            read_file_text(join_p(sd, "HLSL9_Vertex.txt"), sh.hlsl9_vert);
            read_file_text(join_p(sd, "HLSL9_Fragment.txt"), sh.hlsl9_frag);
            read_file_bytes(join_p(sd, "HLSL11_VertexData.bin"), sh.hlsl11_vert, 8ULL * 1024 * 1024);
            read_file_bytes(join_p(sd, "HLSL11_PixelData.bin"), sh.hlsl11_pix, 8ULL * 1024 * 1024);
            read_file_bytes(join_p(sd, "PSSL_VertexData.bin"), sh.pssl_vert, 8ULL * 1024 * 1024);
            read_file_bytes(join_p(sd, "PSSL_PixelData.bin"), sh.pssl_pix, 8ULL * 1024 * 1024);
            read_file_bytes(join_p(sd, "Cg_PSVita_VertexData.bin"), sh.vita_vert, 8ULL * 1024 * 1024);
            read_file_bytes(join_p(sd, "Cg_PSVita_PixelData.bin"), sh.vita_pix, 8ULL * 1024 * 1024);
            read_file_bytes(join_p(sd, "Cg_PS3_VertexData.bin"), sh.ps3_vert, 8ULL * 1024 * 1024);
            read_file_bytes(join_p(sd, "Cg_PS3_PixelData.bin"), sh.ps3_pix, 8ULL * 1024 * 1024);
            std::string atxt;
            if (read_file_text(join_p(sd, "VertexShaderAttributes.txt"), atxt)) {
                atxt = normalize_newlines(atxt);
                size_t p = 0;
                while (p <= atxt.size()) {
                    size_t nl = atxt.find('\n', p);
                    size_t end = (nl == std::string::npos) ? atxt.size() : nl;
                    std::string line = atxt.substr(p, end - p);
                    while (!line.empty() && std::isspace((unsigned char)line.front())) line.erase(line.begin());
                    while (!line.empty() && std::isspace((unsigned char)line.back())) line.pop_back();
                    if (!line.empty()) {
                        intern_string(line);
                        sh.attrs.push_back(std::move(line));
                    }
                    if (nl == std::string::npos) break;
                    p = nl + 1;
                }
            }
            intern_string(sh.name);
            intern_string(sh.glsl_es_vert);
            intern_string(sh.glsl_es_frag);
            intern_string(sh.glsl_vert);
            intern_string(sh.glsl_frag);
            intern_string(sh.hlsl9_vert);
            intern_string(sh.hlsl9_frag);
            auto sit = assets.shaders.find(sh.name);
            if (sit != assets.shaders.end()) {
                sh.existing_idx = (int32_t)sit->second;
                sh.shdr_index = sit->second;
            } else {
                sh.existing_idx = -1;
                sh.shdr_index = orig_shdr_cnt + added_shdr_cnt++;
                assets.shaders[sh.name] = sh.shdr_index;
            }
            new_shaders.push_back(std::move(sh));
        }

        // 6d. fonts_meta.json (VSML FontReplacer)
        if (!mw.fonts_meta_file.empty()) {
            std::string txt;
            if (read_file_text(mw.fonts_meta_file, txt)) {
                JsonValue arr; std::string jerr;
                if (!parse_json(txt, arr, jerr) || !arr.is_array()) {
                    rep.errors.push_back("Invalid fonts_meta.json: " + jerr);
                    std::fclose(out_fp); remove_file_path(tmp_wad);
                    return finish();
                }
                for (const auto& item : arr.aval) {
                    if (!item.is_object()) continue;
                    NewFontDef nf;
                    nf.name = item.str("name");
                    nf.display_name = item.str("display_name", nf.name);
                    nf.em_size = (float)(item.get("em_size") && item.get("em_size")->is_number() ? item.get("em_size")->nval : 12.0);
                    nf.bold = item.flag("bold", false);
                    nf.italic = item.flag("italic", false);
                    nf.charset = (uint8_t)item.i64("charset", 0);
                    nf.antialiasing = (uint8_t)item.i64("antialiasing", 0);
                    nf.scale_x = (float)(item.get("scale_x") && item.get("scale_x")->is_number() ? item.get("scale_x")->nval : 1.0);
                    nf.scale_y = (float)(item.get("scale_y") && item.get("scale_y")->is_number() ? item.get("scale_y")->nval : 1.0);
                    nf.range_start = (uint16_t)item.i64("range_start", 32);
                    nf.range_end = (uint32_t)item.i64("range_end", 127);
                    nf.tex_w = (uint16_t)item.i64("width", 0);
                    nf.tex_h = (uint16_t)item.i64("height", 0);
                    nf.txtr_index = (uint16_t)item.i64("txtr_index", 0);
                    if (const JsonValue* gl = item.get("glyphs"); gl && gl->is_array()) {
                        nf.glyphs.reserve(gl->aval.size());
                        for (const auto& g : gl->aval) {
                            if (!g.is_array() || g.aval.size() < 7) continue;
                            FontGlyphDef gd;
                            gd.ch = (uint16_t)g.aval[0].nval;
                            gd.sx = (uint16_t)g.aval[1].nval;
                            gd.sy = (uint16_t)g.aval[2].nval;
                            gd.sw = (uint16_t)g.aval[3].nval;
                            gd.sh = (uint16_t)g.aval[4].nval;
                            gd.shift = (int16_t)g.aval[5].nval;
                            gd.offset = (int16_t)g.aval[6].nval;
                            nf.glyphs.push_back(gd);
                        }
                    }
                    if (nf.name.empty() || nf.tex_w == 0 || nf.tex_h == 0) continue;
                    nf.tpag_slot = (uint32_t)extra_tpags.size();
                    extra_tpags.push_back({0, 0, nf.tex_w, nf.tex_h, 0, 0, nf.tex_w, nf.tex_h, nf.tex_w, nf.tex_h, nf.txtr_index});
                    intern_string(nf.name);
                    intern_string(nf.display_name);
                    auto fit = assets.fonts.find(nf.name);
                    if (fit != assets.fonts.end()) {
                        nf.existing_idx = (int32_t)fit->second;
                        nf.font_index = fit->second;
                    } else {
                        nf.existing_idx = -1;
                        nf.font_index = orig_font_cnt + added_font_cnt++;
                        assets.fonts[nf.name] = nf.font_index;
                    }
                    new_fonts.push_back(std::move(nf));
                }
            }
        }

        // 6e. sprites_meta.json (PC new/resized sprites & backgrounds appended to media tail)
        if (!mw.sprites_meta_file.empty()) {
            std::string txt;
            if (read_file_text(mw.sprites_meta_file, txt)) {
                JsonValue arr; std::string jerr;
                if (parse_json(txt, arr, jerr) && arr.is_array()) {
                    for (const auto& item : arr.aval) {
                        if (!item.is_object()) continue;
                        ExtSpriteMeta sm;
                        sm.name = item.str("name");
                        sm.is_background = item.flag("is_background", false);
                        if (const JsonValue* frs = item.get("frames"); frs && frs->is_array()) {
                            for (const auto& fr : frs->aval) {
                                if (!fr.is_object()) continue;
                                ExtSpriteFrameMeta fm;
                                fm.frame = (int)fr.i64("frame", 0);
                                fm.sx = (uint16_t)fr.i64("sx", 0);
                                fm.sy = (uint16_t)fr.i64("sy", 0);
                                fm.sw = (uint16_t)fr.i64("sw", 0);
                                fm.sh = (uint16_t)fr.i64("sh", 0);
                                fm.tx = (uint16_t)fr.i64("tx", 0);
                                fm.ty = (uint16_t)fr.i64("ty", 0);
                                fm.bw = (uint16_t)fr.i64("bw", fm.sw);
                                fm.bh = (uint16_t)fr.i64("bh", fm.sh);
                                fm.txtr_index = (uint16_t)fr.i64("txtr_index", 0);
                                fm.tpag_slot = (uint32_t)extra_tpags.size();
                                extra_tpags.push_back({fm.sx, fm.sy, fm.sw, fm.sh, fm.tx, fm.ty, fm.sw, fm.sh, fm.bw, fm.bh, fm.txtr_index});
                                sm.frames.push_back(fm);
                            }
                        }
                        if (sm.name.empty() || sm.frames.empty()) continue;
                        intern_string(sm.name);
                        if (sm.is_background) {
                            auto bit = assets.backgrounds.find(sm.name);
                            if (bit != assets.backgrounds.end()) {
                                sm.existing_idx = (int32_t)bit->second;
                                sm.asset_index = bit->second;
                            } else {
                                sm.existing_idx = -1;
                                sm.asset_index = orig_bgnd_cnt + added_ext_bgnd_cnt++;
                                assets.backgrounds[sm.name] = sm.asset_index;
                            }
                        } else {
                            auto sit = assets.sprites.find(sm.name);
                            if (sit != assets.sprites.end()) {
                                sm.existing_idx = (int32_t)sit->second;
                                sm.asset_index = sit->second;
                            } else {
                                sm.existing_idx = -1;
                                sm.asset_index = orig_sprt_cnt + added_ext_sprt_cnt++;
                                assets.sprites[sm.name] = sm.asset_index;
                            }
                        }
                        ext_sprites.push_back(std::move(sm));
                        rep.sprites_added++;
                    }
                }
            }
        }

        // 6f. audios_meta.json (PC brand-new sounds appended to AUDO media tail)
        if (!mw.audios_meta_file.empty()) {
            std::string txt;
            if (read_file_text(mw.audios_meta_file, txt)) {
                JsonValue arr; std::string jerr;
                if (parse_json(txt, arr, jerr) && arr.is_array()) {
                    for (const auto& item : arr.aval) {
                        if (!item.is_object()) continue;
                        ExtAudioMeta am;
                        am.name = item.str("name");
                        am.filename = item.str("filename", am.name + ".ogg");
                        am.ext = item.str("ext", ".ogg");
                        am.audo_index = (uint32_t)item.i64("audo_index", 0);
                        am.duration_sec = (float)(item.get("duration_sec") && item.get("duration_sec")->is_number() ? item.get("duration_sec")->nval : 1.0);
                        if (am.name.empty() || assets.sounds.count(am.name)) continue;
                        am.sond_index = orig_sond_cnt + added_ext_sond_cnt++;
                        assets.sounds[am.name] = am.sond_index;
                        intern_string(am.name);
                        intern_string(am.filename);
                        ext_audios.push_back(std::move(am));
                        rep.sounds_added++;
                    }
                }
            }
        }

        for (const auto& af : mw.audio_files) {
            size_t sl = af.find_last_of("/\\");
            std::string fn = (sl == std::string::npos) ? af : af.substr(sl + 1);
            std::string nm = stem_no_ext(fn);
            std::vector<uint8_t> data;
            if (!read_file_bytes(af, data, 32ULL * 1024 * 1024) || data.empty()) continue;
            // If sound already exists in game (like ice_note_hit!), we can still reuse its ID or replace
            if (assets.sounds.count(nm)) {
                rep.warnings.push_back("Sound '" + nm + "' already exists in base game; reusing existing sound ID.");
                continue;
            }
            NewAudioAsset na;
            na.name = nm;
            na.ext = ext_lower(fn);
            na.filename = fn;
            na.data = std::move(data);
            na.audo_index = (uint32_t)(orig_audo_offs.size() + new_audios.size());
            na.sond_index = (uint32_t)(orig_sond_cnt + new_audios.size());
            assets.sounds[nm] = na.sond_index;
            intern_string(na.name);
            intern_string(na.ext);
            intern_string(na.filename);
            new_audios.push_back(std::move(na));
            rep.sounds_added++;
        }

        // Group sprites by base name (<name>_<frame>.png or <name>.png)
        std::map<std::string, std::map<int, std::string>> spr_groups;
        for (const auto& sf : mw.sprite_files) {
            size_t sl = sf.find_last_of("/\\");
            std::string fn = (sl == std::string::npos) ? sf : sf.substr(sl + 1);
            std::string base = stem_no_ext(fn);
            int frame = 0;
            size_t u = base.rfind('_');
            if (u != std::string::npos && u + 1 < base.size()) {
                bool digits = true;
                for (size_t k = u + 1; k < base.size(); ++k) if (base[k] < '0' || base[k] > '9') { digits = false; break; }
                if (digits) {
                    frame = std::atoi(base.substr(u + 1).c_str());
                    base = base.substr(0, u);
                }
            }
            spr_groups[base][frame] = sf;
        }
        for (const auto& sg : spr_groups) {
            NewSpriteAsset ns;
            ns.name = sg.first;
            for (const auto& fr : sg.second) {
                std::vector<uint8_t> png;
                uint32_t pw = 0, ph = 0;
                if (read_file_bytes(fr.second, png, 16ULL * 1024 * 1024) && parse_png_dims(png, pw, ph)) {
                    if (ns.width == 0) { ns.width = pw; ns.height = ph; }
                    ns.txtr_indices.push_back((uint32_t)(orig_txtr_offs.size() + new_sprites.size() + ns.png_frames.size()));
                    ns.tpag_indices.push_back((uint32_t)(orig_tpag_cnt + new_sprites.size() + ns.png_frames.size()));
                    ns.png_frames.push_back(std::move(png));
                }
            }
            if (ns.png_frames.empty()) continue;
            auto it = assets.sprites.find(ns.name);
            if (it != assets.sprites.end()) {
                ns.existing_sprt_idx = (int32_t)it->second;
                ns.sprt_index = it->second;
            } else {
                ns.existing_sprt_idx = -1;
                ns.sprt_index = (uint32_t)(orig_sprt_cnt + new_sprites.size());
                assets.sprites[ns.name] = ns.sprt_index;
                intern_string(ns.name);
            }
            new_sprites.push_back(std::move(ns));
            rep.sprites_added++;
        }
    }

    // Re-compute sequential TXTR & TPAG indices cleanly for multi-frame sprites
    {
        uint32_t cur_tx = (uint32_t)orig_txtr_offs.size();
        uint32_t cur_tp = orig_tpag_cnt;
        for (auto& ns : new_sprites) {
            ns.txtr_indices.clear();
            ns.tpag_indices.clear();
            for (size_t f = 0; f < ns.png_frames.size(); ++f) {
                ns.txtr_indices.push_back(cur_tx++);
                ns.tpag_indices.push_back(cur_tp++);
            }
        }
    }

    // 7. Build effective GML text map for every entry touched by codes/*.gml or codepatches.json
    //    Pre-scan global function declarations across codes/*.gml so cross-script calls resolve cleanly!
    std::map<std::string, std::string> modified_sources;
    std::vector<std::string> entry_order;
    auto touch_entry = [&](const std::string& entry, const std::string& initial_src) {
        if (!modified_sources.count(entry)) {
            entry_order.push_back(entry);
        }
        modified_sources[entry] = initial_src;
    };

    auto load_base_source = [&](const std::string& entry, std::string& out_src) -> bool {
        if (modified_sources.count(entry)) {
            out_src = modified_sources[entry];
            return true;
        }
        if (!src_zip.is_open()) return false;
        const ZipEntryMeta* ze = src_zip.find(entry + ".gml");
        if (!ze) ze = src_zip.find_ci(entry + ".gml");
        if (!ze) return false;
        std::string zerr;
        if (!src_zip.read_entry_str(*ze, out_src, zerr)) return false;
        out_src = normalize_newlines(out_src);
        return true;
    };

    // First pass: register new codes/*.gml and pre-scan their `function foo(` names into assets.scripts
    for (const auto& mw : active_mods) {
        rep.applied_mod_ids.push_back(mw.id);
        rep.mods_applied++;
        for (const auto& cf : mw.code_files) {
            size_t sl = cf.find_last_of("/\\");
            std::string fn = (sl == std::string::npos) ? cf : cf.substr(sl + 1);
            std::string entry = stem_no_ext(fn);
            std::string src;
            if (!read_file_text(cf, src)) {
                rep.errors.push_back("Cannot read " + cf);
                std::fclose(out_fp); remove_file_path(tmp_wad);
                return finish();
            }
            src = normalize_newlines(src);
            touch_entry(entry, src);
        }
    }

    // Second pass: apply codepatches.json in exact mod order
    for (const auto& mw : active_mods) {
        for (size_t pi = 0; pi < mw.patches.size(); ++pi) {
            const auto& op = mw.patches[pi];
            std::string plabel = "[" + op.mod_id + "] #" + std::to_string(pi) + " (" + op.entry + ")";
            std::string src;
            if (!load_base_source(op.entry, src)) {
                rep.warnings.push_back(plabel + " 缺少底包源码，已跳过");
                continue;
            }
            std::string find_norm = normalize_newlines(op.find_str);
            std::string val_norm = normalize_newlines(op.value_str);

            // Check compat alias mappings if original Find doesn't match
            if ((op.type == 0 || op.type == 1) && !find_norm.empty() && src.find(find_norm) == std::string::npos) {
                auto ait = compat.find_aliases.find(op.entry);
                if (ait != compat.find_aliases.end()) {
                    for (const auto& al : ait->second) {
                        if (al.first == find_norm && src.find(al.second) != std::string::npos) {
                            find_norm = al.second;
                            break;
                        }
                    }
                }
            }

            bool matched = false;
            if (op.type == 0) {
                matched = replace_all_str(src, find_norm, val_norm);
                if (!matched && !find_norm.empty()) {
                    std::string f2 = strip_unknown_enum_refs(find_norm);
                    if (f2 != find_norm) matched = replace_all_str(src, f2, val_norm);
                    if (!matched) matched = replace_trimmed_single_line(src, f2, val_norm, true);
                }
            } else if (op.type == 1) {
                matched = replace_first_str(src, find_norm, val_norm);
                if (!matched && !find_norm.empty()) {
                    std::string f2 = strip_unknown_enum_refs(find_norm);
                    if (f2 != find_norm) matched = replace_first_str(src, f2, val_norm);
                    if (!matched) matched = replace_trimmed_single_line(src, f2, val_norm, false);
                }
            } else if (op.type == 2 || op.type == 3) {
                if (!op.function_name.empty()) {
                    std::string inserted;
                    if (try_insert_in_function(src, op.function_name, op.type, val_norm, inserted)) {
                        src = std::move(inserted);
                        matched = true;
                    }
                } else {
                    src = (op.type == 2) ? (val_norm + "\n" + src) : (src + "\n" + val_norm);
                    matched = true;
                }
            }
            if (!matched) {
                std::string detail = op.function_name.empty()
                    ? find_norm.substr(0, std::min<size_t>(60, find_norm.size()))
                    : ("function " + op.function_name);
                for (char& ch : detail) if (ch == '\n' || ch == '\r') ch = ' ';
                if (op.on_miss == 2) {
                    rep.errors.push_back(plabel + " 必需锚点未命中 (OnMiss=Error): " + detail);
                    std::fclose(out_fp); remove_file_path(tmp_wad);
                    return finish();
                }
                if (op.on_miss != 0) {
                    rep.warnings.push_back(plabel + " 锚点未命中: " + detail);
                }
                continue;
            }
            touch_entry(op.entry, src);
            rep.patches_applied++;
        }
    }

    // Index the final source, including functions introduced by codepatches.
    for (const auto& entry : entry_order)
        if (entry.compare(0, 17, "gml_GlobalScript_") == 0)
            index_global_declarations(modified_sources.at(entry), assets);

    // 8. Compile all modified/new GML entries to GMVM17 bytecode!
    std::vector<CompiledBlob> compiled_blobs;
    compiled_blobs.reserve(entry_order.size());
    for (const auto& entry : entry_order) {
        CompileOptions copts;
        copts.entry_name = entry;
        copts.is_global_script = (entry.compare(0, 17, "gml_GlobalScript_") == 0);
        if (entry.compare(0, 11, "gml_Script_") == 0) {
            copts.is_function_body = true;
            copts.function_name = entry.substr(11);
        }
        CompiledBlob blob;
        std::string cerr;
        if (!compile_gml_to_vm17(modified_sources[entry], copts, assets, blob, cerr)) {
            rep.errors.push_back("Compile failed for " + entry + ": " + cerr);
            std::fclose(out_fp); remove_file_path(tmp_wad);
            return finish();
        }
        // Intern all referenced strings and code/var/func names
        intern_string(blob.root_name);
        for (const auto& ch : blob.children) intern_string(ch.name);
        for (auto& sr : blob.str_refs) {
            if (!string_replacements.empty()) {
                auto rit = string_replacements.find(sr.value);
                if (rit != string_replacements.end()) sr.value = rit->second;
            }
            intern_string(sr.value);
        }
        for (const auto& vr : blob.var_refs) intern_string(vr.name);
        for (const auto& fr : blob.func_refs) intern_string(fr.name);
        compiled_blobs.push_back(std::move(blob));
        rep.scripts_compiled++;
    }

    // 8b. Hard Linker Safety Gate: refuse to emit a patched WAD if ANY compiled bytecode
    //     references an unknown global FUNC (neither in base WAD FUNC nor newly defined gml_Script_*).
    //     This makes "Error on load: Unable to find function ..." impossible on-device!
    {
        std::unordered_set<std::string> valid_funcs = base_func_names;
#ifdef VST_PC_PREFIX
        // A desktop runner also exports built-ins unused by the base game.
        valid_funcs.insert(assets.builtin_funcs.begin(), assets.builtin_funcs.end());
#endif
        for (const auto& bl : compiled_blobs) {
            if (bl.root_name.compare(0, 11, "gml_Script_") == 0) valid_funcs.insert(bl.root_name);
            for (const auto& ch : bl.children) valid_funcs.insert(ch.name);
        }
        // Standard GMVM17 runtime intrinsics that may not have appeared in untouched base FUNC
        for (const char* intr : {"@@This@@", "@@Other@@", "@@Global@@", "@@NewGMLArray@@",
                                 "@@NewGMLObject@@", "@@try_hook@@", "@@try_unhook@@",
                                 "@@finish_catch@@", "@@finish_finally@@", "@@throw@@", "method"}) {
            valid_funcs.insert(intr);
        }
        for (const auto& bl : compiled_blobs) {
            for (const auto& fr : bl.func_refs) {
                if (!valid_funcs.count(fr.name)) {
                    rep.errors.push_back("Linker safety gate: unresolved function '" + fr.name +
                                         "' referenced by " + bl.root_name);
                    std::fclose(out_fp); remove_file_path(tmp_wad);
                    return finish();
                }
            }
        }
    }

    // 9. Assign CODE indices, SCPT additions, and OBJT event bindings
    struct NewCodeBinding {
        uint32_t code_idx = 0;
        size_t blob_idx = 0;
        uint32_t byte_offset = 0;
        uint16_t locals = 0;
        uint16_t args = 0;
        bool is_root = true;
        std::string name;
    };
    std::vector<NewCodeBinding> new_bindings;
    bool scpt_modified = false;
    bool glob_modified = false;
    bool objt_modified = false;
    std::vector<uint32_t> glob_ids;
    if (glob_buf.size() >= 4) {
        uint32_t gcnt = r32(glob_buf.data());
        glob_ids.reserve(gcnt + 16);
        for (uint32_t i = 0; i < gcnt && 4 + (i + 1) * 4 <= glob_buf.size(); ++i) {
            glob_ids.push_back(r32(glob_buf.data() + 4 + i * 4));
        }
    }
    struct PendingObjEvent {
        uint32_t obj_idx = 0;
        uint32_t ev_type = 0;
        uint32_t ev_sub = 0;
        uint32_t code_idx = 0;
    };
    std::vector<PendingObjEvent> pending_obj_events;

    auto allocate_or_replace_code = [&](const std::string& name, bool is_script_entry) -> uint32_t {
        auto it = code_name_to_idx.find(name);
        if (it != code_name_to_idx.end()) {
            code_entries[it->second].replaced = true;
            return it->second;
        }
        uint32_t idx = (uint32_t)code_entries.size();
        OrigCodeEntry ne;
        ne.name = name;
        ne.replaced = true;
        code_entries.push_back(std::move(ne));
        code_name_to_idx[name] = idx;

        if (is_script_entry) {
            OrigScptEntry se;
            se.name = name;
            se.code_id = idx;
            scpt_entries.push_back(std::move(se));
            scpt_modified = true;
            if (name.compare(0, 17, "gml_GlobalScript_") == 0) {
                glob_ids.push_back(idx);
                glob_modified = true;
            }
        } else {
            std::string obj_nm; uint32_t et = 0, es = 0;
            if (parse_event_entry_name(name, obj_nm, et, es)) {
                auto oit = assets.objects.find(obj_nm);
                if (oit != assets.objects.end()) {
                    pending_obj_events.push_back({oit->second, et, es, idx});
                    objt_modified = true;
                }
            }
        }
        return idx;
    };

    for (size_t bi = 0; bi < compiled_blobs.size(); ++bi) {
        const auto& bl = compiled_blobs[bi];
        bool is_scpt = (bl.root_name.compare(0, 17, "gml_GlobalScript_") == 0 ||
                        bl.root_name.compare(0, 11, "gml_Script_") == 0);
        uint32_t root_cid = allocate_or_replace_code(bl.root_name, is_scpt);
        new_bindings.push_back({root_cid, bi, 0, bl.root_locals, bl.root_args, true, bl.root_name});
        for (const auto& ch : bl.children) {
            uint32_t ch_cid = allocate_or_replace_code(ch.name, true);
            new_bindings.push_back({ch_cid, bi, ch.byte_offset, ch.locals_count, ch.args_count, false, ch.name});
        }
    }

    // 10. Append rebuilt chunks at EOF of tmp_wad, marking superseded original chunks as 'HELP' (silent no-op)!
    //     First align append cursor to 16 bytes AND extend the last original chunk's header size by `pad`
    //     so GameMaker's sequential FORM chunk walker lands directly on our first appended chunk's 4CC!
    uint64_t append_cursor = orig_file_size;
    {
        uint64_t pad = (16 - (append_cursor % 16)) % 16;
        if (pad > 0) {
            uint8_t zeros[16]{};
            vst_fseek64(out_fp, (int64_t)append_cursor, SEEK_SET);
            std::fwrite(zeros, 1, (size_t)pad, out_fp);
            append_cursor += pad;
            if (!last_chunk.id.empty()) {
                uint32_t new_last_sz = last_chunk.size + (uint32_t)pad;
                uint8_t lsz[4] = {
                    (uint8_t)(new_last_sz & 0xFF),
                    (uint8_t)((new_last_sz >> 8) & 0xFF),
                    (uint8_t)((new_last_sz >> 16) & 0xFF),
                    (uint8_t)((new_last_sz >> 24) & 0xFF)
                };
                vst_fseek64(out_fp, (int64_t)(last_chunk.header_off + 4), SEEK_SET);
                std::fwrite(lsz, 1, 4, out_fp);
            }
        }
    }

    // Helper: write a chunk at append_cursor, marking original chunk 4CC as 'HELP'
    auto mark_chunk_help = [&](const std::string& cid) {
        auto it = chunks.find(cid);
        if (it == chunks.end()) return;
        vst_fseek64(out_fp, (int64_t)it->second.header_off, SEEK_SET);
        std::fwrite("HELP", 1, 4, out_fp);
    };

    auto append_chunk = [&](const char cid[4], const std::vector<uint8_t>& payload) -> uint32_t {
        std::vector<uint8_t> aligned = payload;
        pad_align(aligned, 4);
        uint32_t data_off = (uint32_t)(append_cursor + 8);
        vst_fseek64(out_fp, (int64_t)append_cursor, SEEK_SET);
        std::fwrite(cid, 1, 4, out_fp);
        uint8_t szb[4] = {
            (uint8_t)(aligned.size() & 0xFF),
            (uint8_t)((aligned.size() >> 8) & 0xFF),
            (uint8_t)((aligned.size() >> 16) & 0xFF),
            (uint8_t)((aligned.size() >> 24) & 0xFF)
        };
        std::fwrite(szb, 1, 4, out_fp);
        if (!aligned.empty()) std::fwrite(aligned.data(), 1, aligned.size(), out_fp);
        append_cursor += 8ULL + aligned.size();
        return data_off;
    };

    // 10a. Append STRG first at EOF! That immediately gives final absolute file offsets for ALL new strings
    //      and any excel StringReplacer overrides!
    {
        uint32_t total_strg = orig_strg_cnt + (uint32_t)added_strings.size();
        std::vector<uint8_t> new_strg;
        new_strg.reserve(4 + total_strg * 4 + added_strings.size() * 32 + string_replacements.size() * 32);
        w32(new_strg, total_strg);
        size_t table_pos = new_strg.size();
        for (uint32_t i = 0; i < total_strg; ++i) w32(new_strg, i < orig_strg_cnt ? strg_offs[i] : 0u);
        uint32_t strg_base_abs = (uint32_t)(append_cursor + 8);
        strg_offs.resize(total_strg);
        for (size_t k = 0; k < added_strings.size(); ++k) {
            pad_align(new_strg, 4);
            uint32_t entry_abs = strg_base_abs + (uint32_t)new_strg.size();
            strg_offs[orig_strg_cnt + k] = entry_abs;
            patch32(new_strg, table_pos + (orig_strg_cnt + k) * 4, entry_abs);
            const std::string& sv = added_strings[k];
            w32(new_strg, (uint32_t)sv.size());
            new_strg.insert(new_strg.end(), sv.begin(), sv.end());
            new_strg.push_back(0);
        }
        if (!string_replacements.empty()) {
            for (uint32_t i = 0; i < orig_strg_cnt; ++i) {
                std::string orig_val = read_str_from_strg_buf(strg_buf, strg_data_off, strg_offs[i] + 4);
                auto rit = string_replacements.find(orig_val);
                if (rit == string_replacements.end()) continue;
                pad_align(new_strg, 4);
                uint32_t entry_abs = strg_base_abs + (uint32_t)new_strg.size();
                strg_offs[i] = entry_abs;
                patch32(new_strg, table_pos + i * 4, entry_abs);
                const std::string& rv = rit->second;
                w32(new_strg, (uint32_t)rv.size());
                new_strg.insert(new_strg.end(), rv.begin(), rv.end());
                new_strg.push_back(0);
            }
        }
        mark_chunk_help("STRG");
        append_chunk("STRG", new_strg);
    }

    auto str_ptr_for = [&](const std::string& s) -> uint32_t {
        uint32_t idx = str_to_idx.at(s);
        return strg_offs[idx] + 4;
    };

    // 10b. If new audios were added -> append SOND first (canonical order), then AUDO
    if (!new_audios.empty()) {
        // SOND: keep original SOND pointers pointing to untouched records, append 40-byte records for new sounds
        uint32_t total_sond = orig_sond_cnt + (uint32_t)new_audios.size();
        std::vector<uint8_t> new_sond;
        w32(new_sond, total_sond);
        size_t stbl = new_sond.size();
        for (uint32_t i = 0; i < orig_sond_cnt; ++i) w32(new_sond, r32(sond_buf.data() + 4 + i * 4));
        for (size_t k = 0; k < new_audios.size(); ++k) w32(new_sond, 0u);
        uint32_t sond_base_abs = (uint32_t)(append_cursor + 8);
        for (size_t k = 0; k < new_audios.size(); ++k) {
            uint32_t rec_abs = sond_base_abs + (uint32_t)new_sond.size();
            patch32(new_sond, stbl + (orig_sond_cnt + k) * 4, rec_abs);
            const auto& na = new_audios[k];
            w32(new_sond, str_ptr_for(na.name));
            w32(new_sond, na.ext == ".wav" ? 0x65u : 0x66u); // Regular | (IsEmbedded for WAV, IsCompressed for OGG)
            w32(new_sond, 0u);                               // type ptr (NULL in GM 2024.14)
            w32(new_sond, str_ptr_for(na.filename));
            w32(new_sond, 0u);          // effects
            w32(new_sond, 0x3F800000u); // volume = 1.0f
            w32(new_sond, 0u);          // pitch = 0.0f (default in GM 2024.14)
            w32(new_sond, 0u);          // audio_group = 0 (default)
            w32(new_sond, na.audo_index);
            w32(new_sond, estimate_audio_length_f32_bits(na.ext, na.data)); // duration in seconds (float)
        }
        mark_chunk_help("SOND");
        append_chunk("SOND", new_sond);

        // AUDO: keep original 633 pointers pointing to untouched blobs, append new audio blobs at end
        uint32_t total_audo = (uint32_t)(orig_audo_offs.size() + new_audios.size());
        std::vector<uint8_t> new_audo;
        w32(new_audo, total_audo);
        size_t tbl_off = new_audo.size();
        for (uint32_t i = 0; i < total_audo; ++i) w32(new_audo, i < orig_audo_offs.size() ? orig_audo_offs[i] : 0u);
        uint32_t audo_base_abs = (uint32_t)(append_cursor + 8);
        for (size_t k = 0; k < new_audios.size(); ++k) {
            pad_align(new_audo, 4);
            uint32_t abs_p = audo_base_abs + (uint32_t)new_audo.size();
            patch32(new_audo, tbl_off + (orig_audo_offs.size() + k) * 4, abs_p);
            w32(new_audo, (uint32_t)new_audios[k].data.size());
            new_audo.insert(new_audo.end(), new_audios[k].data.begin(), new_audios[k].data.end());
        }
        mark_chunk_help("AUDO");
        append_chunk("AUDO", new_audo);
    }

    // 10c. If new/replaced sprites were added -> append TXTR (pointers to untouched 110MB pages + new PNGs), TPAG, SPRT
    if (!new_sprites.empty()) {
        // Count total new frames
        uint32_t add_frames = 0;
        for (const auto& ns : new_sprites) add_frames += (uint32_t)ns.png_frames.size();

        // TXTR: keep 120 original 28-byte TXTR records untouched, append new 28-byte records + PNG blobs
        uint32_t total_txtr = (uint32_t)orig_txtr_offs.size() + add_frames;
        std::vector<uint8_t> new_txtr;
        w32(new_txtr, total_txtr);
        size_t ttbl = new_txtr.size();
        for (uint32_t off : orig_txtr_offs) w32(new_txtr, off);
        for (uint32_t k = 0; k < add_frames; ++k) w32(new_txtr, 0u);
        uint32_t txtr_base_abs = (uint32_t)(append_cursor + 8);

        std::vector<size_t> png_ptr_patches;
        uint32_t fk = 0;
        for (const auto& ns : new_sprites) {
            for (size_t f = 0; f < ns.png_frames.size(); ++f) {
                uint32_t rec_abs = txtr_base_abs + (uint32_t)new_txtr.size();
                patch32(new_txtr, ttbl + (orig_txtr_offs.size() + fk) * 4, rec_abs);
                w32(new_txtr, 1u); // scaled
                w32(new_txtr, 0u); // generatedMips
                w32(new_txtr, (uint32_t)ns.png_frames[f].size());
                w32(new_txtr, ns.width);
                w32(new_txtr, ns.height);
                w32(new_txtr, 0u); // indexInGroup
                png_ptr_patches.push_back(new_txtr.size());
                w32(new_txtr, 0u); // png blob abs ptr
                fk++;
            }
        }
        fk = 0;
        for (const auto& ns : new_sprites) {
            for (size_t f = 0; f < ns.png_frames.size(); ++f) {
                pad_align(new_txtr, 16);
                uint32_t blob_abs = txtr_base_abs + (uint32_t)new_txtr.size();
                patch32(new_txtr, png_ptr_patches[fk++], blob_abs);
                new_txtr.insert(new_txtr.end(), ns.png_frames[f].begin(), ns.png_frames[f].end());
            }
        }
        mark_chunk_help("TXTR");
        append_chunk("TXTR", new_txtr);

        // TPAG: keep original pointers + append 22-byte TPAG records
        uint32_t total_tpag = orig_tpag_cnt + add_frames;
        std::vector<uint8_t> new_tpag;
        w32(new_tpag, total_tpag);
        size_t ptbl = new_tpag.size();
        for (uint32_t i = 0; i < orig_tpag_cnt; ++i) w32(new_tpag, r32(tpag_buf.data() + 4 + i * 4));
        for (uint32_t k = 0; k < add_frames; ++k) w32(new_tpag, 0u);
        uint32_t tpag_base_abs = (uint32_t)(append_cursor + 8);
        std::vector<uint32_t> new_tpag_abs(add_frames);
        fk = 0;
        for (const auto& ns : new_sprites) {
            for (size_t f = 0; f < ns.png_frames.size(); ++f) {
                uint32_t rec_abs = tpag_base_abs + (uint32_t)new_tpag.size();
                patch32(new_tpag, ptbl + (orig_tpag_cnt + fk) * 4, rec_abs);
                new_tpag_abs[fk] = rec_abs;
                w16(new_tpag, 0); w16(new_tpag, 0);
                w16(new_tpag, (uint16_t)ns.width); w16(new_tpag, (uint16_t)ns.height);
                w16(new_tpag, 0); w16(new_tpag, 0);
                w16(new_tpag, (uint16_t)ns.width); w16(new_tpag, (uint16_t)ns.height);
                w16(new_tpag, (uint16_t)ns.width); w16(new_tpag, (uint16_t)ns.height);
                w16(new_tpag, (uint16_t)ns.txtr_indices[f]);
                fk++;
            }
        }
        mark_chunk_help("TPAG");
        append_chunk("TPAG", new_tpag);

        // SPRT: update replaced sprites in-place (frame TPAG pointers) or append new SPRT records
        uint32_t added_sprts = 0;
        for (const auto& ns : new_sprites) if (ns.existing_sprt_idx < 0) added_sprts++;
        uint32_t total_sprt = orig_sprt_cnt + added_sprts;
        std::vector<uint8_t> new_sprt;
        w32(new_sprt, total_sprt);
        size_t sptbl = new_sprt.size();
        for (uint32_t i = 0; i < orig_sprt_cnt; ++i) w32(new_sprt, r32(sprt_buf.data() + 4 + i * 4));
        for (uint32_t k = 0; k < added_sprts; ++k) w32(new_sprt, 0u);
        uint32_t sprt_base_abs = (uint32_t)(append_cursor + 8);
        fk = 0;
        uint32_t ak = 0;
        for (const auto& ns : new_sprites) {
            uint32_t rec_abs = sprt_base_abs + (uint32_t)new_sprt.size();
            if (ns.existing_sprt_idx >= 0) {
                patch32(new_sprt, sptbl + (size_t)ns.existing_sprt_idx * 4, rec_abs);
            } else {
                patch32(new_sprt, sptbl + (orig_sprt_cnt + ak) * 4, rec_abs);
                ak++;
            }
            // Preserve original origin/bboxMode/playbackSpeed when replacing an existing sprite
            uint32_t bbox_mode = 0, sep_masks = 0, origin_x = 0, origin_y = 0;
            uint32_t pb_speed = 0x41F00000u, pb_type = 0;
            if (ns.existing_sprt_idx >= 0 && (uint32_t)ns.existing_sprt_idx < orig_sprt_cnt) {
                uint32_t old_abs = r32(sprt_buf.data() + 4 + (size_t)ns.existing_sprt_idx * 4);
                uint32_t old_rel = old_abs - chunks["SPRT"].data_off;
                if (old_rel + 80 <= sprt_buf.size()) {
                    bbox_mode = r32(sprt_buf.data() + old_rel + 40);
                    sep_masks = r32(sprt_buf.data() + old_rel + 44);
                    origin_x  = r32(sprt_buf.data() + old_rel + 48);
                    origin_y  = r32(sprt_buf.data() + old_rel + 52);
                    if (r32(sprt_buf.data() + old_rel + 56) == 0xFFFFFFFFu) {
                        pb_speed = r32(sprt_buf.data() + old_rel + 68);
                        pb_type  = r32(sprt_buf.data() + old_rel + 72);
                    }
                }
            }
            // Minimal valid GM2024 SPRT record (GMS2 type=0 normal bitmap sprite)
            w32(new_sprt, str_ptr_for(ns.name));
            w32(new_sprt, ns.width);
            w32(new_sprt, ns.height);
            w32(new_sprt, 0); w32(new_sprt, ns.width > 0 ? ns.width - 1 : 0);
            w32(new_sprt, ns.height > 0 ? ns.height - 1 : 0); w32(new_sprt, 0);
            w32(new_sprt, 0); w32(new_sprt, 0); w32(new_sprt, 0); // transparent, smooth, preload
            w32(new_sprt, bbox_mode); w32(new_sprt, sep_masks);
            w32(new_sprt, origin_x); w32(new_sprt, origin_y);
            w32(new_sprt, 0xFFFFFFFFu);         // GMS2 marker (-1)
            w32(new_sprt, 3u);                  // specialVersion = 3
            w32(new_sprt, 0u);                  // spriteType = Normal (0)
            w32(new_sprt, pb_speed);            // playbackSpeed
            w32(new_sprt, pb_type);             // playbackSpeedType
            w32(new_sprt, 0u);                  // sequenceOffset = 0
            w32(new_sprt, 0u);                  // nineSliceOffset = 0
            w32(new_sprt, (uint32_t)ns.png_frames.size());
            for (size_t f = 0; f < ns.png_frames.size(); ++f) {
                w32(new_sprt, new_tpag_abs[fk++]);
            }
            w32(new_sprt, 0u); // collision masks count = 0
        }
        mark_chunk_help("SPRT");
        append_chunk("SPRT", new_sprt);
    }

    // 10b2. PC external-media-tail new sounds (SOND only; AUDO appended by pc_assets.py)
    if (!ext_audios.empty() && new_audios.empty()) {
        uint32_t total_sond = orig_sond_cnt + (uint32_t)ext_audios.size();
        std::vector<uint8_t> new_sond;
        w32(new_sond, total_sond);
        size_t stbl = new_sond.size();
        for (uint32_t i = 0; i < orig_sond_cnt; ++i) w32(new_sond, r32(sond_buf.data() + 4 + i * 4));
        for (size_t k = 0; k < ext_audios.size(); ++k) w32(new_sond, 0u);
        uint32_t sond_base_abs = (uint32_t)(append_cursor + 8);
        for (size_t k = 0; k < ext_audios.size(); ++k) {
            uint32_t rec_abs = sond_base_abs + (uint32_t)new_sond.size();
            patch32(new_sond, stbl + (orig_sond_cnt + k) * 4, rec_abs);
            const auto& ea = ext_audios[k];
            w32(new_sond, str_ptr_for(ea.name));
            w32(new_sond, ea.ext == ".wav" ? 0x65u : 0x66u);
            w32(new_sond, 0u);
            w32(new_sond, str_ptr_for(ea.filename));
            w32(new_sond, 0u);
            w32(new_sond, 0x3F800000u);
            w32(new_sond, 0u);
            w32(new_sond, 0u);
            w32(new_sond, ea.audo_index);
            w32(new_sond, float_bits(ea.duration_sec));
        }
        mark_chunk_help("SOND");
        append_chunk("SOND", new_sond);
    }

    // 10c2. PC external-media-tail TPAG + FONT + SPRT/BGND (for fonts_meta.json & sprites_meta.json)
    std::vector<uint32_t> extra_tpag_abs;
    if (!extra_tpags.empty() && new_sprites.empty()) {
        uint32_t total_tpag = orig_tpag_cnt + (uint32_t)extra_tpags.size();
        std::vector<uint8_t> new_tpag;
        w32(new_tpag, total_tpag);
        size_t ptbl = new_tpag.size();
        for (uint32_t i = 0; i < orig_tpag_cnt; ++i) w32(new_tpag, r32(tpag_buf.data() + 4 + i * 4));
        for (size_t k = 0; k < extra_tpags.size(); ++k) w32(new_tpag, 0u);
        uint32_t tpag_base_abs = (uint32_t)(append_cursor + 8);
        extra_tpag_abs.resize(extra_tpags.size());
        for (size_t k = 0; k < extra_tpags.size(); ++k) {
            uint32_t rec_abs = tpag_base_abs + (uint32_t)new_tpag.size();
            patch32(new_tpag, ptbl + (orig_tpag_cnt + k) * 4, rec_abs);
            extra_tpag_abs[k] = rec_abs;
            const auto& tp = extra_tpags[k];
            w16(new_tpag, tp.sx); w16(new_tpag, tp.sy);
            w16(new_tpag, tp.sw); w16(new_tpag, tp.sh);
            w16(new_tpag, tp.tx); w16(new_tpag, tp.ty);
            w16(new_tpag, tp.tw); w16(new_tpag, tp.th);
            w16(new_tpag, tp.bw); w16(new_tpag, tp.bh);
            w16(new_tpag, tp.sheet);
        }
        mark_chunk_help("TPAG");
        append_chunk("TPAG", new_tpag);
    }

    if (!ext_sprites.empty() && new_sprites.empty()) {
        // SPRT updates/additions
        bool has_sprt = false, has_bgnd = false;
        for (const auto& sm : ext_sprites) {
            if (sm.is_background) has_bgnd = true;
            else has_sprt = true;
        }
        if (has_sprt) {
            uint32_t total_sprt = orig_sprt_cnt + added_ext_sprt_cnt;
            std::vector<uint8_t> new_sprt;
            w32(new_sprt, total_sprt);
            size_t sptbl = new_sprt.size();
            for (uint32_t i = 0; i < orig_sprt_cnt; ++i) w32(new_sprt, r32(sprt_buf.data() + 4 + i * 4));
            for (uint32_t k = 0; k < added_ext_sprt_cnt; ++k) w32(new_sprt, 0u);
            uint32_t sprt_base_abs = (uint32_t)(append_cursor + 8);
            for (const auto& sm : ext_sprites) {
                if (sm.is_background) continue;
                uint32_t rec_abs = sprt_base_abs + (uint32_t)new_sprt.size();
                patch32(new_sprt, sptbl + (size_t)sm.asset_index * 4, rec_abs);
                uint32_t bbox_mode = 0, sep_masks = 0, origin_x = 0, origin_y = 0;
                uint32_t pb_speed = 0x41F00000u, pb_type = 0;
                std::vector<uint32_t> frame_tpags;
                if (sm.existing_idx >= 0 && (uint32_t)sm.existing_idx < orig_sprt_cnt) {
                    uint32_t old_abs = r32(sprt_buf.data() + 4 + (size_t)sm.existing_idx * 4);
                    uint32_t old_rel = old_abs - chunks["SPRT"].data_off;
                    if (old_rel + 80 <= sprt_buf.size()) {
                        bbox_mode = r32(sprt_buf.data() + old_rel + 40);
                        sep_masks = r32(sprt_buf.data() + old_rel + 44);
                        origin_x  = r32(sprt_buf.data() + old_rel + 48);
                        origin_y  = r32(sprt_buf.data() + old_rel + 52);
                        uint32_t foff = old_rel + 56;
                        if (r32(sprt_buf.data() + foff) == 0xFFFFFFFFu) {
                            uint32_t ver = r32(sprt_buf.data() + old_rel + 60);
                            pb_speed = r32(sprt_buf.data() + old_rel + 68);
                            pb_type  = r32(sprt_buf.data() + old_rel + 72);
                            foff = old_rel + 76 + (ver - 1) * 4;
                        }
                        if (foff + 4 <= sprt_buf.size()) {
                            uint32_t old_fcnt = r32(sprt_buf.data() + foff);
                            for (uint32_t fi = 0; fi < old_fcnt && foff + 4 + (fi + 1) * 4 <= sprt_buf.size(); ++fi) {
                                frame_tpags.push_back(r32(sprt_buf.data() + foff + 4 + fi * 4));
                            }
                        }
                    }
                }
                uint32_t sw = sm.frames[0].bw, sh = sm.frames[0].bh;
                for (const auto& fr : sm.frames) {
                    if (fr.frame < 0) continue;
                    while (frame_tpags.size() <= (size_t)fr.frame) {
                        frame_tpags.push_back(extra_tpag_abs[fr.tpag_slot]);
                    }
                    frame_tpags[(size_t)fr.frame] = extra_tpag_abs[fr.tpag_slot];
                }
                w32(new_sprt, str_ptr_for(sm.name));
                w32(new_sprt, sw); w32(new_sprt, sh);
                w32(new_sprt, 0); w32(new_sprt, sw > 0 ? sw - 1 : 0);
                w32(new_sprt, sh > 0 ? sh - 1 : 0); w32(new_sprt, 0);
                w32(new_sprt, 0); w32(new_sprt, 0); w32(new_sprt, 0);
                w32(new_sprt, bbox_mode); w32(new_sprt, sep_masks);
                w32(new_sprt, origin_x); w32(new_sprt, origin_y);
                w32(new_sprt, 0xFFFFFFFFu);
                w32(new_sprt, 3u);
                w32(new_sprt, 0u);
                w32(new_sprt, pb_speed);
                w32(new_sprt, pb_type);
                w32(new_sprt, 0u);
                w32(new_sprt, 0u);
                w32(new_sprt, (uint32_t)frame_tpags.size());
                for (uint32_t tp_abs : frame_tpags) w32(new_sprt, tp_abs);
                w32(new_sprt, 0u);
            }
            mark_chunk_help("SPRT");
            append_chunk("SPRT", new_sprt);
        }
        if (has_bgnd && chunks.count("BGND")) {
            uint32_t total_bgnd = orig_bgnd_cnt + added_ext_bgnd_cnt;
            std::vector<uint8_t> new_bgnd;
            w32(new_bgnd, total_bgnd);
            size_t btbl = new_bgnd.size();
            for (uint32_t i = 0; i < orig_bgnd_cnt; ++i) w32(new_bgnd, r32(bgnd_buf.data() + 4 + i * 4));
            for (uint32_t k = 0; k < added_ext_bgnd_cnt; ++k) w32(new_bgnd, 0u);
            uint32_t bgnd_base_abs = (uint32_t)(append_cursor + 8);
            for (const auto& sm : ext_sprites) {
                if (!sm.is_background) continue;
                uint32_t rec_abs = bgnd_base_abs + (uint32_t)new_bgnd.size();
                patch32(new_bgnd, btbl + (size_t)sm.asset_index * 4, rec_abs);
                uint32_t tp_abs = extra_tpag_abs[sm.frames[0].tpag_slot];
                w32(new_bgnd, str_ptr_for(sm.name));
                w32(new_bgnd, 0u); w32(new_bgnd, 0u); w32(new_bgnd, 0u);
                w32(new_bgnd, tp_abs);
                // GM2 tileset footer defaults (version=2, tile attrs=0)
                w32(new_bgnd, 2u); w32(new_bgnd, 0u); w32(new_bgnd, 0u); w32(new_bgnd, 0u);
                w32(new_bgnd, 0u); w32(new_bgnd, 0u); w32(new_bgnd, 0u); w32(new_bgnd, 0u);
                w32(new_bgnd, 0u); w32(new_bgnd, 0u); w32(new_bgnd, 0u); w32(new_bgnd, 0u);
            }
            mark_chunk_help("BGND");
            append_chunk("BGND", new_bgnd);
        }
    }

    // 10c3. FONT updates/additions (VSML FontReplacer)
    if (!new_fonts.empty() && chunks.count("FONT")) {
        uint32_t total_font = orig_font_cnt + added_font_cnt;
        std::vector<uint8_t> new_font;
        w32(new_font, total_font);
        size_t ftbl = new_font.size();
        for (uint32_t i = 0; i < orig_font_cnt; ++i) w32(new_font, r32(font_buf.data() + 4 + i * 4));
        for (uint32_t k = 0; k < added_font_cnt; ++k) w32(new_font, 0u);
        uint32_t font_base_abs = (uint32_t)(append_cursor + 8);
        for (const auto& nf : new_fonts) {
            pad_align(new_font, 4);
            uint32_t rec_abs = font_base_abs + (uint32_t)new_font.size();
            patch32(new_font, ftbl + (size_t)nf.font_index * 4, rec_abs);
            uint32_t asc_off = 0, asc = 0, sdf = 0, line_h = 0;
            if (nf.existing_idx >= 0 && (uint32_t)nf.existing_idx < orig_font_cnt) {
                uint32_t old_abs = r32(font_buf.data() + 4 + (size_t)nf.existing_idx * 4);
                uint32_t old_rel = old_abs - chunks["FONT"].data_off;
                if (old_rel + 56 <= font_buf.size()) {
                    asc_off = r32(font_buf.data() + old_rel + 40);
                    asc     = r32(font_buf.data() + old_rel + 44);
                    sdf     = r32(font_buf.data() + old_rel + 48);
                    line_h  = r32(font_buf.data() + old_rel + 52);
                }
            }
            w32(new_font, str_ptr_for(nf.name));
            w32(new_font, str_ptr_for(nf.display_name));
            w32(new_font, float_bits(0.0f - nf.em_size)); // negated float per GMS2.3+
            w32(new_font, nf.bold ? 1u : 0u);
            w32(new_font, nf.italic ? 1u : 0u);
            w16(new_font, nf.range_start);
            new_font.push_back(nf.charset);
            new_font.push_back(nf.antialiasing);
            w32(new_font, nf.range_end);
            w32(new_font, extra_tpag_abs[nf.tpag_slot]);
            w32(new_font, float_bits(nf.scale_x));
            w32(new_font, float_bits(nf.scale_y));
            w32(new_font, asc_off);
            w32(new_font, asc);
            w32(new_font, sdf);
            w32(new_font, line_h);
            uint32_t gcnt = (uint32_t)nf.glyphs.size();
            w32(new_font, gcnt);
            uint32_t gtable_end_abs = font_base_abs + (uint32_t)new_font.size() + gcnt * 4;
            for (uint32_t gi = 0; gi < gcnt; ++gi) {
                w32(new_font, gtable_end_abs + gi * 18);
            }
            for (const auto& g : nf.glyphs) {
                w16(new_font, g.ch);
                w16(new_font, g.sx);
                w16(new_font, g.sy);
                w16(new_font, g.sw);
                w16(new_font, g.sh);
                w16(new_font, (uint16_t)g.shift);
                w16(new_font, (uint16_t)g.offset);
                w16(new_font, 0u); // UnknownAlwaysZero (GM 2024.11+)
                w16(new_font, 0u); // Kerning count = 0
            }
            pad_align(new_font, 4); // GM 2024.14+
        }
        mark_chunk_help("FONT");
        append_chunk("FONT", new_font);
    }

    // 10c4. SHDR updates/additions (VSML ShaderReplacer)
    if (!new_shaders.empty() && chunks.count("SHDR")) {
        uint32_t total_shdr = orig_shdr_cnt + added_shdr_cnt;
        std::vector<uint8_t> new_shdr;
        w32(new_shdr, total_shdr);
        size_t shtbl = new_shdr.size();
        for (uint32_t i = 0; i < orig_shdr_cnt; ++i) w32(new_shdr, r32(shdr_buf.data() + 4 + i * 4));
        for (uint32_t k = 0; k < added_shdr_cnt; ++k) w32(new_shdr, 0u);
        uint32_t shdr_base_abs = (uint32_t)(append_cursor + 8);
        for (const auto& sh : new_shaders) {
            pad_align(new_shdr, 4);
            uint32_t rec_abs = shdr_base_abs + (uint32_t)new_shdr.size();
            patch32(new_shdr, shtbl + (size_t)sh.shdr_index * 4, rec_abs);
            w32(new_shdr, str_ptr_for(sh.name));
            w32(new_shdr, sh.type | 0x80000000u);
            w32(new_shdr, str_ptr_for(sh.glsl_es_vert));
            w32(new_shdr, str_ptr_for(sh.glsl_es_frag));
            w32(new_shdr, str_ptr_for(sh.glsl_vert));
            w32(new_shdr, str_ptr_for(sh.glsl_frag));
            w32(new_shdr, str_ptr_for(sh.hlsl9_vert));
            w32(new_shdr, str_ptr_for(sh.hlsl9_frag));
            size_t hlsl11_v_pos = new_shdr.size(); w32(new_shdr, 0u);
            size_t hlsl11_p_pos = new_shdr.size(); w32(new_shdr, 0u);
            w32(new_shdr, (uint32_t)sh.attrs.size());
            for (const auto& attr : sh.attrs) w32(new_shdr, str_ptr_for(attr));
            w32(new_shdr, 2u); // Version = 2 (GM 2024)
            size_t pssl_v_pos = new_shdr.size(); w32(new_shdr, 0u); w32(new_shdr, (uint32_t)sh.pssl_vert.size());
            size_t pssl_p_pos = new_shdr.size(); w32(new_shdr, 0u); w32(new_shdr, (uint32_t)sh.pssl_pix.size());
            size_t vita_v_pos = new_shdr.size(); w32(new_shdr, 0u); w32(new_shdr, (uint32_t)sh.vita_vert.size());
            size_t vita_p_pos = new_shdr.size(); w32(new_shdr, 0u); w32(new_shdr, (uint32_t)sh.vita_pix.size());
            size_t ps3_v_pos  = new_shdr.size(); w32(new_shdr, 0u); w32(new_shdr, (uint32_t)sh.ps3_vert.size());
            size_t ps3_p_pos  = new_shdr.size(); w32(new_shdr, 0u); w32(new_shdr, (uint32_t)sh.ps3_pix.size());
            auto write_blob = [&](const std::vector<uint8_t>& data, size_t ptr_pos, size_t align) {
                if (data.empty()) return;
                while (((shdr_base_abs + new_shdr.size()) & (align - 1)) != 0) new_shdr.push_back(0);
                patch32(new_shdr, ptr_pos, shdr_base_abs + (uint32_t)new_shdr.size());
                new_shdr.insert(new_shdr.end(), data.begin(), data.end());
            };
            write_blob(sh.hlsl11_vert, hlsl11_v_pos, 8);
            write_blob(sh.hlsl11_pix,  hlsl11_p_pos, 8);
            write_blob(sh.pssl_vert,   pssl_v_pos,   8);
            write_blob(sh.pssl_pix,    pssl_p_pos,   8);
            write_blob(sh.vita_vert,   vita_v_pos,   8);
            write_blob(sh.vita_pix,    vita_p_pos,   8);
            write_blob(sh.ps3_vert,    ps3_v_pos,    16);
            write_blob(sh.ps3_pix,     ps3_p_pos,    16);
        }
        mark_chunk_help("SHDR");
        append_chunk("SHDR", new_shdr);
    }

    // 10d. If SCPT or GLOB modified -> append SCPT / GLOB
    if (scpt_modified) {
        std::vector<uint8_t> new_scpt;
        uint32_t scnt = (uint32_t)scpt_entries.size();
        w32(new_scpt, scnt);
        uint32_t scpt_base_abs = (uint32_t)(append_cursor + 8);
        uint32_t recs_start = 4 + scnt * 4;
        for (uint32_t i = 0; i < scnt; ++i) w32(new_scpt, scpt_base_abs + recs_start + i * 8);
        for (const auto& se : scpt_entries) {
            w32(new_scpt, se.name_ptr ? se.name_ptr : str_ptr_for(se.name));
            w32(new_scpt, se.code_id);
        }
        mark_chunk_help("SCPT");
        append_chunk("SCPT", new_scpt);
    }
    if (glob_modified) {
        std::vector<uint8_t> new_glob;
        w32(new_glob, (uint32_t)glob_ids.size());
        for (uint32_t gid : glob_ids) w32(new_glob, gid);
        mark_chunk_help("GLOB");
        append_chunk("GLOB", new_glob);
    }

    // 10e. If OBJT modified (new objects from objects/*.json / auto-create, or new events bound) -> append OBJT
    if ((objt_modified && !pending_obj_events.empty()) || !new_objects.empty()) {
        uint32_t ocnt = r32(objt_buf.data());
        std::vector<uint32_t> ooffs(ocnt);
        for (uint32_t i = 0; i < ocnt; ++i) ooffs[i] = r32(objt_buf.data() + 4 + i * 4);

        // Group pending events by obj_idx
        std::map<uint32_t, std::vector<PendingObjEvent>> by_obj;
        for (const auto& pe : pending_obj_events) by_obj[pe.obj_idx].push_back(pe);

        uint32_t total_objt = ocnt + (uint32_t)new_objects.size();
        std::vector<uint8_t> new_objt;
        w32(new_objt, total_objt);
        size_t otbl = new_objt.size();
        for (uint32_t i = 0; i < ocnt; ++i) w32(new_objt, ooffs[i]);
        for (size_t k = 0; k < new_objects.size(); ++k) w32(new_objt, 0u);
        uint32_t objt_base_abs = (uint32_t)(append_cursor + 8);
        uint32_t orig_objt_data_off = chunks["OBJT"].data_off;

        auto emit_action_and_sub = [&](const PendingObjEvent& pe) -> uint32_t {
            uint32_t act_abs = objt_base_abs + (uint32_t)new_objt.size();
            w32(new_objt, 1u);   // libId
            w32(new_objt, 603u); // id (Execute Code)
            w32(new_objt, 7u);   // kind (Code)
            w32(new_objt, 0u);   // useRelative
            w32(new_objt, 0u);   // isQuestion
            w32(new_objt, 0u);   // useApplyTo
            w32(new_objt, 2u);   // exeType (Code)
            w32(new_objt, 0u);   // actionName ptr (null)
            w32(new_objt, pe.code_idx); // codeId
            w32(new_objt, 0u);   // argCount
            w32(new_objt, 0xFFFFFFFFu); // who (-1 = self)
            w32(new_objt, 0u);   // relative
            w32(new_objt, 0u);   // isNot
            w32(new_objt, 0u);   // unknownAlwaysZero
            uint32_t sub_abs = objt_base_abs + (uint32_t)new_objt.size();
            w32(new_objt, pe.ev_sub);
            w32(new_objt, 1u); // action count
            w32(new_objt, act_abs);
            return sub_abs;
        };

        // 1) Existing objects with newly bound events
        for (const auto& kv : by_obj) {
            uint32_t oidx = kv.first;
            if (oidx >= ocnt) continue;
            uint32_t orig_rec_abs = ooffs[oidx];
            uint32_t orig_rel = orig_rec_abs - orig_objt_data_off;
            uint32_t ev_tbl_rel = 0;
            for (uint32_t off_try = 60; off_try <= 120 && orig_rel + off_try + 64 <= objt_buf.size(); off_try += 4) {
                uint32_t v = r32(objt_buf.data() + orig_rel + off_try);
                if (v == 15) {
                    uint32_t p0 = r32(objt_buf.data() + orig_rel + off_try + 4);
                    if (p0 > orig_rec_abs && p0 < orig_rec_abs + 4096) {
                        ev_tbl_rel = off_try;
                        break;
                    }
                }
            }
            if (ev_tbl_rel == 0) continue;

            uint32_t new_rec_abs = objt_base_abs + (uint32_t)new_objt.size();
            patch32(new_objt, otbl + oidx * 4, new_rec_abs);
            size_t hdr_len = ev_tbl_rel + 4 + 15 * 4;
            size_t new_hdr_start = new_objt.size();
            new_objt.insert(new_objt.end(), objt_buf.data() + orig_rel, objt_buf.data() + orig_rel + hdr_len);

            std::map<uint32_t, std::vector<PendingObjEvent>> by_et;
            for (const auto& pe : kv.second) by_et[pe.ev_type].push_back(pe);
            for (const auto& etkv : by_et) {
                uint32_t et = etkv.first;
                if (et >= 15) continue;
                uint32_t old_list_abs = r32(objt_buf.data() + orig_rel + ev_tbl_rel + 4 + et * 4);
                uint32_t old_list_rel = old_list_abs - orig_objt_data_off;
                uint32_t old_ecnt = r32(objt_buf.data() + old_list_rel);
                std::vector<uint32_t> sub_ptrs(old_ecnt);
                for (uint32_t s = 0; s < old_ecnt; ++s) {
                    sub_ptrs[s] = r32(objt_buf.data() + old_list_rel + 4 + s * 4);
                }
                for (const auto& pe : etkv.second) {
                    sub_ptrs.push_back(emit_action_and_sub(pe));
                }
                uint32_t new_list_abs = objt_base_abs + (uint32_t)new_objt.size();
                w32(new_objt, (uint32_t)sub_ptrs.size());
                for (uint32_t sp_abs : sub_ptrs) w32(new_objt, sp_abs);
                patch32(new_objt, new_hdr_start + ev_tbl_rel + 4 + et * 4, new_list_abs);
            }
        }

        // 2) Brand-new objects (from objects/*.json or auto-created for codes/gml_Object_*)
        for (const auto& od : new_objects) {
            uint32_t new_rec_abs = objt_base_abs + (uint32_t)new_objt.size();
            patch32(new_objt, otbl + od.obj_index * 4, new_rec_abs);
            int32_t parent_id = -100;
            if (!od.parent.empty()) {
                auto pit = assets.objects.find(od.parent);
                if (pit != assets.objects.end()) parent_id = (int32_t)pit->second;
            }
            // Exact 84-byte GM2024 UndertaleGameObject header
            w32(new_objt, str_ptr_for(od.name));
            w32(new_objt, 0xFFFFFFFFu); // sprite = -1
            w32(new_objt, 1u);          // visible = true
            w32(new_objt, 1u);          // managed = true (GM 2022.5+)
            w32(new_objt, 0u);          // solid = false
            w32(new_objt, 0u);          // depth = 0
            w32(new_objt, 0u);          // persistent = false
            w32(new_objt, (uint32_t)parent_id);
            w32(new_objt, 0xFFFFFFFFu); // textureMaskId = -1
            w32(new_objt, 0u);          // usesPhysics
            w32(new_objt, 0u);          // isSensor
            w32(new_objt, 1u);          // collisionShape = Box (1)
            w32(new_objt, float_bits(0.5f));  // density
            w32(new_objt, float_bits(0.1f));  // restitution
            w32(new_objt, 0u);          // group
            w32(new_objt, float_bits(0.1f));  // linearDamping
            w32(new_objt, float_bits(0.1f));  // angularDamping
            w32(new_objt, 0u);          // physicsVertices count = 0
            w32(new_objt, float_bits(0.2f));  // friction
            w32(new_objt, od.awake ? 1u : 0u);
            w32(new_objt, 0u);          // kinematic = false
            // 15 event lists
            w32(new_objt, 15u);
            size_t ev_ptrs_pos = new_objt.size();
            for (int et = 0; et < 15; ++et) w32(new_objt, 0u);

            std::map<uint32_t, std::vector<PendingObjEvent>> by_et;
            auto oit = by_obj.find(od.obj_index);
            if (oit != by_obj.end()) {
                for (const auto& pe : oit->second) by_et[pe.ev_type].push_back(pe);
            }
            for (uint32_t et = 0; et < 15; ++et) {
                std::vector<uint32_t> sub_ptrs;
                auto etit = by_et.find(et);
                if (etit != by_et.end()) {
                    for (const auto& pe : etit->second) {
                        sub_ptrs.push_back(emit_action_and_sub(pe));
                    }
                }
                uint32_t list_abs = objt_base_abs + (uint32_t)new_objt.size();
                w32(new_objt, (uint32_t)sub_ptrs.size());
                for (uint32_t sp_abs : sub_ptrs) w32(new_objt, sp_abs);
                patch32(new_objt, ev_ptrs_pos + et * 4, list_abs);
            }
        }

        mark_chunk_help("OBJT");
        append_chunk("OBJT", new_objt);
    }

    // 10f. Patch string indices inside compiled blobs, lay out CODE chunk, and build VARI/FUNC chains!
    uint32_t total_code = (uint32_t)code_entries.size();
    std::vector<uint8_t> new_code;
    // Pointer table: 4 + total_code*4, Entries: total_code*20, then compiled bytecode blobs!
    uint32_t code_base_abs = (uint32_t)(append_cursor + 8);
    uint32_t entries_start_rel = 4 + total_code * 4;
    uint32_t blobs_start_rel = entries_start_rel + total_code * 20;
    while (blobs_start_rel % 4 != 0) blobs_start_rel++;

    // Pre-compute each compiled blob's exact absolute file offset
    std::vector<uint32_t> blob_abs_addrs(compiled_blobs.size());
    uint32_t cur_blob_rel = blobs_start_rel;
    for (size_t bi = 0; bi < compiled_blobs.size(); ++bi) {
        blob_abs_addrs[bi] = code_base_abs + cur_blob_rel;
        uint32_t blen = (uint32_t)compiled_blobs[bi].bytecode.size();
        cur_blob_rel += blen;
        while (cur_blob_rel % 4 != 0) cur_blob_rel++;
    }

    // Patch STRG indices into compiled bytecode blobs & collect VARI/FUNC occurrence addresses!
    struct VarKey {
        std::string name;
        int32_t inst;
        bool operator<(const VarKey& o) const {
            if (name != o.name) return name < o.name;
            return inst < o.inst;
        }
    };
    struct VarOcc {
        size_t blob_idx;
        uint32_t instr_rel;
        uint32_t abs_addr;
        uint8_t top5;
    };
    std::map<VarKey, std::vector<VarOcc>> new_var_occs;

    struct FuncOcc {
        size_t blob_idx;
        uint32_t op_rel;
        uint32_t abs_addr;
        uint8_t top5;
    };
    std::map<std::string, std::vector<FuncOcc>> new_func_occs;

    for (size_t bi = 0; bi < compiled_blobs.size(); ++bi) {
        auto& bl = compiled_blobs[bi];
        for (const auto& sr : bl.str_refs) {
            uint32_t sidx = str_to_idx.at(sr.value);
            patch32(bl.bytecode, sr.operand_byte_offset, sidx);
        }
        for (const auto& vr : bl.var_refs) {
            uint32_t abs_a = blob_abs_addrs[bi] + vr.instr_byte_offset;
            new_var_occs[{vr.name, vr.instance_type}].push_back({bi, vr.instr_byte_offset, abs_a, vr.ref_type_top5});
        }
        for (const auto& fr : bl.func_refs) {
            uint32_t abs_a = blob_abs_addrs[bi] + fr.operand_byte_offset;
            new_func_occs[fr.name].push_back({bi, fr.operand_byte_offset, abs_a, fr.top5});
        }
    }

    // Build linked lists inside our newly compiled bytecode blobs (all deltas < 2MB -> ZERO 27-bit overflow!)
    std::vector<OrigVariEntry> appended_varis;
    for (auto& kv : new_var_occs) {
        auto& occs = kv.second;
        std::sort(occs.begin(), occs.end(), [](const VarOcc& a, const VarOcc& b) { return a.abs_addr < b.abs_addr; });
        const std::string& vname = kv.first.name;
        int32_t vinst = kv.first.inst;
        uint32_t vid = 0;
        if (vinst == -6) {
            vid = 0xFFFFFFFAu; // built-in variable sentinel
        } else {
            auto kit = known_var_ids.find(vname + "#" + std::to_string(vinst));
            if (kit != known_var_ids.end()) {
                vid = kit->second;
            } else if (vinst != -7 && known_var_ids.count(vname + "#ANY")) {
                vid = known_var_ids[vname + "#ANY"];
            } else {
                vid = next_var_id++;
                known_var_ids[vname + "#" + std::to_string(vinst)] = vid;
                if (vinst != -7) known_var_ids[vname + "#ANY"] = vid;
            }
        }
        for (size_t i = 0; i < occs.size(); ++i) {
            uint32_t low27 = (i + 1 < occs.size())
                ? ((occs[i + 1].abs_addr - occs[i].abs_addr) & 0x07FFFFFFu)
                : (vid & 0x07FFFFFFu);
            uint32_t word1 = ((uint32_t)(occs[i].top5 & 0x1Fu) << 27) | low27;
            patch32(compiled_blobs[occs[i].blob_idx].bytecode, occs[i].instr_rel + 4, word1);
        }
        OrigVariEntry ve;
        ve.name_ptr = str_ptr_for(vname);
        ve.name = vname;
        ve.inst = vinst;
        ve.var_id = vid;
        ve.occ = (uint32_t)occs.size();
        ve.first_addr = occs[0].abs_addr;
        appended_varis.push_back(std::move(ve));
    }

    std::vector<OrigFuncEntry> appended_funcs;
    for (auto& kv : new_func_occs) {
        auto& occs = kv.second;
        std::sort(occs.begin(), occs.end(), [](const FuncOcc& a, const FuncOcc& b) { return a.abs_addr < b.abs_addr; });
        const std::string& fname = kv.first;
        uint32_t name_strg_idx = str_to_idx.at(fname);
        for (size_t i = 0; i < occs.size(); ++i) {
            uint32_t low27 = (i + 1 < occs.size())
                ? ((occs[i + 1].abs_addr - occs[i].abs_addr) & 0x07FFFFFFu)
                : (name_strg_idx & 0x07FFFFFFu);
            uint32_t word1 = ((uint32_t)(occs[i].top5 & 0x1Fu) << 27) | low27;
            patch32(compiled_blobs[occs[i].blob_idx].bytecode, occs[i].op_rel, word1);
        }
        OrigFuncEntry fe;
        fe.name_ptr = str_ptr_for(fname);
        fe.name = fname;
        fe.occ = (uint32_t)occs.size();
        fe.first_addr = occs[0].abs_addr;
        appended_funcs.push_back(std::move(fe));
    }

    // Update code_entries metadata for all newly compiled bindings
    for (const auto& b : new_bindings) {
        OrigCodeEntry& ce = code_entries[b.code_idx];
        ce.name_ptr = str_ptr_for(b.name);
        ce.bc_len = (uint32_t)compiled_blobs[b.blob_idx].bytecode.size();
        ce.locals_args = (uint32_t)(b.locals & 0xFFFFu) |
                         ((uint32_t)(b.args & 0x7FFFu) << 16) |
                         (b.is_root ? 0x80000000u : 0u);
        ce.blob_abs = blob_abs_addrs[b.blob_idx];
        ce.offset = b.byte_offset;
        if (b.locals > vari_max_locals) vari_max_locals = b.locals;
    }

    // Serialize CODE chunk
    new_code.reserve(cur_blob_rel);
    w32(new_code, total_code);
    for (uint32_t i = 0; i < total_code; ++i) w32(new_code, code_base_abs + entries_start_rel + i * 20);
    for (uint32_t i = 0; i < total_code; ++i) {
        const auto& ce = code_entries[i];
        uint32_t entry_abs = code_base_abs + entries_start_rel + i * 20;
        const int64_t displacement = int64_t(ce.blob_abs) - (int64_t(entry_abs) + 12);
        if (displacement < INT32_MIN || displacement > INT32_MAX) {
            std::fclose(out_fp); remove_file_path(tmp_wad);
            rep.errors.push_back("CODE offset out of range");
            return finish();
        }
        int32_t rel_off = (int32_t)displacement;
        w32(new_code, ce.name_ptr ? ce.name_ptr : str_ptr_for(ce.name));
        w32(new_code, ce.bc_len);
        w32(new_code, ce.locals_args);
        w32(new_code, (uint32_t)rel_off);
        w32(new_code, ce.offset);
    }
    pad_align(new_code, 4);
    for (const auto& bl : compiled_blobs) {
        new_code.insert(new_code.end(), bl.bytecode.begin(), bl.bytecode.end());
        pad_align(new_code, 4);
    }
    mark_chunk_help("CODE");
    append_chunk("CODE", new_code);

    // 10g. Serialize VARI chunk (original entries untouched + appended new entries!)
    {
        std::vector<uint8_t> new_vari;
        new_vari.reserve(12 + (orig_varis.size() + appended_varis.size()) * 20);
        w32(new_vari, next_var_id);
        w32(new_vari, next_var_id);
        w32(new_vari, vari_max_locals);
        for (const auto& v : orig_varis) {
            w32(new_vari, v.name_ptr);
            w32(new_vari, (uint32_t)v.inst);
            w32(new_vari, v.var_id);
            w32(new_vari, v.occ);
            w32(new_vari, v.first_addr);
        }
        for (const auto& v : appended_varis) {
            w32(new_vari, v.name_ptr);
            w32(new_vari, (uint32_t)v.inst);
            w32(new_vari, v.var_id);
            w32(new_vari, v.occ);
            w32(new_vari, v.first_addr);
        }
        mark_chunk_help("VARI");
        append_chunk("VARI", new_vari);
    }

    // 10h. Serialize FUNC chunk (original entries untouched + appended new entries + trailing locals count 0)
    {
        std::vector<uint8_t> new_func;
        uint32_t total_funcs = (uint32_t)(orig_funcs.size() + appended_funcs.size());
        new_func.reserve(8 + total_funcs * 12);
        w32(new_func, total_funcs);
        for (const auto& f : orig_funcs) {
            w32(new_func, f.name_ptr);
            w32(new_func, f.occ);
            w32(new_func, f.first_addr);
        }
        for (const auto& f : appended_funcs) {
            w32(new_func, f.name_ptr);
            w32(new_func, f.occ);
            w32(new_func, f.first_addr);
        }
        if (!orig_func_tail.empty()) {
            new_func.insert(new_func.end(), orig_func_tail.begin(), orig_func_tail.end());
        }
        mark_chunk_help("FUNC");
        append_chunk("FUNC", new_func);
    }

    // 11. Update FORM total size at byte 4, flush, close, and atomically rename!
    {
        uint32_t form_payload_size = (uint32_t)(append_cursor - 8);
        uint8_t fsz[4] = {
            (uint8_t)(form_payload_size & 0xFF),
            (uint8_t)((form_payload_size >> 8) & 0xFF),
            (uint8_t)((form_payload_size >> 16) & 0xFF),
            (uint8_t)((form_payload_size >> 24) & 0xFF)
        };
        bool complete = append_cursor >= 8 && append_cursor - 8 <= UINT32_MAX &&
            !std::ferror(out_fp) && vst_fseek64(out_fp, 4, SEEK_SET) == 0 &&
            std::fwrite(fsz, 1, 4, out_fp) == 4 && std::fflush(out_fp) == 0 &&
            vst_fseek64(out_fp, 0, SEEK_END) == 0 && vst_ftell64(out_fp) == (int64_t)append_cursor;
        if (std::fclose(out_fp) != 0) complete = false;
        if (!complete) {
            remove_file_path(tmp_wad);
            rep.errors.push_back("Incomplete WAD write");
            return finish();
        }
    }

    if (!replace_file_path(tmp_wad, req.out_wad_path)) {
        remove_file_path(tmp_wad);
        rep.errors.push_back("Atomic rename failed -> " + req.out_wad_path);
        return finish();
    }

    // Compute active hash for metadata tracking
    std::string hseed = rep.base_sha256;
    for (const auto& mid : rep.applied_mod_ids) hseed += "|" + mid;
    rep.active_hash = sha256_string(hseed);
    rep.ok = true;
    rep.modded_code = true;
    return finish();
}

} // namespace vstmod
