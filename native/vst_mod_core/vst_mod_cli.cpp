#include "vst_form_patcher.hpp"
#include "vst_gml_compiler.hpp"
#include "vst_mod_api.hpp"
#include "vst_zip_json.hpp"

#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <unordered_set>
#include <vector>

static void print_usage() {
    std::fprintf(stderr,
        "Usage:\n"
        "  vst_mod_cli build --base <wad_or_apk> [--base-member assets/game.droid] "
        "--src <vst_mod_src.zip> --out <out_wad> --mod <dir> [--mod <dir2>...]\n"
        "  vst_mod_cli audit-corpus --base <wad_or_apk> [--base-member assets/game.droid] "
        "--src <vst_mod_src.zip>\n"
        "  vst_mod_cli selftest\n");
}

static int run_selftest() {
    using namespace vstmod;
    AssetLookup assets;
    populate_gm_builtins(assets);
    index_global_declarations(R"(function outside(){var url="https://site"; var fn = function(){};}
        /* function fake() {} */ function after_url(){return 1;})", assets);
    if (!assets.scripts.count("after_url") || assets.scripts.count("fake")) {
        std::fprintf(stderr, "Global declaration indexing failed\n");
        return 1;
    }
    assets.objects["o_fishing_qte"] = 276;
    assets.objects["o_fishing_barjudge"] = 272;
    assets.sounds["critical"] = 62;
    assets.sounds["damage1"] = 63;
    assets.sounds["damage2"] = 64;
    assets.scripts["play_se"] = 1;
    assets.scripts["TweenEasyFade"] = 2;
    assets.scripts["EaseOutQuint"] = 3;

    // 1. AutoFishing real community mod snippet
    const std::string autofish = R"(
input = function()
{
    if (global.op_autoplay)
    {
        TweenEasyFade(1, 0, 0, 10, EaseOutQuint);
        o_fishing_qte.pts += 100 / o_fishing_qte.bar_count;
        play_se(critical);
        with (instance_create_depth(0, 0, depth, o_fishing_barjudge))
            image_index = 0;
    }
    o_fishing_qte.next_bar_obj++;
    instance_destroy();
};
)";
    CompiledBlob b1; std::string err;
    CompileOptions o1{"gml_Object_o_fishing_bar_Create_0", false, false, ""};
    if (!compile_gml_to_vm17(autofish, o1, assets, b1, err)) {
        std::fprintf(stderr, "FAIL autofish: %s\n", err.c_str()); return 1;
    }
    if (b1.bytecode.size() < 40 || b1.children.size() != 1) {
        std::fprintf(stderr, "FAIL autofish shape: bc=%zu ch=%zu\n", b1.bytecode.size(), b1.children.size()); return 1;
    }

    // 2. BugFix real community mod functions (structs, arrays, for-loop, try/catch, UnknownEnum)
    const std::string bugfix = R"(
function bugfix_add_options() {
    var cfg = {
        title: "BugFix Mod",
        options: [1, 2, 3]
    };
    array_push(global.options_categories, cfg);
    var type = -1;
    try {
        type = buffer_read(arg0, buffer_u8);
    } catch (e) {
        type = UnknownEnum.Value_3;
    }
    return $"type={type}";
}
)";
    CompiledBlob b2;
    CompileOptions o2{"gml_GlobalScript_BugfixMod_functions", true, false, ""};
    if (!compile_gml_to_vm17(bugfix, o2, assets, b2, err)) {
        std::fprintf(stderr, "FAIL bugfix: %s\n", err.c_str()); return 1;
    }
    if (b2.children.size() != 1 || b2.children[0].name != "gml_Script_bugfix_add_options") {
        std::fprintf(stderr, "FAIL bugfix child: %zu\n", b2.children.size()); return 1;
    }

    // 3. Switch / accessors / null-coalescing / ternary
    const std::string exprs = R"(
