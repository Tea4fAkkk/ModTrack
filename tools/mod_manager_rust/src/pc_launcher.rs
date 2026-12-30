//! Compatibility launcher for older Mod Manager shortcuts.
#![windows_subsystem = "windows"]
use std::{
    env,
    ffi::OsStr,
    os::windows::{ffi::OsStrExt, process::CommandExt},
    process::{self, Command},
};
fn wide(s: &str) -> Vec<u16> {
    OsStr::new(s).encode_wide().chain(Some(0)).collect()
}
#[link(name = "user32")]
extern "system" {
    fn MessageBoxW(hwnd: usize, text: *const u16, title: *const u16, flags: u32) -> i32;
}
fn launch(check: bool) -> Result<(), String> {
    let exe = env::current_exe().map_err(|e| e.to_string())?;
    let here = exe.parent().ok_or("找不到程序目录")?;
    let app = here.join("../../releases/ModTrack/1.0.0-rc1/ModTrack/ModTrack.exe");
    if !app.is_file() {
        return Err("未找到 ModTrack，请解压完整发行包后打开 ModTrack.exe。".into());
    }
    if check {
        return Ok(());
    }
    Command::new(&app)
        .current_dir(app.parent().unwrap())
        .creation_flags(0x08000000)
        .spawn()
        .map_err(|e| format!("无法启动 ModTrack。{e}"))?;
    Ok(())
}
fn main() {
    let check = env::args_os().any(|a| a == "--check");
    if let Err(message) = launch(check) {
        if !check {
            unsafe {
                MessageBoxW(0, wide(&message).as_ptr(), wide("ModTrack").as_ptr(), 16);
            }
        }
        process::exit(1)
    }
}
