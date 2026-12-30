#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Build patched game.droid / game.ios on-device from enabled B-layer mod directories.
// Input: JSON string {
//   "base_wad_path": "...",
//   "base_wad_zip_member": "" or "assets/game.droid",
//   "src_index_zip_path": "...",
//   "src_index_apk_member": "" or "assets/vst_mod_src.zip",
//   "compat_rules_json": "...",
//   "enabled_mod_dirs": ["...", ...],
//   "hotfix_dir": "...",  // live path even for a staged install
//   "install_hotfix": false,  // compile .staging then publish
//   "clear_hotfix": false,    // remove only after a successful rebuild
//   "out_wad_path": "...",
//   "work_dir": "..."
// }
// Returns malloc'd JSON report string (caller frees with vst_mod_free_str).
char* vst_mod_build_json(const char* request_json);

// Extract a .zip / .vstm archive into dst_dir cleanly (zero external deps, prevents path traversal).
// Returns malloc'd JSON: {"ok":true/false,"files":N,"mod_type":"resource"|"code","err":"..."}
char* vst_mod_unpack_zip_json(const char* zip_path, const char* dst_dir);

// Verify streaming SHA-256 of an official hotfix .zip, stage code updates until build_json(install_hotfix=true),
// and write hotfix_meta.json. Returns malloc'd JSON:
// {"ok":true/false,"sha256":"...","files":N,"needs_code_build":true/false,"err":"..."}
char* vst_mod_install_hotfix_json(const char* zip_path,
                                  const char* expected_sha256,
                                  const char* hotfix_dir,
                                  const char* hotfix_id,
                                  int base_build,
                                  bool allow_code_hotfix);

// Stable native-kernel contract.  These functions are intentionally plain C
// and return UTF-8 JSON allocated by the same allocator as the existing API.
// Callers can probe the ABI and capabilities before touching the mod loader.
int vst_mod_get_abi_version(void);
// Register the version-specific patch directory before the first Runner read.
// Active WADs and boot sentinels never live in shared storage.
int vst_mod_prepare_runtime(const char* root, const char* location, const char* fingerprint,
                            int build, const char* wad_name);
const char* vst_mod_hotfix_dir(void);
int vst_mod_hotfix_ready(void);
int vst_chart_verify(const char* zip, const char* sha);
char* vst_mod_get_capabilities_json(void);
char* vst_mod_get_health_json(const char* mods_root_dir,
                              const char* platform,
                              int hook_installed,
                              int modded_wad_loaded);

// Safe-mode circuit breaker API
// Called from native boot hook BEFORE libyoyo loads game.droid / game.ios.
// Writes active_wad_out (up to out_cap bytes) and returns:
//   1 = load modded WAD at active_wad_out (boot_pending now armed)
//   0 = load stock WAD (no code mods active)
//  -1 = SAFE MODE TRIGGERED (previous launch crashed -> reverted to stock!)
int vst_mod_safemode_begin_boot(const char* mods_root_dir,
                                const char* wad_filename,
                                char* active_wad_out,
                                int out_cap);

int vst_mod_safemode_mark_ok(const char* mods_root_dir);
char* vst_mod_safemode_get_alert(const char* mods_root_dir);
void vst_mod_safemode_clear_alert(const char* mods_root_dir);

void vst_mod_free_str(char* s);

#ifdef __cplusplus
}
#endif
