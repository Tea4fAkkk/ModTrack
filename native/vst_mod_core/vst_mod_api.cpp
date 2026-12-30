#include "vst_mod_api.hpp"
#include "vst_form_patcher.hpp"
#include "vst_zip_json.hpp"

#include <cstdlib>
#include <set>
#include <atomic>
#include <mutex>
#include <sys/stat.h>
#include <cstring>

using namespace vstmod;

static char* dup_cstr(const std::string& s) {
    char* p = (char*)std::malloc(s.size() + 1);
    if (!p) return nullptr;
    std::memcpy(p, s.data(), s.size());
    p[s.size()] = '\0';
    return p;
}

static std::string report_to_json(const ModBuildReport& r) {
    JsonValue obj;
    obj.type = JsonValue::Type::Object;
    auto set_b = [&](const char* k, bool v) { JsonValue j; j.type = JsonValue::Type::Bool; j.bval = v; obj.oval[k] = std::move(j); };
    auto set_n = [&](const char* k, double v) { JsonValue j; j.type = JsonValue::Type::Number; j.nval = v; obj.oval[k] = std::move(j); };
    auto set_s = [&](const char* k, const std::string& v) { JsonValue j; j.type = JsonValue::Type::String; j.sval = v; obj.oval[k] = std::move(j); };
    auto set_arr = [&](const char* k, const std::vector<std::string>& vec) {
        JsonValue j; j.type = JsonValue::Type::Array;
        for (const auto& s : vec) { JsonValue e; e.type = JsonValue::Type::String; e.sval = s; j.aval.push_back(std::move(e)); }
        obj.oval[k] = std::move(j);
    };
    set_b("ok", r.ok);
    set_b("modded_code", r.modded_code);
    set_n("mods_applied", r.mods_applied);
    set_n("scripts_compiled", r.scripts_compiled);
    set_n("patches_applied", r.patches_applied);
    set_n("sounds_added", r.sounds_added);
    set_n("sprites_added", r.sprites_added);
    set_n("elapsed_ms", (double)r.elapsed_ms);
    set_s("base_sha256", r.base_sha256);
    set_s("active_hash", r.active_hash);
    set_s("output_path", r.output_path);
    set_arr("applied_mod_ids", r.applied_mod_ids);
    set_arr("warnings", r.warnings);
    set_arr("errors", r.errors);
    return json_stringify(obj);
}

// Function-local construction is required on iOS (called from +load).
struct KernelState {
    std::string root, live, key;
    int build = 0;
    bool prepared = false;
    std::atomic<bool> usable{false};
};
static KernelState& kernel() { static KernelState state; return state; }

static bool ordinary(const std::string& path) {
#ifndef _WIN32
    struct stat st{};
    if (lstat(path.c_str(), &st) == 0) return S_ISREG(st.st_mode) || S_ISDIR(st.st_mode);
#endif
    return true;
}

// Bind the exact extracted tree to the app-private installation, even if
// shared Documents survives uninstall. Never accept a pre-populated directory.
static std::string tree_digest(const std::string& dir) {
    if (!ordinary(dir) || !dir_exists_path(dir)) return {};
    std::vector<std::string> pending{""};
    std::string records;
    unsigned count = 0;
    uint64_t bytes = 0;
    while (!pending.empty()) {
        auto prefix = pending.back(); pending.pop_back();
        for (const auto& name : list_dir_entries(dir + "/" + prefix)) {
            std::string rel = prefix + name, path = dir + "/" + rel;
            if (++count > 8192 || rel.size() > 1024 || !ordinary(path)) return {};
            if (dir_exists_path(path)) { pending.push_back(rel + "/"); continue; }
            struct stat st{};
            if (stat(path.c_str(), &st) || (bytes += st.st_size) > 260ULL * 1024 * 1024) return {};
            auto digest = sha256_file_full(path);
            if (digest.empty()) return {};
            records += std::to_string(rel.size()) + ":" + rel + digest;
        }
    }
    return records.empty() ? "" : sha256_string(records);
}
static bool sealed(const std::string& dir, const char* suffix = "") {
    auto& state = kernel();
    std::string stamp;
    return read_file_text(state.root + "/active/hotfix.sha256" + suffix, stamp, 64)
        && stamp.size() == 64 && tree_digest(dir) == stamp;
}
static bool seal_stage(const std::string& stage) {
    if (!kernel().build) return true;
    auto digest = tree_digest(stage);
    return digest.size() == 64 && write_file_bytes_atomic(kernel().root + "/active/hotfix.sha256.next", digest.data(), digest.size());
}
static void disable_patch() {
    auto& state = kernel();
    state.usable.store(false);
    remove_file_path(state.root + "/active/hotfix.sha256");
    remove_file_path(state.root + "/active/hotfix.sha256.next");
}

