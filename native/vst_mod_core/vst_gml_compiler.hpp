#pragma once

#include "vst_mod_types.hpp"
#include <string>

namespace vstmod {

void index_global_declarations(const std::string& source, AssetLookup& assets);

struct CompileOptions {
    std::string entry_name;      // e.g. "gml_Object_o_fishing_bar_Create_0" or "gml_GlobalScript_BugfixMod_functions"
    bool is_global_script = false;
    bool is_function_body = false; // true when compiling a single gml_Script_<name> body directly
    std::string function_name;     // used when is_function_body == true
};

// Compile GML source text into GMVM17 (bytecode_ver=17) bytecode + symbol references.
// Populates CompiledBlob with bytecode, child function entries (for function decls & closures),
// and all VARI/FUNC/STRG reference offsets ready for linking into FORM.
bool compile_gml_to_vm17(const std::string& source,
                         const CompileOptions& opts,
                         const AssetLookup& assets,
                         CompiledBlob& out,
                         std::string& err);

// Populate standard GameMaker built-in variables & constants into AssetLookup
void populate_gm_builtins(AssetLookup& assets);

} // namespace vstmod