var s = {};
s[$ "hp"] = (global.op_x ?? 10) > 5 ? 100 : 50;
switch (s[$ "hp"]) {
    case 100: s[$ "ok"] = true; break;
    default: s[$ "ok"] = false; break;
}
)";
    CompiledBlob b3;
    CompileOptions o3{"gml_Object_test_Step_0", false, false, ""};
    if (!compile_gml_to_vm17(exprs, o3, assets, b3, err)) {
        std::fprintf(stderr, "FAIL exprs: %s\n", err.c_str()); return 1;
    }

    // 4. Instance method CallV (touch_draw, cc.CreateChartTween, global.cb), statics, pi, matrix_world, try/return, #macro, gml_pragma
    const std::string v2_test = R"(
#macro TEST_LIMIT 4096
gml_pragma("global", "var _ignored = 1;");
function v2_helper(arg0) {
    static _a = ["OPENING", "MIDDLE"];
    static _b = [1, 2];
    try {
        if (arg0 > TEST_LIMIT) return array_length(_a) + _b[0];
    } catch (_e) {
        return -1;
    }
    var m = matrix_get(matrix_world);
    var ang = pi * 0.5 + ln(2);
    var is_yyc = code_is_compiled();
    var ch = new v2_box(arg0).get();
    with (o_fishing_qte) { if (is_yyc) break; }
    touch_draw();
    o_fishing_qte.CreateChartTween(self, "x", 0, 10);
    global.on_done();
    return ang + ch + array_length(m);
}
function v2_box(_v) constructor {
    val = _v;
    get = function() { return val; };
}
)";
    CompiledBlob b4;
    CompileOptions o4{"gml_GlobalScript_vst_v2_test", true, false, ""};
    if (!compile_gml_to_vm17(v2_test, o4, assets, b4, err)) {
        std::fprintf(stderr, "FAIL v2_test: %s\n", err.c_str()); return 1;
    }
    // Verify touch_draw, CreateChartTween, on_done, gml_pragma, code_is_compiled, ln are NOT emitted as global FUNC calls!
    for (const auto& fr : b4.func_refs) {
        if (fr.name == "touch_draw" || fr.name == "CreateChartTween" ||
            fr.name == "on_done" || fr.name == "gml_pragma" ||
            fr.name == "code_is_compiled" || fr.name == "ln") {
            std::fprintf(stderr, "FAIL v2_test: bad global FUNC ref '%s'\n", fr.name.c_str());
            return 1;
        }
    }
    // Verify matrix_world, pi, TEST_LIMIT are NOT emitted as unresolved VARI(inst=-1)!
    bool saw_static_a_read = false, saw_touch_draw_var = false;
    for (const auto& vr : b4.var_refs) {
        if (vr.name == "matrix_world" || vr.name == "pi" || vr.name == "TEST_LIMIT") {
            std::fprintf(stderr, "FAIL v2_test: unresolved constant VARI '%s'\n", vr.name.c_str());
            return 1;
        }
        if (vr.name == "_a" && vr.instance_type == -16) saw_static_a_read = true;
        if (vr.name == "touch_draw" && vr.instance_type == -1) saw_touch_draw_var = true;
    }
    if (!saw_static_a_read || !saw_touch_draw_var) {
        std::fprintf(stderr, "FAIL v2_test: static_a=%d touch_draw_var=%d\n",
                     saw_static_a_read ? 1 : 0, saw_touch_draw_var ? 1 : 0);
        return 1;
    }

    CompiledBlob reg;
    CompileOptions ro{"gml_Object_vst_reg_Step_0", false, false, ""};
    if (!compile_gml_to_vm17(R"(alarm[0]=60; self.alarm[1]=alarm[0]; if(debug_mode) alarm_set(2,alarm_get(1)); var a = global.a ?? 3; a ??= 4;)", ro, assets, reg, err)) {
        std::fprintf(stderr, "Alarm regression compile failed: %s\n", err.c_str()); return 1;
    }
    int gets = 0, sets = 0, debug = 0;
    for (const auto& f : reg.func_refs) {
        if (f.name == "array_get" || f.name == "array_set") return 1;
        gets += f.name == "alarm_get";
        sets += f.name == "alarm_set";
    }
    for (const auto& v : reg.var_refs) {
        if (v.name == "alarm") return 1;
        debug += v.name == "debug_mode" && v.instance_type == -6;
    }
    if (gets != 2 || sets != 3 || debug != 1) {
        std::fprintf(stderr, "Alarm regression: %d/%d/%d\n", gets, sets, debug); return 1;
    }

    // 5. GM 2024.14 semantic fidelity regression suite (constants, native [array] Pop,
    //    ctor inheritance + @@CopyStatic@@ + @@SetStatic@@ + static method(-16),
    //    with+return PopEnv.drop, try/catch/finally unwind, ^^, ~, [$"..."], Int64, \uXXXX, globalvar, new obj.Ctor, cross-script enum)
    index_global_declarations(R"(enum CrossEnum { First = 10, Second } function BasePkt(a) constructor { val = a; })", assets);
    const std::string gm24 = R"(
