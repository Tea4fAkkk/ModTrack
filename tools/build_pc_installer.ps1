param(
 [string]$BuildRoot=$env:TEMP,
 [string]$Llvm=$env:VST_LLVM,
 [string]$Zlib=$env:VST_ZLIB,
 [string]$Runtime=$env:VST_RUNTIME)
$ErrorActionPreference='Stop'
if (-not $Llvm -or -not (Test-Path $Llvm)) { throw "Specify -Llvm <path-to-llvm-mingw> or set VST_LLVM" }
if (-not $Zlib -or -not (Test-Path $Zlib)) { throw "Specify -Zlib <path-to-zlib-src> or set VST_ZLIB" }
if (-not $Runtime -or -not (Test-Path $Runtime)) { throw "Specify -Runtime <path-to-gm-runtime> or set VST_RUNTIME" }
$rust=(Get-Command rustc -ErrorAction Stop).Source
$c="$Llvm\bin"
$env:PATH="$c;$env:PATH"
$out=$PSScriptRoot
$n=(Resolve-Path "$PSScriptRoot\..\native\vst_mod_core").Path
$b=Join-Path $BuildRoot "vst-pc-native"
New-Item -ItemType Directory -Path $b -Force | Out-Null
function Test-BuildExit { if ($LASTEXITCODE -ne 0) {throw "Build failed ($LASTEXITCODE)"} }
Push-Location $b
try {
  $env:VST_LLVM=$Llvm
  $env:VST_RUNTIME=$Runtime
  $env:VST_PC_BUILD=$b
  $builtins=Get-ChildItem "$Llvm\lib\clang\*\lib\windows\libclang_rt.builtins-x86_64.a" | Select-Object -Last 1
  Copy-Item $builtins.FullName "$b\libgcc.a" -Force
  Copy-Item "$Llvm\x86_64-w64-mingw32\lib\libunwind.a" "$b\libgcc_eh.a" -Force
  @'
import os,sys,subprocess
from pathlib import Path
root=Path(os.environ["VST_LLVM"])
args=[a for a in sys.argv[1:] if a!="-l:libpthread.a"]
raise SystemExit(subprocess.call([root/"bin/x86_64-w64-mingw32-clang.exe","-rtlib=compiler-rt","-unwindlib=libunwind","-L"+os.environ["VST_PC_BUILD"],"-L"+str(root/"x86_64-w64-mingw32/lib"),*args,"-lmingw32","-lmingwex","-lmsvcrt","-lwinpthread","-lunwind","-lkernel32","-luser32","-lws2_32","-lntdll"]))
'@ | Set-Content "$b\link.py" -Encoding ascii
  @('@echo off','py -3 -B "%~dp0link.py" %*') | Set-Content "$b\llvm-link.cmd" -Encoding ascii
  & $rust --edition=2021 -C "linker=$b\llvm-link.cmd" -C opt-level=3 -C strip=symbols -C panic=abort "$out\mod_manager_rust\src\pc_form.rs" -o "$b\vst_pc_form.exe"
  Test-BuildExit
  & $rust --edition=2021 -C "linker=$b\llvm-link.cmd" -C opt-level=3 -C strip=symbols -C panic=abort "$out\mod_manager_rust\src\pc_launcher.rs" -o "$b\VividModManager.exe"
  Test-BuildExit
  @'
import os
from pathlib import Path
import re
rt=Path(os.environ['VST_RUNTIME'])
f=(rt/'fnames').read_text('utf-8-sig',errors='replace')
names=set(re.findall(r'^([a-zA-Z_]\w*)\(',f,re.M))
runner=(rt/'windows/x64/Runner.exe').read_bytes()
verified={x.decode() for x in re.findall(rb'(?<=\x00)[a-zA-Z_]\w*(?=\x00)',runner)}
Path('pc_functions.inc').write_text(''.join('"'+i+'",\n' for i in sorted(names&verified)))
'@ | py -3 -B -
  Test-BuildExit
  $objects=@()
  foreach ($file in 'adler32','compress','crc32','deflate','infback','inffast','inflate','inftrees','trees','uncompr','zutil') {
    & "$c\clang.exe" -O2 -c "$Zlib\$file.c" -o "$file.o"
    Test-BuildExit
    $objects+="$file.o"
  }
  & "$c\llvm-ar.exe" rcs "$b\libz.a" @objects
  Test-BuildExit
  & "$c\clang++.exe" -std=c++17 -O2 -DVST_PC_PREFIX -I "$b" -I "$Zlib" "$n\vst_form_patcher.cpp" "$n\vst_gml_compiler.cpp" "$n\vst_zip_json.cpp" "$n\vst_mod_api.cpp" "$n\vst_mod_cli.cpp" "$b\libz.a" -static -s -o "$b\vst_mod_cli_pc.exe"
  Test-BuildExit
  & "$b\vst_mod_cli_pc.exe" selftest
  Test-BuildExit
  foreach ($exe in 'VividModManager.exe','vst_pc_form.exe','vst_mod_cli_pc.exe') {
    Copy-Item -LiteralPath "$b\$exe" -Destination "$out\$exe" -Force
    Get-FileHash "$out\$exe"
  }
} finally {Pop-Location}
