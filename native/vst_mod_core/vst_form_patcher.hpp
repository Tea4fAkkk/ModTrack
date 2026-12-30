#pragma once

#include "vst_mod_types.hpp"
#include <string>
#include <vector>

namespace vstmod {

struct PatchBuildRequest {
    // Source WAD: either a plain file path (iOS games/game.ios) or an APK/ZIP path + member ("assets/game.droid")
    std::string base_wad_path;
    std::string base_wad_zip_member; // empty if base_wad_path is a plain FORM file

    // Pre-bundled decompiled GML source index ZIP (~1.4 MB) inside app bundle/assets
    // Can be either a plain ZIP path OR APK path + member ("assets/vst_mod_src.zip")
    std::string src_index_zip_path;
    std::string src_index_apk_member; // if non-empty, extract src index from APK first into work_dir

    // Optional compat_rules.json content (built-in mobile mod conflict/alias rules)
    std::string compat_rules_json;

    // Optional official hotfix directory prepended BEFORE user mods (bypasses blocked_mods)
    std::string hotfix_dir;

    // Ordered list of enabled mod directories on disk (each contains mod.json / codes/ / codepatches.json / audios/ / sprites/ / raw/)
    std::vector<std::string> enabled_mod_dirs;

    // Where to write the patched game.droid / game.ios (atomic rename)
    std::string out_wad_path;

    // Scratch dir (for optional APK extraction of tiny 1.4MB src_index)
    std::string work_dir;
};

// Inspect a mod directory to classify whether it needs B-layer bytecode patching
// (returns true if it has codes/*.gml, codepatches.json, or fonts/)
bool mod_dir_requires_bytecode_patch(const std::string& mod_dir);

// Run the full streaming zero-OOM FORM patcher + GML->GMVM17 compiler on enabled mods.
// Peak RAM < 80 MB; untouched 110MB TXTR and 5.9MB AUDO are never loaded into RAM.
ModBuildReport build_patched_wad(const PatchBuildRequest& req);

} // namespace vstmod