globalvar g_shared;
function ChildPkt(x) : BasePkt(x) constructor {
    static function send(v) { return v; }
    static read = function() { return val; };
}
function gm24_fidelity(u) {
    g_shared = dll_cdecl + ty_string + network_type_connect + network_type_data + CrossEnum.Second;
    global.mapunlock[u] = u;
    var loc_a; loc_a[0] = 76561198000000001;
    var statuses = [$"Points: {g_shared}", "\u2605"];
    var st = {}; st[$"k"] = statuses[0];
    var bx = ~u;
    var lx = (u > 0) ^^ (bx < 0);
    var p = new global.ChildPkt(u);
    with (o_fishing_qte) {
        if (lx) return 99;
    }
    try {
        if (u == 1) return 1;
    } catch (e) {
        return 2;
    } finally {
        g_shared = 0;
    }
    return p;
}
)";
    CompiledBlob b5;
    CompileOptions o5{"gml_GlobalScript_gm24_fidelity", true, false, ""};
    if (!compile_gml_to_vm17(gm24, o5, assets, b5, err)) {
        std::fprintf(stderr, "FAIL gm24_fidelity: %s\n", err.c_str()); return 1;
    }
    auto has_fn = [&](const std::string& nm) {
        for (const auto& f : b5.func_refs) if (f.name == nm) return true;
        return false;
    };
    auto has_word = [&](uint32_t w) {
        for (size_t i = 0; i + 4 <= b5.bytecode.size(); i += 4) {
            uint32_t v = (uint32_t)b5.bytecode[i] | ((uint32_t)b5.bytecode[i+1]<<8) |
                         ((uint32_t)b5.bytecode[i+2]<<16) | ((uint32_t)b5.bytecode[i+3]<<24);
            if (v == w) return true;
        }
        return false;
    };
    // Verify constants were NOT turned into unresolved self VARI
    for (const auto& v : b5.var_refs) {
        if (v.name == "dll_cdecl" || v.name == "ty_string" || v.name == "network_type_connect" ||
            v.name == "network_type_data" || v.name == "CrossEnum") {
            std::fprintf(stderr, "FAIL gm24: unresolved constant '%s'\n", v.name.c_str()); return 1;
        }
        if (v.name == "g_shared" && v.instance_type != -5) {
            std::fprintf(stderr, "FAIL gm24: globalvar g_shared wrong inst %d\n", v.instance_type); return 1;
        }
        if (v.name == "mapunlock" && v.ref_type_top5 != 0) {
            std::fprintf(stderr, "FAIL gm24: mapunlock not native [array] Pop (top5=%u)\n", v.ref_type_top5); return 1;
        }
    }
    // Verify ctor inheritance + @@CopyStatic@@ + @@SetStatic@@ + static method(-16) + PopEnv.drop + Not.i + Xor.b.b + Push.l + \u2605
    if (!has_fn("gml_Script_BasePkt") || !has_fn("@@CopyStatic@@") || !has_fn("@@SetStatic@@")) {
        std::fprintf(stderr, "FAIL gm24: missing BasePkt / @@CopyStatic@@ / @@SetStatic@@\n"); return 1;
    }
    if (!has_word(0x840FFFF0u)) { std::fprintf(stderr, "FAIL gm24: missing PushI -16 for static method\n"); return 1; }
    if (!has_word(0xBBF00000u)) { std::fprintf(stderr, "FAIL gm24: missing PopEnv.drop on with+return\n"); return 1; }
    if (!has_word(0x12220000u)) { std::fprintf(stderr, "FAIL gm24: missing Not.i for bitwise ~\n"); return 1; }
    if (!has_word(0x10440000u)) { std::fprintf(stderr, "FAIL gm24: missing Xor.b.b for ^^\n"); return 1; }
    if (!has_word(0xC0030000u)) { std::fprintf(stderr, "FAIL gm24: missing Push.l for Int64\n"); return 1; }
    bool saw_star = false;
    for (const auto& sr : b5.str_refs) if (sr.value == "\xE2\x98\x85") saw_star = true;
    if (!saw_star) { std::fprintf(stderr, "FAIL gm24: \\u2605 UTF-8 decode failed\n"); return 1; }

    // 6. Extended GM 2024 refinements: builtin engine arrays (view_visible/view_camera),
    //    object-event function hoisting, nested local function, break crossing try/finally, sparse 2D comma array, BuiltinList funcs
    const std::string gm24_ext = R"(