extern "C" int vst_mod_prepare_runtime(const char* root, const char* location,
        const char* fingerprint, int build, const char* wad_name) try {
    if (!root || !*root || !location || !*location || !fingerprint || !*fingerprint ||
        build <= 0 || !wad_name || (strcmp(wad_name,"game.ios") && strcmp(wad_name,"game.droid"))) return 0;
    static std::mutex lock;
    std::lock_guard<std::mutex> guard(lock);
    auto& state = kernel();
    const std::string key = std::to_string(build) + ":" + fingerprint + ":abi3";
    if (state.prepared) return state.key == key && state.root == root;
    state.root = root;
    state.key = key;
    state.build = build;
    std::string active = state.root + "/active/", fp = active + "kernel.fp", prior;
    std::string base = std::string(location) + "/Hotfix/" + std::to_string(build);
    if (!ordinary(state.root) || !ordinary(state.root + "/active") || !ensure_dir_recursive(active) ||
        !ordinary(location) || !ordinary(std::string(location)+"/Hotfix") || !ordinary(base) ||
        !ensure_dir_recursive(base)) return 0;
    state.live = base + "/current";
    if (!ordinary(state.live) || !ordinary(state.live+".staging") || !ordinary(state.live+".previous")) return 0;
    bool same = read_file_text(fp, prior, 2048) && prior == key;
    const bool present = dir_exists_path(state.live);
    bool valid = false;
    if (same && present && !file_exists_path(active + "publishing")) {
        std::string raw, err; JsonValue meta;
        valid = read_file_text(state.live + "/hotfix_meta.json", raw, 2097152)
            && parse_json(raw, meta, err) && meta.i64("base_build") == build
            && (!meta.flag("contains_code") || file_exists_path(active + wad_name))
            && sealed(state.live);
    }
    if (!same || (present && !valid) || (!present && file_exists_path(active+"hotfix.sha256"))
        || file_exists_path(active + "publishing")) {
        // Fail closed even on missing/invalid fingerprint or interrupted publication.
        disable_patch();
        for (const auto& name : {std::string(wad_name),std::string("boot_pending"),std::string("publishing")}) {
            if (file_exists_path(active + name) && !remove_file_path(active + name)) return 0;
        }
        if (!write_file_bytes_atomic(fp,key.data(),key.size())) return 0;
    }
    state.usable.store(valid);
    state.prepared = true;
    return 1;
} catch (...) { return 0; }
extern "C" const char* vst_mod_hotfix_dir(void) {
    return kernel().prepared ? kernel().live.c_str() : "";
}
extern "C" int vst_mod_hotfix_ready(void) { return kernel().usable.load() ? 1 : 0; }

// The current directory and WAD stay live until the replacement has compiled.
// Both moves are within the same parent. Restore the old directory on a failed write.
static bool publish_hotfix(const std::string& dir, const std::string& wad = {},
                           bool clear = false, bool use_candidate = true) {
    const std::string prev = dir + ".previous", stage = dir + ".staging";
    auto& state = kernel();
    const auto active = state.root + "/active/";
    const bool had = dir_exists_path(dir);
    if (state.build && (dir != state.live || (!clear && !sealed(stage, ".next")))) return false;
    if (state.build && !write_file_bytes_atomic(active+"publishing","1",1)) return false;
    struct Recovery {
        std::string marker;
        bool committed = false;
        ~Recovery() { if (!committed && !marker.empty()) remove_file_path(marker); }
    } recovery{state.build ? active + "publishing" : ""};
    if (had && (!remove_dir_recursive(prev) || std::rename(dir.c_str(), prev.c_str()) != 0)) return false;
    if (!clear && std::rename(stage.c_str(), dir.c_str()) != 0) {
        if (had) std::rename(prev.c_str(), dir.c_str());
        return false;
    }
    const bool updated = wad.empty() || (use_candidate
        ? replace_file_path(wad + ".candidate", wad)
        : !file_exists_path(wad) || remove_file_path(wad));
    if (!updated) {
        if (!clear) std::rename(dir.c_str(), stage.c_str());
        if (had) std::rename(prev.c_str(), dir.c_str());
        return false;
    }
    recovery.committed = true;
    if (state.build) {
        if (clear) disable_patch();
        else {
            if (!replace_file_path(active+"hotfix.sha256.next",active+"hotfix.sha256")) return false;
            state.usable.store(true);
        }
        remove_file_path(active+"publishing");
    }
    remove_dir_recursive(prev);
    return true;
}

