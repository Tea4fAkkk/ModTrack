param([string]$OutDir = (Join-Path $PSScriptRoot "dist"))
$ErrorActionPreference = "Stop"
$cargo = (Get-Command cargo -ErrorAction Stop).Source
& $cargo fmt --manifest-path "$PSScriptRoot\Cargo.toml"
& $cargo build --release --manifest-path "$PSScriptRoot\Cargo.toml"
if ($LASTEXITCODE -ne 0) {
    throw "Rust build failed. Windows requires MSVC Build Tools or LLVM-MinGW."
}
New-Item -ItemType Directory -Force $OutDir | Out-Null
$targetDir = if ($env:CARGO_TARGET_DIR) { $env:CARGO_TARGET_DIR } else { Join-Path $PSScriptRoot "target" }
Copy-Item "$targetDir\release\vividstasis-mod-manager.exe" "$OutDir\vividstasis-mod-manager-rust.exe" -Force
Get-Item "$OutDir\vividstasis-mod-manager-rust.exe" | Select-Object FullName,Length