var r = hoisted_fn();
function hoisted_fn() {
    function inner_local(z) { return z + 1; }
    view_visible[0] = true;
    var cam = view_camera[0];
    var g2d = [];
    g2d[1, 2] = inner_local(cam);
    for (var i = 0; i < 3; i++) {
        try {
            if (i == 1) break;
        } finally {
            g2d[0, 0] = i;
        }
    }
    return network_receive_from(0, 0, 0);
}
)";
    CompiledBlob b6;
    CompileOptions o6{"gml_Object_vst_ext_Create_0", false, false, ""};
    if (!compile_gml_to_vm17(gm24_ext, o6, assets, b6, err)) {
        std::fprintf(stderr, "FAIL gm24_ext: %s\n", err.c_str()); return 1;
    }
    bool saw_view_vis_pop = false, saw_view_cam_push = false, saw_inner_loc = false, saw_net_fn = false;
    for (const auto& v : b6.var_refs) {
        if (v.name == "view_visible" && v.instance_type == -6 && v.ref_type_top5 == 0) saw_view_vis_pop = true;
        if (v.name == "view_camera" && v.instance_type == -6 && v.ref_type_top5 == 0) saw_view_cam_push = true;
        if (v.name == "inner_local" && v.instance_type == -7) saw_inner_loc = true;
    }
    for (const auto& f : b6.func_refs) {
        if (f.name == "network_receive_from") saw_net_fn = true;
    }
    if (!saw_view_vis_pop || !saw_view_cam_push || !saw_inner_loc || !saw_net_fn) {
        std::fprintf(stderr, "FAIL gm24_ext: vis=%d cam=%d loc=%d net=%d\n",
                     saw_view_vis_pop, saw_view_cam_push, saw_inner_loc, saw_net_fn);
        return 1;
    }

    std::printf("SELFTEST PASS: autofish=%zuB bugfix=%zuB exprs=%zuB v2=%zuB gm24=%zuB ext=%zuB\n",
                b1.bytecode.size(), b2.bytecode.size(), b3.bytecode.size(), b4.bytecode.size(), b5.bytecode.size(), b6.bytecode.size());
    return 0;
}