extern "C" {

char* vst_mod_build_json(const char* request_json) try {
    ModBuildReport rep;
    if (!request_json) {
        rep.errors.push_back("Null request JSON");
        return dup_cstr(report_to_json(rep));
    }
    JsonValue jreq;
    std::string jerr;
    if (!parse_json(request_json, jreq, jerr) || !jreq.is_object()) {
        rep.errors.push_back("Bad request JSON: " + jerr);
        return dup_cstr(report_to_json(rep));
    }
    PatchBuildRequest req;
    req.base_wad_path = jreq.str("base_wad_path");
    req.base_wad_zip_member = jreq.str("base_wad_zip_member");
    req.src_index_zip_path = jreq.str("src_index_zip_path");
    req.src_index_apk_member = jreq.str("src_index_apk_member");
    req.compat_rules_json = jreq.str("compat_rules_json");
    req.hotfix_dir = jreq.str("hotfix_dir");
    req.out_wad_path = jreq.str("out_wad_path");
    req.work_dir = jreq.str("work_dir");
    if (const JsonValue* dirs = jreq.get("enabled_mod_dirs"); dirs && dirs->is_array()) {
        for (const auto& d : dirs->aval) {
            if (d.is_string() && !d.sval.empty()) req.enabled_mod_dirs.push_back(d.sval);
        }
    }
    const bool clearing = jreq.flag("clear_hotfix");
    if (kernel().build && !clearing && !req.hotfix_dir.empty() &&
        (req.hotfix_dir != kernel().live || (jreq.flag("install_hotfix")
            ? !sealed(req.hotfix_dir+".staging", ".next") : (!vst_mod_hotfix_ready() || !sealed(req.hotfix_dir))))) {
        rep.errors.push_back("Hotfix contents changed; reinstall the patch");
        return dup_cstr(report_to_json(rep));
    }
    if (jreq.flag("install_hotfix") || clearing) {
        const std::string dir = req.hotfix_dir, wad = req.out_wad_path;
        req.hotfix_dir = clearing ? "" : dir + ".staging";
        req.out_wad_path += ".candidate";
        std::string data, err;
        JsonValue meta;
        const bool ready = clearing || (read_file_text(req.hotfix_dir + "/hotfix_meta.json", data)
            && parse_json(data, meta, err) && meta.is_object() && !meta.str("id").empty()
            && meta.flag("contains_code") == mod_dir_requires_bytecode_patch(req.hotfix_dir));
        if (dir.empty() || wad.empty() || !ready) {
            rep.errors.push_back("Missing or invalid staged hotfix");
        } else {
            rep = build_patched_wad(req);
            if (rep.ok && ((meta.flag("contains_code") && (!rep.modded_code || rep.scripts_compiled == 0))
                    || !publish_hotfix(dir, wad, clearing, rep.modded_code))) {
                rep.ok = false;
                rep.errors.push_back("Cannot publish hotfix change");
            }
            if (!rep.ok) {
                remove_file_path(req.out_wad_path);
                if (!clearing) remove_dir_recursive(req.hotfix_dir);
            }
        }
        req.out_wad_path = wad;
        rep.output_path = wad;
    } else {
        rep = build_patched_wad(req);
    }
    std::string out_json = report_to_json(rep);
    // Persist last_build.json beside out_wad_path so the in-game Mod Manager log viewer can display it anytime
    if (!req.out_wad_path.empty()) {
        size_t sl = req.out_wad_path.find_last_of("/\\");
        std::string log_path = (sl == std::string::npos) ? "last_build.json" : (req.out_wad_path.substr(0, sl + 1) + "last_build.json");
        write_file_bytes_atomic(log_path, out_json.data(), out_json.size());
    }
    return dup_cstr(out_json);
} catch (...) { return dup_cstr("{\"ok\":false,\"errors\":[\"Build failed\"]}"); }

char* vst_mod_unpack_zip_json(const char* zip_path, const char* dst_dir) try {
    JsonValue out;
    out.type = JsonValue::Type::Object;
    auto make_err = [&](const std::string& msg) -> char* {
        JsonValue b; b.type = JsonValue::Type::Bool; b.bval = false; out.oval["ok"] = b;
        JsonValue e; e.type = JsonValue::Type::String; e.sval = msg; out.oval["err"] = e;
        return dup_cstr(json_stringify(out));
    };
    if (!zip_path || !dst_dir) return make_err("Null argument");

    StreamingZipReader zr;
    std::string zerr;
    if (!zr.open(zip_path, zerr)) return make_err(zerr);
    if (!ensure_dir_recursive(dst_dir)) return make_err("Cannot create destination dir");

    int extracted = 0;
    for (const auto& e : zr.entries()) {
        if (e.name.empty() || e.name.back() == '/') continue;
        // Security: reject path traversal or absolute paths
        if (e.name.find("..") != std::string::npos || e.name[0] == '/' || e.name.find(':') != std::string::npos) {
            continue;
        }
        // Skip macOS junk
        if (e.name.find("__MACOSX/") != std::string::npos) continue;
        std::string full = std::string(dst_dir);
        if (!full.empty() && full.back() != '/' && full.back() != '\\') full.push_back('/');
        full += e.name;
        if (!zr.extract_to_file(e, full, zerr)) return make_err(zerr);
        extracted++;
    }

    bool is_code = mod_dir_requires_bytecode_patch(dst_dir);
    JsonValue ok; ok.type = JsonValue::Type::Bool; ok.bval = true; out.oval["ok"] = ok;
    JsonValue cnt; cnt.type = JsonValue::Type::Number; cnt.nval = (double)extracted; out.oval["files"] = cnt;
    JsonValue mt; mt.type = JsonValue::Type::String; mt.sval = is_code ? "code" : "resource"; out.oval["mod_type"] = mt;
    return dup_cstr(json_stringify(out));
} catch (...) { return dup_cstr("{\"ok\":false,\"err\":\"Unpack failed\"}"); }

char* vst_mod_install_hotfix_json(const char* zip_path,
                                  const char* expected_sha256,
                                  const char* hotfix_dir,
                                  const char* hotfix_id,
                                  int base_build,
                                  bool allow_code_hotfix) try {
    JsonValue out;
    out.type = JsonValue::Type::Object;
    auto make_err = [&](const std::string& msg) -> char* {
        JsonValue b; b.type = JsonValue::Type::Bool; b.bval = false; out.oval["ok"] = b;
        JsonValue e; e.type = JsonValue::Type::String; e.sval = msg; out.oval["err"] = e;
        return dup_cstr(json_stringify(out));
    };
    if (!zip_path || !hotfix_dir || !hotfix_id || hotfix_id[0] == '\0') return make_err("Invalid hotfix arguments");
    if (kernel().build && (base_build != kernel().build || kernel().live != hotfix_dir || !kernel().prepared))
        return make_err("Runtime build or directory mismatch");
    if (!file_exists_path(zip_path)) return make_err("Hotfix archive missing");

    std::string actual_sha = sha256_file_full(zip_path);
    if (actual_sha.empty()) return make_err("Cannot hash hotfix archive");
    if (!expected_sha256 || std::strlen(expected_sha256) != 64 || base_build <= 0 || !*hotfix_dir)
        return make_err("Missing hotfix checksum or target");
    {
        std::string exp_lo = to_lower_ascii(expected_sha256);
        if (actual_sha != exp_lo) {
            return make_err("SHA-256 mismatch (expected " + exp_lo.substr(0, 12) + ", got " + actual_sha.substr(0, 12) + ")");
        }
    }

    std::string stage_dir = std::string(hotfix_dir) + ".staging";
    if (!remove_dir_recursive(stage_dir) || !ensure_dir_recursive(stage_dir)) return make_err("Cannot create hotfix staging dir");

    StreamingZipReader zr;
    std::string zerr;
    if (!zr.open(zip_path, zerr)) {
        remove_dir_recursive(stage_dir);
        return make_err("Bad hotfix zip: " + zerr);
    }

    auto reject = [&](const std::string& msg) {
        remove_dir_recursive(stage_dir);
        return make_err(msg);
    };
    const auto* manifest = zr.find("hotfix.json");
    JsonValue info;
    std::string data;
    if (!manifest || manifest->uncomp_size > 2 * 1024 * 1024 || !zr.read_entry_str(*manifest, data, zerr) || !parse_json(data, info, zerr) ||
            !info.is_object() || info.str("id") != hotfix_id || info.i64("min_build") <= 0 ||
            base_build < info.i64("min_build") || base_build > info.i64("max_build"))
        return reject("Invalid hotfix manifest, ID or build range");

    // The package contract is deliberately strict at the native boundary.
    // GML performs the same compatibility check before download, while this
    // second check protects callers that invoke the native API directly.
    if (kernel().build && kernel().usable.load()) {
        std::string prev; JsonValue prior;
        if (!read_file_text(kernel().live+"/hotfix_meta.json", prev, 2097152) ||
            !parse_json(prev, prior, zerr) || info.i64("sequence") < prior.i64("sequence"))
            return reject("Invalid hotfix upgrade sequence");
    }
    if (kernel().build && (info.i64("base_build") != base_build ||
        info.i64("min_kernel_abi") > vst_mod_get_abi_version())) return reject("Incompatible hotfix kernel/build");
    if (const JsonValue* schema = info.get("schema")) {
        if (!schema->is_number() || schema->nval < 1.0 || schema->nval > 2.0)
            return reject("Unsupported hotfix schema");
    }
    if (const JsonValue* base = info.get("base_build")) {
        if (!base->is_number() || static_cast<int64_t>(base->nval) != base_build)
            return reject("Hotfix base build mismatch");
    }
    if (const JsonValue* target = info.get("target_version")) {
        if (!target->is_string() || target->sval.empty()) return reject("Invalid hotfix target version");
    }
    if (const JsonValue* seq = info.get("sequence")) {
        if (!seq->is_number() || seq->nval < 0.0) return reject("Invalid hotfix sequence");
    }
    if (const JsonValue* platforms = info.get("platforms")) {
#if defined(__ANDROID__) || defined(__APPLE__)
        bool supported = false;
        for (const auto& platform : platforms->aval) {
#ifdef __ANDROID__
            supported |= platform.sval == "android";
#else
            supported |= platform.sval == "ios";
#endif
        }
        if (!supported) return reject("Unsupported hotfix platform");
#endif
        if (!platforms->is_array() || platforms->aval.empty()) return reject("Invalid hotfix platform list");
        for (const auto& platform : platforms->aval) {
            if (!platform.is_string() || platform.sval.empty()) return reject("Invalid hotfix platform entry");
        }
    }

    std::set<std::string> expected{"hotfix.json"};
    bool needs_code = false;
    for (bool code : {true, false}) {
        const auto* files = info.get(code ? "codes" : "raws");
        if (!files || !files->is_array()) return reject("Invalid hotfix file list");
        for (const auto& file : files->aval) {
            const auto& name = file.sval;
            if (!file.is_string() || name.empty() || name.front() == '/' || name.back() == '/' ||
                name.find('\0') != std::string::npos || name.find("/./") != std::string::npos ||
                name.find("//") != std::string::npos || name.rfind("./", 0) == 0 ||
                name.find_first_of("\\:") != std::string::npos || name.find("..") != std::string::npos ||
                (code && (name.find('/') != std::string::npos || name.size() <= 4 ||
                          name.substr(name.size() - 4) != ".gml")) ||
                !expected.insert((code ? "codes/" : "raw/") + name).second)
                return reject("Bad or duplicate hotfix filename");
            if (code) needs_code = true;
        }
    }
    if (expected.size() == 1) return reject("Empty hotfix");
    // Resource class lists are metadata over the already validated raw payload.
    // Reject a class entry that is not present in raws so GML never points at an
    // unverified path.
    const JsonValue* raw_list = info.get("raws");
    for (const char* key : {"audios", "sprites", "fonts", "languages"}) {
        const JsonValue* resources = info.get(key);
        if (!resources) continue;
        if (!resources->is_array()) return reject(std::string("Invalid resource list: ") + key);
        for (const auto& resource : resources->aval) {
            if (!resource.is_string() || resource.sval.empty()) return reject(std::string("Invalid resource entry: ") + key);
            bool found = false;
            for (const auto& raw : raw_list->aval) if (raw.is_string() && raw.sval == resource.sval) { found = true; break; }
            if (!found) return reject(std::string("Resource missing from raws: ") + resource.sval);
        }
    }
    if (const JsonValue* declared_code = info.get("contains_code")) {
        if (!declared_code->is_bool() && !declared_code->is_number())
            return reject("Hotfix code flag mismatch");
        const bool declared = declared_code->is_bool() ? declared_code->bval : (declared_code->nval != 0.0);
        if (declared != needs_code) return reject("Hotfix code flag mismatch");
    }
    constexpr size_t kMaxHotfixEntries = 4096;
    constexpr uint64_t kMaxHotfixUncompressed = 256ULL * 1024ULL * 1024ULL;
    if (zr.entries().size() > kMaxHotfixEntries) return reject("Hotfix has too many files");
    uint64_t total_uncompressed = 0;
    for (const auto& e : zr.entries()) {
        total_uncompressed += e.uncomp_size;
        if (total_uncompressed > kMaxHotfixUncompressed) return reject("Hotfix exceeds size limit");
    }
    // iOS opens its WAD before GML starts. Code hotfixes therefore remain an
    // explicit platform opt-in so a malformed patch cannot crash before the
    // in-game rollback UI is available.
    if ((needs_code || mod_dir_requires_bytecode_patch(hotfix_dir)) && !allow_code_hotfix)
        return reject("Code hotfix disabled on this platform; ship a native update");
    int extracted = 0;
    for (const auto& e : zr.entries()) {
        if (e.name.empty() || e.name.back() == '/') continue;
        if (!expected.erase(e.name)) return reject("Unexpected hotfix file: " + e.name);
        if (!zr.extract_to_file(e, stage_dir + "/" + e.name, zerr)) return reject(zerr);
        extracted++;
    }
    zr.close();
    // Delta ZIPs list the complete target. Only reuse explicitly listed, hashed
    // files from the active patch, never overlay the old directory in place.
    std::string installed_sha = actual_sha;
    if (const auto* delta = info.get("delta")) {
        const auto* reuse = delta->get("reuse");
        JsonValue old;
        std::string old_text;
        installed_sha = delta->str("full_sha256");
        if ((kernel().build && !vst_mod_hotfix_ready()) || base_build < 1003021 || !info.flag("cumulative") || !delta->is_object() ||
            !reuse || !reuse->is_object() || reuse->oval.size() != expected.size() ||
            expected.empty() || expected.size() + static_cast<size_t>(extracted) > kMaxHotfixEntries ||
            installed_sha.size() != 64 || installed_sha.find_first_not_of("0123456789abcdef") != std::string::npos ||
            !read_file_text(std::string(hotfix_dir) + "/hotfix_meta.json", old_text, 2 * 1024 * 1024) ||
            !parse_json(old_text, old, zerr) || old.i64("base_build") != base_build ||
            old.str("sha256").size() != 64 || old.str("sha256") != delta->str("from_sha256") ||
            info.i64("sequence") <= old.i64("sequence"))
            return reject("Delta base mismatch; retry full package");
        for (const auto& file : expected) {
            const auto digest = reuse->str(file);
            std::vector<uint8_t> bytes;
            const std::string src = std::string(hotfix_dir) + "/" + file;
            if (file == "hotfix.json" || digest.size() != 64 ||
                !read_file_bytes(src, bytes, 8ULL * 1024 * 1024) ||
                (total_uncompressed += bytes.size()) > kMaxHotfixUncompressed ||
                !write_file_bytes_atomic(stage_dir + "/" + file, bytes.data(), bytes.size()) ||
                sha256_file_full(stage_dir + "/" + file) != digest)
                return reject("Delta file mismatch; retry full package");
            ++extracted;
        }
        expected.clear();
    }
    if (!expected.empty()) return reject("Incomplete hotfix");
    // A resource-only replacement must still retire any old code from the active WAD.
    const bool rebuild = needs_code || mod_dir_requires_bytecode_patch(hotfix_dir);
    JsonValue meta;
    meta.type = JsonValue::Type::Object;
    auto mset_s = [&](const char* k, const std::string& v) { JsonValue j; j.type = JsonValue::Type::String; j.sval = v; meta.oval[k] = std::move(j); };
    auto mset_n = [&](const char* k, double v) { JsonValue j; j.type = JsonValue::Type::Number; j.nval = v; meta.oval[k] = std::move(j); };
    auto mset_b = [&](const char* k, bool v) { JsonValue j; j.type = JsonValue::Type::Bool; j.bval = v; meta.oval[k] = std::move(j); };
    mset_s("id", hotfix_id);
    mset_s("sha256", installed_sha);
    mset_n("base_build", (double)base_build);
    mset_b("contains_code", needs_code);
    mset_b("needs_code_build", rebuild);
    if (const JsonValue* schema = info.get("schema")) mset_n("schema", schema->nval);
    if (const JsonValue* target = info.get("target_version")) mset_s("target_version", target->sval);
    if (const JsonValue* seq = info.get("sequence")) mset_n("sequence", seq->nval);
    if (const JsonValue* cumulative = info.get("cumulative")) mset_b("cumulative", cumulative->bval);
    if (const JsonValue* platforms = info.get("platforms")) meta.oval["platforms"] = *platforms;
    meta.oval["raws"] = *info.get("raws");
    // Resource classes remain data files on disk, while their type is retained
    // in metadata so the GML layer can register them without another native ABI.
    for (const char* key : {"audios", "sprites", "fonts", "languages"}) {
        if (const JsonValue* resources = info.get(key)) {
            if (!resources->is_array()) return reject(std::string("Invalid resource list: ") + key);
            meta.oval[key] = *resources;
        }
    }
    mset_n("files", (double)extracted);
    std::string meta_txt = json_stringify(meta);
    if (!write_file_bytes_atomic(stage_dir + "/hotfix_meta.json", meta_txt.data(), meta_txt.size()))
        return reject("Cannot write hotfix metadata");
    if (!seal_stage(stage_dir)) return reject("Cannot seal staged hotfix");
    if (!rebuild && !publish_hotfix(hotfix_dir)) return reject("Cannot publish resource hotfix");

    JsonValue ok; ok.type = JsonValue::Type::Bool; ok.bval = true; out.oval["ok"] = ok;
    JsonValue sh; sh.type = JsonValue::Type::String; sh.sval = actual_sha; out.oval["sha256"] = sh;
    JsonValue cnt; cnt.type = JsonValue::Type::Number; cnt.nval = (double)extracted; out.oval["files"] = cnt;
    JsonValue nc; nc.type = JsonValue::Type::Bool; nc.bval = rebuild; out.oval["needs_code_build"] = nc;
    return dup_cstr(json_stringify(out));
} catch (...) { return dup_cstr("{\"ok\":false,\"err\":\"Install failed\"}"); }

int vst_chart_verify(const char* zip, const char* sha) try {
    struct stat st{};
    if (!zip || !sha || strlen(sha)!=64 || !ordinary(zip) || stat(zip,&st) ||
        st.st_size < 22 || st.st_size > 40*1024*1024 || sha256_file_full(zip)!=sha) return 0;
    StreamingZipReader zr; std::string error;
    if (!zr.open(zip,error) || zr.entries().size()>4096) return 0;
    std::set<std::string> names;
    bool manifest = false, chart = false;
    uint64_t expanded = 0;
    for (const auto& e:zr.entries()) {
        auto path = to_lower_ascii(e.name);
        if (path.empty() || path.size()>512 || path.front()=='/' || path.find('\0')!=std::string::npos ||
            path.find_first_of("\\:")!=std::string::npos || path.find("//")!=std::string::npos ||
            ("/"+path+"/").find("/../")!=std::string::npos || ("/"+path+"/").find("/./")!=std::string::npos ||
            !names.insert(path).second || e.uncomp_size>128*1024*1024 ||
            (expanded+=e.uncomp_size)>256*1024*1024) return 0;
        if (path.back()=='/') { if(e.uncomp_size) return 0; continue; }
        if (!zr.stream_entry(e, [](const uint8_t*,size_t){return true;},error)) return 0;
        if (!e.uncomp_size) continue;
        auto leaf = path.substr(path.rfind('/')+1);
        if (leaf=="info.json" || leaf=="songinfo.gml" || leaf=="shatterinfo.json") manifest=true;
        if (leaf.size()>4 && leaf.substr(leaf.size()-4)==".vsc") chart=true;
    }
    return manifest && chart;
} catch (...) { return 0; }

int vst_mod_get_abi_version(void) {
    // Increment only when the C ABI or the on-disk contract changes.  GML and
    // platform bridges use this value instead of inferring support from a
    // library filename or a runner symbol.
    return 3;
}

char* vst_mod_get_capabilities_json(void) {
    JsonValue out;
    out.type = JsonValue::Type::Object;
    auto b = [&](const char* k, bool v) { JsonValue j; j.type = JsonValue::Type::Bool; j.bval = v; out.oval[k] = std::move(j); };
    auto n = [&](const char* k, double v) { JsonValue j; j.type = JsonValue::Type::Number; j.nval = v; out.oval[k] = std::move(j); };
    b("ok", true);
    n("abi", (double)vst_mod_get_abi_version());
    b("code_hotfix", true);
    b("resource_hotfix", true);
    b("delta_hotfix", true);
    b("safe_mode", true);
    b("rollback", true);
    b("chart_import", true);
    b("health_report", true);
    return dup_cstr(json_stringify(out));
}

char* vst_mod_get_health_json(const char* mods_root_dir,
                              const char* platform,
                              int hook_installed,
                              int modded_wad_loaded) {
    JsonValue out;
    out.type = JsonValue::Type::Object;
    auto b = [&](const char* k, bool v) { JsonValue j; j.type = JsonValue::Type::Bool; j.bval = v; out.oval[k] = std::move(j); };
    auto n = [&](const char* k, double v) { JsonValue j; j.type = JsonValue::Type::Number; j.nval = v; out.oval[k] = std::move(j); };
    auto s = [&](const char* k, const std::string& v) { JsonValue j; j.type = JsonValue::Type::String; j.sval = v; out.oval[k] = std::move(j); };
    const std::string root = mods_root_dir ? mods_root_dir : "";
    const std::string wad = root.empty() ? "" : (root + "/active/" + ((platform && std::strcmp(platform, "ios") == 0) ? "game.ios" : "game.droid"));
    const std::string pending = root.empty() ? "" : (root + "/active/boot_pending");
    const std::string meta = root.empty() ? "" : (root + "/.hotfix/hotfix_meta.json");
    b("ok", !root.empty() && hook_installed > 0 && kernel().prepared);
    n("abi", (double)vst_mod_get_abi_version());
    s("platform", platform ? platform : "unknown");
    s("native_version", "vst-mod-kernel/3");
    s("runner_hook", hook_installed > 0 ? "installed" : "missing");
    b("stock_wad", !modded_wad_loaded);
    s("hotfix_dir", vst_mod_hotfix_dir());
    n("build", kernel().build);
    b("active_wad", !wad.empty() && file_exists_path(wad));
    b("modded_wad_loaded", modded_wad_loaded != 0);
    s("safe_mode", !root.empty() && !safemode_get_alert(root).empty() ? "reverted" : !pending.empty() && file_exists_path(pending) ? "pending" : "clean");
    b("hotfix_installed", vst_mod_hotfix_ready());
    b("code_hotfix", hook_installed > 0 && kernel().prepared);
    b("resource_hotfix", true);
    b("delta_hotfix", true);
    b("safe_mode_supported", true);
    b("rollback_supported", true);
    return dup_cstr(json_stringify(out));
}

int vst_mod_safemode_begin_boot(const char* mods_root_dir,
                                const char* wad_filename,
                                char* active_wad_out,
                                int out_cap) try {
    if (!mods_root_dir || !wad_filename || !active_wad_out || out_cap < 2 ||
        std::strlen(mods_root_dir)+std::strlen(wad_filename)+9 >= size_t(out_cap)) return 0;
    active_wad_out[0] = 0;
    SafeModeState st = safemode_begin_boot(mods_root_dir, wad_filename);
    if (st.safe_mode_triggered) {
        if (kernel().build) disable_patch();
        return -1;
    }
    if (!st.active_mod_available) return 0;
    if (active_wad_out && out_cap > 0) {
        size_t n = st.active_wad_path.size();
        if ((int)n >= out_cap) n = (size_t)(out_cap - 1);
        std::memcpy(active_wad_out, st.active_wad_path.data(), n);
        active_wad_out[n] = '\0';
    }
    return 1;
} catch (...) { return 0; }

int vst_mod_safemode_mark_ok(const char* mods_root_dir) {
    if (!mods_root_dir) return 0;
    return safemode_mark_boot_ok(mods_root_dir) ? 1 : 0;
}

char* vst_mod_safemode_get_alert(const char* mods_root_dir) {
    if (!mods_root_dir) return dup_cstr("");
    return dup_cstr(safemode_get_alert(mods_root_dir));
}

void vst_mod_safemode_clear_alert(const char* mods_root_dir) {
    if (!mods_root_dir) return;
    safemode_clear_alert(mods_root_dir);
}

void vst_mod_free_str(char* s) {
    std::free(s);
}

} // extern "C"
