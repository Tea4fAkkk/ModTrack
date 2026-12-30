#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace vstmod {

// Minimal RFC 8259 JSON value
struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool bval = false;
    double nval = 0.0;
    std::string sval;
    std::vector<JsonValue> aval;
    std::unordered_map<std::string, JsonValue> oval;

    bool is_null() const { return type == Type::Null; }
    bool is_bool() const { return type == Type::Bool; }
    bool is_number() const { return type == Type::Number; }
    bool is_string() const { return type == Type::String; }
    bool is_array() const { return type == Type::Array; }
    bool is_object() const { return type == Type::Object; }

    const JsonValue* get(const std::string& k) const {
        if (type != Type::Object) return nullptr;
        auto it = oval.find(k);
        return it == oval.end() ? nullptr : &it->second;
    }
    std::string str(const std::string& k, const std::string& def = "") const {
        const JsonValue* v = get(k);
        return (v && v->is_string()) ? v->sval : def;
    }
    int64_t i64(const std::string& k, int64_t def = 0) const {
        const JsonValue* v = get(k);
        return (v && v->is_number()) ? static_cast<int64_t>(v->nval) : def;
    }
    bool flag(const std::string& k, bool def = false) const {
        const JsonValue* v = get(k);
        if (!v) return def;
        if (v->is_bool()) return v->bval;
        if (v->is_number()) return v->nval != 0.0;
        return def;
    }
};

// GMVM17 (bytecode_ver=17) instruction opcodes
enum class GmOp : uint8_t {
    Conv    = 0x07,
    Mul     = 0x08,
    Div     = 0x09,
    Rem     = 0x0A,
    Mod     = 0x0B,
    Add     = 0x0C,
    Sub     = 0x0D,
    And     = 0x0E,
    Or      = 0x0F,
    Xor     = 0x10,
    Neg     = 0x11,
    Not     = 0x12,
    Shl     = 0x13,
    Shr     = 0x14,
    Cmp     = 0x15,
    Pop     = 0x45,
    PushI   = 0x84,
    Dup     = 0x86,
    CallV   = 0x99,
    Ret     = 0x9C,
    Exit    = 0x9D,
    Popz    = 0x9E,
    B       = 0xB6,
    Bt      = 0xB7,
    Bf      = 0xB8,
    PushEnv = 0xBA,
    PopEnv  = 0xBB,
    Push    = 0xC0,
    PushLoc = 0xC1,
    PushGlb = 0xC2,
    PushBltn= 0xC3,
    Call    = 0xD9,
    Break   = 0xFF,
};

enum class GmType : uint8_t {
    Double  = 0,
    Float   = 1,
    Int32   = 2,
    Int64   = 3,
    Bool    = 4,
    Var     = 5,
    String  = 6,
    Int16   = 15,
};

enum class GmCmp : uint8_t {
    Lt  = 1,
    Lte = 2,
    Eq  = 3,
    Neq = 4,
    Gte = 5,
    Gt  = 6,
};

// Reference recorded during GML compilation (byte offset relative to blob start)
struct CompiledVarRef {
    uint32_t instr_byte_offset = 0; // byte offset of w0 (Push/Pop instruction) inside blob
    std::string name;
    int32_t instance_type = -1;     // -1=Own, -5=Global, -6=Builtin, -7=Local, -15=Arg, -16=Static, 0=StackTop
    uint8_t ref_type_top5 = 20;     // 20 (0xA0>>3) Normal, 16 (0x80>>3) StackTop
};

struct CompiledFuncRef {
    uint32_t operand_byte_offset = 0; // byte offset of w1 (operand word) inside blob
    std::string name;
    uint8_t top5 = 0;
};

struct CompiledStrRef {
    uint32_t operand_byte_offset = 0; // byte offset of w1 (STRG index word) inside blob
    std::string value;
};

struct CompiledChildEntry {
    std::string name;           // e.g. "gml_Script_foo"
    uint32_t byte_offset = 0;   // offset inside parent blob
    uint16_t locals_count = 0;
    uint16_t args_count = 0;
    bool is_global_script = false;
};

struct CompiledBlob {
    std::string root_name;
    std::vector<uint8_t> bytecode;
    uint16_t root_locals = 0;
    uint16_t root_args = 0;
    std::vector<CompiledChildEntry> children;
    std::vector<CompiledVarRef> var_refs;
    std::vector<CompiledFuncRef> func_refs;
    std::vector<CompiledStrRef> str_refs;
    std::vector<std::string> local_names;
};

// Symbol context passed to GML compiler so asset names & scripts resolve accurately
struct AssetLookup {
    std::unordered_map<std::string, uint32_t> objects;
    std::unordered_map<std::string, uint32_t> sprites;
    std::unordered_map<std::string, uint32_t> sounds;
    std::unordered_map<std::string, uint32_t> rooms;
    std::unordered_map<std::string, uint32_t> backgrounds;
    std::unordered_map<std::string, uint32_t> paths;
    std::unordered_map<std::string, uint32_t> fonts;
    std::unordered_map<std::string, uint32_t> timelines;
    std::unordered_map<std::string, uint32_t> shaders;
    std::unordered_map<std::string, uint32_t> scripts; // script name -> gml_Script_<name> existence
    std::unordered_set<std::string> builtin_funcs;     // VM built-ins & extension functions (from base WAD FUNC + standard table)
    std::unordered_set<std::string> direct_func_refs;  // non-gml_Script_ FUNC entries valid as first-class function values (e.g. EaseOutQuint)
    std::unordered_map<std::string, int32_t> builtin_vars;
    std::unordered_set<std::string> builtin_array_vars; // engine arrays using PushI -6 + Push/Pop [array] (view_camera, view_visible, etc.)
    std::unordered_map<std::string, int64_t> builtin_consts;
    std::unordered_map<std::string, double> builtin_double_consts;
    std::unordered_map<std::string, std::unordered_map<std::string, int64_t>> enums;
};

struct CodePatchOp {
    std::string entry;          // e.g. "gml_Object_initiategame_Create_0"
    int type = 0;               // 0=replace_all, 1=replace_first, 2=prepend/insert_before, 3=append/insert_after
    std::string find_str;
    std::string value_str;
    std::string external_file;
    std::string function_name;  // optional target function for Type 2/3 body insertion (VSML)
    int on_miss = 1;            // 0=Notice, 1=Warn (default), 2=Error (abort)
    std::string mod_id;
};

struct ModBuildReport {
    bool ok = false;
    bool modded_code = false;       // true if any B-layer code/gameplay patch was applied
    int mods_applied = 0;
    int scripts_compiled = 0;
    int patches_applied = 0;
    int sounds_added = 0;
    int sprites_added = 0;
    uint64_t elapsed_ms = 0;
    std::string base_sha256;
    std::string active_hash;
    std::string output_path;
    std::vector<std::string> applied_mod_ids;
    std::vector<std::string> warnings;
    std::vector<std::string> errors;
};

} // namespace vstmod