static uint32_t cli_r32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int run_audit_corpus(int argc, char** argv) {
    using namespace vstmod;
    std::string base_path, base_member, src_zip_path;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--base" && i + 1 < argc) base_path = argv[++i];
        else if (a == "--base-member" && i + 1 < argc) base_member = argv[++i];
        else if (a == "--src" && i + 1 < argc) src_zip_path = argv[++i];
    }
    if (base_path.empty() || src_zip_path.empty()) {
        std::fprintf(stderr, "audit-corpus requires --base and --src\n");
        return 2;
    }

    // Load base WAD bytes (from file or APK/IPA member)
    std::vector<uint8_t> wad;
    if (!base_member.empty()) {
        StreamingZipReader zr; std::string zerr;
        if (!zr.open(base_path, zerr)) { std::fprintf(stderr, "Open base zip failed: %s\n", zerr.c_str()); return 1; }
        const ZipEntryMeta* e = zr.find_ci(base_member);
        if (!e) { std::fprintf(stderr, "Missing member %s\n", base_member.c_str()); return 1; }
        auto sink = [&](const uint8_t* p, size_t n) -> bool { wad.insert(wad.end(), p, p + n); return true; };
        if (!zr.stream_entry(*e, sink, zerr)) { std::fprintf(stderr, "Read member failed: %s\n", zerr.c_str()); return 1; }
    } else {
        if (!read_file_bytes(base_path, wad, 1024ULL * 1024 * 1024)) {
            std::fprintf(stderr, "Cannot read base WAD %s\n", base_path.c_str()); return 1;
        }
    }
    if (wad.size() < 16 || std::memcmp(wad.data(), "FORM", 4) != 0 || cli_r32(wad.data() + 4) != wad.size() - 8) {
        std::fprintf(stderr, "Invalid FORM WAD\n"); return 1;
    }

    // Parse chunk map
    std::unordered_map<std::string, std::pair<uint32_t, uint32_t>> chunks;
    size_t pos = 8;
    while (pos + 8 <= wad.size()) {
        std::string id((const char*)(wad.data() + pos), 4);
        uint32_t sz = cli_r32(wad.data() + pos + 4);
        if (sz > wad.size() - pos - 8) { std::fprintf(stderr, "Truncated WAD chunk\n"); return 1; }
        chunks[id] = {(uint32_t)(pos + 8), sz};
        pos += 8ULL + sz;
    }
    auto get_str = [&](uint32_t ptr) -> std::string {
        if (ptr < 4 || ptr > wad.size()) return "";
        uint32_t slen = cli_r32(wad.data() + ptr - 4);
        if (slen > wad.size() - ptr) return "";
        return std::string((const char*)(wad.data() + ptr), slen);
    };

    AssetLookup assets;
    populate_gm_builtins(assets);
    if (pos != wad.size() || !chunks.count("SCPT") || !chunks.count("FUNC")) return 1;
    for (const char* key : {"OBJT", "SPRT", "SOND", "ROOM", "BGND", "PATH", "FONT", "TMLN", "SHDR", "SCPT", "FUNC"}) {
        if (!chunks.count(key)) continue;
        const auto& chunk = chunks.at(key);
        const bool funcs = std::strcmp(key, "FUNC") == 0;
        if (chunk.second < 4) return 1;
        auto* table = wad.data() + chunk.first;
        uint32_t count = cli_r32(table);
        if (count > (chunk.second - 4) / (funcs ? 12 : 4)) return 1;
        if (!funcs) for (uint32_t i = 0; i < count; ++i)
            if (cli_r32(table + 4 + i*4) > wad.size() - 4) return 1;
    }
    auto idx_chunk = [&](const char* cid, std::unordered_map<std::string, uint32_t>& dst) {
        auto it = chunks.find(cid);
        if (it == chunks.end()) return;
        uint32_t off = it->second.first;
        uint32_t cnt = cli_r32(wad.data() + off);
        for (uint32_t i = 0; i < cnt; ++i) {
            uint32_t p = cli_r32(wad.data() + off + 4 + i * 4);
            if (p + 4 <= wad.size()) {
                std::string nm = get_str(cli_r32(wad.data() + p));
                if (!nm.empty()) dst[nm] = i;
            }
        }
    };
    idx_chunk("OBJT", assets.objects);
    idx_chunk("SPRT", assets.sprites);
    idx_chunk("SOND", assets.sounds);
    idx_chunk("ROOM", assets.rooms);
    idx_chunk("BGND", assets.backgrounds);
    idx_chunk("PATH", assets.paths);
    idx_chunk("FONT", assets.fonts);
    idx_chunk("TMLN", assets.timelines);
    idx_chunk("SHDR", assets.shaders);

    if (chunks.count("SCPT")) {
        uint32_t off = chunks["SCPT"].first;
        uint32_t cnt = cli_r32(wad.data() + off);
        for (uint32_t i = 0; i < cnt; ++i) {
            uint32_t p = cli_r32(wad.data() + off + 4 + i * 4);
            std::string nm = get_str(cli_r32(wad.data() + p));
            if (nm.compare(0, 11, "gml_Script_") == 0) assets.scripts[nm.substr(11)] = i;
            else assets.scripts[nm] = i;
        }
    }
    std::unordered_set<std::string> base_funcs;
    if (chunks.count("FUNC")) {
        uint32_t off = chunks["FUNC"].first;
        uint32_t cnt = cli_r32(wad.data() + off);
        for (uint32_t i = 0; i < cnt; ++i) {
            std::string nm = get_str(cli_r32(wad.data() + off + 4 + i * 12));
            base_funcs.insert(nm);
            if (nm.compare(0, 11, "gml_Script_") != 0) assets.builtin_funcs.insert(nm);
        }
    }
    for (const char* intr : {"@@This@@", "@@Other@@", "@@Global@@", "@@NewGMLArray@@",
                             "@@NewGMLObject@@", "@@try_hook@@", "@@try_unhook@@",
                             "@@finish_catch@@", "@@finish_finally@@", "@@throw@@", "method"}) {
        base_funcs.insert(intr);
    }

    StreamingZipReader szr; std::string zerr;
    if (!szr.open(src_zip_path, zerr)) { std::fprintf(stderr, "Open src zip failed: %s\n", zerr.c_str()); return 1; }

    int total = 0, ok_cnt = 0, fail_cnt = 0, bad_func_cnt = 0;
    for (const auto& e : szr.entries()) {
        if (e.name.size() < 5 || e.name.substr(e.name.size() - 4) != ".gml") continue;
        std::string entry = e.name.substr(0, e.name.size() - 4);
        std::string src;
        if (!szr.read_entry_str(e, src, zerr)) {
            std::fprintf(stderr, "Unreadable entry [%s]: %s\n", entry.c_str(), zerr.c_str());
            return 1;
        }
        total++;
        CompileOptions copts;
        copts.entry_name = entry;
        copts.is_global_script = (entry.compare(0, 17, "gml_GlobalScript_") == 0);
        CompiledBlob blob; std::string cerr;
        if (!compile_gml_to_vm17(src, copts, assets, blob, cerr)) {
            if (fail_cnt < 30) std::fprintf(stderr, "COMPILE FAIL [%s]: %s\n", entry.c_str(), cerr.c_str());
            fail_cnt++;
            continue;
        }
        std::unordered_set<std::string> local_valid;
        for (const auto& ch : blob.children) local_valid.insert(ch.name);
        bool fbad = false;
        for (const auto& fr : blob.func_refs) {
            if (!base_funcs.count(fr.name) && !local_valid.count(fr.name)) {
                if (bad_func_cnt < 30) std::fprintf(stderr, "BAD FUNC [%s]: %s\n", entry.c_str(), fr.name.c_str());
                bad_func_cnt++;
                fbad = true;
            }
        }
        if (!fbad) ok_cnt++;
    }
    std::printf("CORPUS AUDIT: total=%d ok=%d compile_fail=%d bad_func=%d\n",
                total, ok_cnt, fail_cnt, bad_func_cnt);
    return (total > 0 && fail_cnt == 0 && bad_func_cnt == 0) ? 0 : 1;
}

int main(int argc, char** argv) {
    if (argc < 2) { print_usage(); return 2; }
    std::string cmd = argv[1];
    if (cmd == "install-test" && argc == 7) {
        // Limit CLI tests to a disposable library under the test working directory.
        if (std::string(argv[6]) != "--scratch") return 2;
        char* result = vst_mod_install_hotfix_json(argv[2], argv[3], "./fixture.hotfix", argv[4], std::atoi(argv[5]), true);
        if (!result) return 1;
        std::puts(result);
        vstmod::JsonValue parsed; std::string error;
        const bool ok = vstmod::parse_json(result, parsed, error) && parsed.flag("ok");
        vst_mod_free_str(result);
        return ok ? 0 : 1;
    }
    if (cmd == "kernel-test" && argc >= 4 && std::string(argv[2])=="--scratch") {
        const int build = std::atoi(argv[3]);
        if (!vst_mod_prepare_runtime("Mods","Documents/vividsilent","fixture",build,"game.droid")) return 2;
        char path[512]{};
        int boot = vst_mod_safemode_begin_boot("Mods","game.droid",path,sizeof(path));
        if (argc == 7) {
            char* s = vst_mod_install_hotfix_json(argv[4],argv[5],vst_mod_hotfix_dir(),argv[6],build,true);
            std::cout<<s<<std::endl; vst_mod_free_str(s);
        }
        char* health = vst_mod_get_health_json("Mods","android",1,boot==1);
        std::cout<<health<<std::endl; vst_mod_free_str(health);
        return 0;
    }
    if (cmd == "chart-test" && argc == 4) return vst_chart_verify(argv[2],argv[3]) ? 0 : 1;
    if (cmd == "selftest") return run_selftest();
    if (cmd == "audit-corpus") return run_audit_corpus(argc, argv);
    if (cmd != "build") { print_usage(); return 2; }

    vstmod::PatchBuildRequest req;
    req.work_dir = ".";
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--base" && i + 1 < argc) req.base_wad_path = argv[++i];
        else if (a == "--base-member" && i + 1 < argc) req.base_wad_zip_member = argv[++i];
        else if (a == "--src" && i + 1 < argc) req.src_index_zip_path = argv[++i];
        else if (a == "--out" && i + 1 < argc) req.out_wad_path = argv[++i];
        else if (a == "--work" && i + 1 < argc) req.work_dir = argv[++i];
        else if (a == "--compat" && i + 1 < argc) vstmod::read_file_text(argv[++i], req.compat_rules_json);
        else if (a == "--hotfix" && i + 1 < argc) req.hotfix_dir = argv[++i];
        else if (a == "--mod" && i + 1 < argc) req.enabled_mod_dirs.push_back(argv[++i]);
    }
    auto rep = vstmod::build_patched_wad(req);
    std::printf("ok=%d modded=%d mods=%d compiled=%d patches=%d sounds=%d sprites=%d ms=%llu\n",
                rep.ok ? 1 : 0, rep.modded_code ? 1 : 0, rep.mods_applied,
                rep.scripts_compiled, rep.patches_applied, rep.sounds_added, rep.sprites_added,
                (unsigned long long)rep.elapsed_ms);
    for (const auto& w : rep.warnings) std::printf("WARN: %s\n", w.c_str());
    for (const auto& e : rep.errors) std::fprintf(stderr, "ERR: %s\n", e.c_str());
    return rep.ok ? 0 : 1;
}
