# Makes the setup download for players: VampireRainSetup.exe and what it needs
# to build the game from a disc image on a PC with nothing else installed.
#
#   powershell -ExecutionPolicy Bypass -File .\make_setup.ps1 -Version 0.3.0
#
# Creates dist\VampireRainRecomp-Setup-<version>.zip. Run build.ps1 first: this
# uses the source it downloads to deps\ and the decrypted executable in work\.
# (The executable is only used to generate the headers this project's own code
# is compiled against. No game code goes into the download.)
param(
    [Parameter(Mandatory = $true)][ValidatePattern('^\d+\.\d+\.\d+$')][string]$Version
)

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"  # downloads are very slow with it
$root = $PSScriptRoot
$deps = Join-Path $root "deps"
$dist = Join-Path $root "dist"
$build = Join-Path $dist "setup_build"
$name = "VampireRainRecomp-Setup-$Version"
$stage = Join-Path $dist $name
$files = Join-Path $stage "setup_files"

function Step($text) { Write-Host $text -ForegroundColor Cyan }
function Run($exe, [string[]]$arguments, $what) {
    # (Windows PowerShell turns a program's warnings into script errors otherwise.)
    $old = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    $output = & $exe @arguments 2>&1 | ForEach-Object { "$_" }
    $code = $LASTEXITCODE
    $ErrorActionPreference = $old
    if ($code -ne 0) {
        $output | Select-Object -Last 40 | Write-Host
        throw "$what failed (exit code $code)"
    }
}
# Forward slashes, for CMake.
function Slashes($path) { $path.Replace("\", "/") }
function NewDir($path) { New-Item -ItemType Directory -Force $path | Out-Null }

foreach ($needed in "deps\XenonRecomp\XenonUtils\ppc_context.h", "deps\FFmpeg\libavcodec\wmaprodec.c", "deps\imgui\imgui.cpp", "work\default_dec.xex") {
    if (-not (Test-Path (Join-Path $root $needed))) { throw "$needed is missing. Run build.ps1 first." }
}
# Windows' own tar, which handles zips (Git's, if it is first on PATH, doesn't).
$tar = Join-Path $env:SystemRoot "System32\tar.exe"
foreach ($tool in "cmake", "ninja", $tar) {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool was not found. Install it and put it on PATH." }
}

# ---------------------------------------------------------------------------
Step "[1/5] Compiler and shader compiler"
# ---------------------------------------------------------------------------
# Pinned, and checked against these hashes.
$downloads = @(
    @{ Dir = "llvm-mingw"; Url = "https://github.com/mstorsjo/llvm-mingw/releases/download/20261104/llvm-mingw-20261104-ucrt-x86_64.zip"
       Sha256 = "552191b5754c49a5a20723276a6fc56541ea1922c4c50b7b669022333fc1b40f"; Inner = "llvm-mingw-20261104-ucrt-x86_64" },
    @{ Dir = "dxc"; Url = "https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.9.2609/dxc_2026_09_29.zip"
       Sha256 = "ad31b1fc8443175d204f77a611fdb3ef2ec42759bdc2f1167368de24a4a7e7f1"; Inner = "" }
)
NewDir $build
foreach ($d in $downloads) {
    $dir = Join-Path $deps $d.Dir
    $stamp = Join-Path $dir ".sha256"
    if ((Test-Path $stamp) -and (Get-Content $stamp -Raw).Trim() -eq $d.Sha256) { continue }
    $zip = Join-Path $build (Split-Path $d.Url -Leaf)
    if (-not (Test-Path $zip) -or (Get-FileHash $zip -Algorithm SHA256).Hash -ne $d.Sha256) {
        Write-Host "      Downloading $($d.Url)"
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest $d.Url -OutFile $zip -UseBasicParsing
    }
    $hash = (Get-FileHash $zip -Algorithm SHA256).Hash
    if ($hash -ne $d.Sha256) { throw "$zip has the wrong hash ($hash)" }
    $unpacked = Join-Path $build "unpack"
    foreach ($old in $unpacked, $dir) { if (Test-Path $old) { Remove-Item -Recurse -Force $old } }
    NewDir $unpacked
    Run $tar @("-xf", $zip, "-C", $unpacked) "Unpacking $zip"
    $source = $unpacked
    if ($d.Inner) { $source = Join-Path $unpacked $d.Inner }
    Move-Item $source $dir
    Set-Content $stamp $d.Sha256
}
$mingw = Join-Path $deps "llvm-mingw"
$bin = Slashes (Join-Path $mingw "bin")
$common = @("-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=$bin/clang.exe", "-DCMAKE_CXX_COMPILER=$bin/clang++.exe", "-DCMAKE_RC_COMPILER=$bin/llvm-windres.exe")

# ---------------------------------------------------------------------------
Step "[2/5] Setup program, recompiler and disc tool"
# ---------------------------------------------------------------------------
# Each tool says what it is and where it comes from (Properties, Details), and
# keeps its symbols: antivirus programs distrust small unlabelled, stripped
# programs, and Defender blocked 0.3.1's XenonRecomp.exe by mistake.
# The manifest makes the tools take UTF-8 file names, so any folder works.
function ToolResource($tool, $description, $copyright) {
    $rc = Join-Path $build "$tool.rc"
    Set-Content $rc -Encoding ASCII -Value @"
1 24 "$(Slashes (Join-Path $root "tools\setup\tools.manifest"))"
1 VERSIONINFO
FILEVERSION $($Version.Replace(".", ",")),0
PRODUCTVERSION $($Version.Replace(".", ",")),0
FILEOS 0x40004
FILETYPE 0x1
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904b0"
    BEGIN
      VALUE "CompanyName", "VampireRainRecomp project"
      VALUE "FileDescription", "$description"
      VALUE "FileVersion", "$Version"
      VALUE "InternalName", "$tool"
      VALUE "LegalCopyright", "$copyright"
      VALUE "OriginalFilename", "$tool.exe"
      VALUE "ProductName", "VampireRainRecomp"
      VALUE "ProductVersion", "$Version"
      VALUE "Comments", "Built from https://github.com/Fuzzret/VampireRainPC"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
"@
    Run "$bin/llvm-windres.exe" @($rc, "-O", "coff", "-o", (Join-Path $build "$tool.o")) "Making the details of $tool"
    # (No quotes in CMAKE_EXE_LINKER_FLAGS: a relative path avoids spaces.)
    "-DCMAKE_EXE_LINKER_FLAGS=-static ../$tool.o"
}
$xrFlags = ToolResource "XenonRecomp" "XenonRecomp - Xbox 360 code recompiler" "MIT license. https://github.com/hedge-dev/XenonRecomp"
$toolFlags = ToolResource "vr_tool" "VampireRainRecomp disc image and game file tool" "See setup_files/licenses"

$xrSource = Slashes (Join-Path $deps "XenonRecomp")
Run cmake (@("-S", $xrSource, "-B", "$build\xr", "-DCMAKE_CXX_FLAGS=-include cstdlib", "-DCMAKE_EXE_LINKER_FLAGS=-static") + $common) "Configuring XenonRecomp"
Run cmake @("$build\xr", $xrFlags) "Configuring XenonRecomp"
Run ninja @("-C", "$build\xr", "XenonRecomp") "Building XenonRecomp"
Run cmake (@("-S", (Join-Path $root "tools\vr_tool"), "-B", "$build\tool", "-DXENONRECOMP_DIR=$xrSource", "-DCMAKE_EXE_LINKER_FLAGS=-static") + $common) "Configuring vr_tool"
Run cmake @("$build\tool", $toolFlags) "Configuring vr_tool"
Run ninja @("-C", "$build\tool") "Building vr_tool"
Run cmake (@("-S", (Join-Path $root "tools\setup"), "-B", "$build\setup", "-DVR_VERSION=$Version") + $common) "Configuring the setup program"
Run ninja @("-C", "$build\setup") "Building the setup program"
$xenonRecomp = Join-Path $build "xr\XenonRecomp\XenonRecomp.exe"
$vrTool = Join-Path $build "tool\vr_tool.exe"

# ---------------------------------------------------------------------------
Step "[3/5] Headers of the recompiled code"
# ---------------------------------------------------------------------------
# Made here the way setup makes them, whatever options build.ps1 last ran with.
$gen = Join-Path $build "gen"
if (Test-Path $gen) { Remove-Item -Recurse -Force $gen }
NewDir "$gen\work"
NewDir "$gen\recomp_out"
Copy-Item (Join-Path $root "work\default_dec.xex") "$gen\work"
Copy-Item (Join-Path $root "config\*.toml") "$gen\work"
Copy-Item (Join-Path $root "deps\XenonRecomp\XenonUtils\ppc_context.h") "$gen\work"
Push-Location $gen
try { Run $xenonRecomp @("work/vampirerain.toml", "work/ppc_context.h") "Recompiling" } finally { Pop-Location }

# ---------------------------------------------------------------------------
Step "[4/5] This project's code, as libraries"
# ---------------------------------------------------------------------------
foreach ($arch in "x86-64-v2", "x86-64-v3") {
    Run cmake (@("-S", (Join-Path $root "runtime"), "-B", "$build\$arch", "-DVR_SETUP_LIBS=ON", "-DVR_VERSION=$Version", "-DVR_ARCH=$arch", "-DCMAKE_EXE_LINKER_FLAGS=-static -s",
                 "-DRECOMP_DIR=$(Slashes "$gen\recomp_out")", "-DXENONRECOMP_DIR=$xrSource",
                 "-DFFMPEG_DIR=$(Slashes (Join-Path $deps 'FFmpeg'))", "-DIMGUI_DIR=$(Slashes (Join-Path $deps 'imgui'))") + $common) "Configuring the runtime"
    Run ninja @("-C", "$build\$arch") "Building the runtime ($arch)"
}

# ---------------------------------------------------------------------------
Step "[5/5] Packing"
# ---------------------------------------------------------------------------
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
foreach ($d in "config", "dxc", "include", "lib", "licenses", "res", "tools") { NewDir (Join-Path $files $d) }
Copy-Item "$build\setup\VampireRainSetup.exe" $stage
(Get-Content (Join-Path $root "tools\setup\README.txt") -Raw).Replace("@VERSION@", $Version) | Set-Content "$stage\README.txt" -Encoding ASCII -NoNewline
Copy-Item $xenonRecomp, $vrTool, "$build\x86-64-v2\VampireRainRelay.exe" "$files\tools"
Copy-Item (Join-Path $root "config\*.toml") "$files\config"
Copy-Item (Join-Path $root "tools\setup\game.manifest") "$files\res"
Copy-Item (Join-Path $root "README.md") $files
Copy-Item (Join-Path $deps "dxc\bin\x64\dxcompiler.dll"), (Join-Path $deps "dxc\bin\x64\dxil.dll") "$files\dxc"
foreach ($arch in "x86-64-v2", "x86-64-v3") {
    NewDir "$files\lib\$arch"
    foreach ($lib in "libvr_runtime.a", "libimgui.a", "libffmpeg_xma.a") { Copy-Item "$build\$arch\$lib" "$files\lib\$arch" }
}
# Windows libraries to link, as in runtime\CMakeLists.txt.
$systemLibs = "xinput9_1_0 user32 gdi32 d3d12 dxgi d3dcompiler_47 dwmapi xaudio2_9 ole32 oleaut32 ws2_32 winmm windowscodecs synchronization comctl32 comdlg32 shell32 bcrypt uuid dxguid ksguid winhttp"
Set-Content "$files\lib\link.txt" (($systemLibs -split " " | ForEach-Object { "-l$_" }) -join "`n") -Encoding ASCII
Copy-Item (Join-Path $root "runtime\src\guest_checks.h"), "$gen\work\ppc_context.h" "$files\include"
foreach ($header in "ppc_config.h", "ppc_context.h", "ppc_recomp_shared.h") {
    Set-Content "$files\include\$header.sha1" (Get-FileHash "$gen\recomp_out\$header" -Algorithm SHA1).Hash.ToLower() -Encoding ASCII
}
Copy-Item (Join-Path $deps "XenonRecomp\thirdparty\simde") "$files\include\simde" -Recurse
Remove-Item -Recurse -Force "$files\include\simde\.git" -ErrorAction SilentlyContinue

# The compiler, without what setup doesn't use (other processors, the
# debugger, code checkers): about a fifth of its size.
$to = Join-Path $files "llvm-mingw"
NewDir "$to\bin"
foreach ($f in "clang.exe", "clang++.exe", "clang-[0-9]*.exe", "clang-target-wrapper.exe", "ld.lld.exe", "llvm-windres.exe", "llvm-wrapper.exe", "libLLVM-*.dll", "libclang-cpp.dll",
               "libc++.dll", "libunwind.dll", "libwinpthread-1.dll", "*.cfg") {
    Copy-Item "$mingw\bin\$f" "$to\bin"
}
Copy-Item "$mingw\LICENSE.TXT" $to
Copy-Item "$mingw\include" $to -Recurse
Get-ChildItem "$to\include" -Recurse -Filter "*.idl" | Remove-Item -Force
$resources = (Get-ChildItem "$mingw\lib\clang" -Directory | Select-Object -First 1).Name
NewDir "$to\lib\clang\$resources\lib\windows"
Copy-Item "$mingw\lib\clang\$resources\include" "$to\lib\clang\$resources" -Recurse
Copy-Item "$mingw\lib\clang\$resources\lib\windows\*builtins-x86_64*" "$to\lib\clang\$resources\lib\windows"
NewDir "$to\x86_64-w64-mingw32"
Copy-Item "$mingw\x86_64-w64-mingw32\lib" "$to\x86_64-w64-mingw32" -Recurse
if (Test-Path "$mingw\x86_64-w64-mingw32\include") { Copy-Item "$mingw\x86_64-w64-mingw32\include" "$to\x86_64-w64-mingw32" -Recurse }

$licenses = [ordered]@{
    "VampireRainRecomp.txt" = "LICENSE"
    "Xenia.txt" = "runtime\third_party\xenia\LICENSE"
    "XenonRecomp.txt" = "deps\XenonRecomp\LICENSE.md"
    "FFmpeg-LGPL-2.1.txt" = "deps\FFmpeg\COPYING.LGPLv2.1"
    "DearImGui.txt" = "deps\imgui\LICENSE.txt"
    "simde.txt" = "deps\XenonRecomp\thirdparty\simde\COPYING"
    "fmt.txt" = "deps\XenonRecomp\thirdparty\fmt\LICENSE"
    "tomlplusplus.txt" = "deps\XenonRecomp\thirdparty\tomlplusplus\LICENSE"
    "xxHash.txt" = "deps\XenonRecomp\thirdparty\xxHash\LICENSE"
    "tiny-AES-c.txt" = "deps\XenonRecomp\thirdparty\tiny-AES-c\unlicense.txt"
    "libmspack-LGPL-2.1.txt" = "deps\XenonRecomp\thirdparty\libmspack\libmspack\COPYING.LIB"
    "DXC-LLVM.txt" = "deps\dxc\LICENSE-LLVM.txt"
    "DXC-Microsoft.txt" = "deps\dxc\LICENSE-MS.txt"
    "DXC-MIT.txt" = "deps\dxc\LICENCE-MIT.txt"
    "llvm-mingw.txt" = "deps\llvm-mingw\LICENSE.TXT"
}
foreach ($l in $licenses.GetEnumerator()) { Copy-Item (Join-Path $root $l.Value) (Join-Path "$files\licenses" $l.Key) }
function Commit($repo) { (& git -C (Join-Path $deps $repo) rev-parse HEAD).Trim() }
Set-Content "$files\licenses\README.txt" -Encoding ASCII -Value @"
Third-party software in this download:

- llvm-mingw 20261104 (Clang, LLD, libc++, MinGW-w64): the compiler in setup_files\llvm-mingw.
  https://github.com/mstorsjo/llvm-mingw
- DirectX Shader Compiler v1.9.2609: dxcompiler.dll and dxil.dll.
  https://github.com/microsoft/DirectXShaderCompiler
- XenonRecomp (MIT), at commit $(Commit "XenonRecomp"), with this project's
  patches\xenonrecomp.patch. It and vr_tool.exe contain fmt, toml++, xxHash, tiny-AES-c
  and libmspack (LGPL 2.1). https://github.com/hedge-dev/XenonRecomp
- simde (MIT): headers in include\simde.
- Xenia's GPU definitions and shader interpreter (BSD), inside libvr_runtime.a.
- Dear ImGui (MIT), libimgui.a. https://github.com/ocornut/imgui
- FFmpeg (LGPL 2.1), Xenia's fork with the XMA decoder: libffmpeg_xma.a, from
  https://github.com/xenia-project/FFmpeg at commit $(Commit "FFmpeg").

This project's source, with the scripts that build all of this, is at
https://github.com/Fuzzret/VampireRainPC (version $Version). To use a changed version of an
LGPL library, replace its .a file in setup_files\lib and run setup again.
"@

# Safety check: nothing from the game. Every program and library in here was
# made or downloaded above; anything else unexpected stops the packing.
$blocked = ".xex", ".iso", ".ico", ".dds", ".png", ".ppm", ".log", ".cso", ".vrs", ".vrp", ".wav", ".opb", ".dpb", ".tpb"
$bad = Get-ChildItem $stage -Recurse -File | Where-Object { $blocked -contains $_.Extension.ToLower() -or $_.Name -like "ppc_recomp*.cpp" -or $_.Name -like "ppc_func_mapping*" -or $_.Name -eq "VampireRain.exe" }
if ($bad) { throw "Not packing, these files don't belong in the download:`n  " + (($bad | ForEach-Object { $_.FullName }) -join "`n  ") }

# Would Windows Defender stop players? (Only reports: nothing is quarantined.
# Its answer can change later, so this doesn't replace sending the files to
# https://www.microsoft.com/wdsi/filesubmission.)
$defender = Get-ChildItem "$env:ProgramData\Microsoft\Windows Defender\Platform\*\MpCmdRun.exe" -ErrorAction SilentlyContinue |
    Sort-Object FullName | Select-Object -Last 1 -ExpandProperty FullName
if (-not $defender) { $defender = "$env:ProgramFiles\Windows Defender\MpCmdRun.exe" }
if (Test-Path $defender) {
    foreach ($exe in @("$stage\VampireRainSetup.exe") + @(Get-ChildItem "$files\tools\*.exe" | ForEach-Object { $_.FullName })) {
        $report = & $defender -Scan -ScanType 3 -File $exe -DisableRemediation
        if ($LASTEXITCODE -eq 0) { Write-Host "      Defender: $(Split-Path $exe -Leaf) is fine" }
        elseif ($report -match "Threat  ") { throw "Not packing: Windows Defender flags $exe`n$(($report -match 'Threat  ') -join "`n")" }
        else { Write-Warning "Defender couldn't scan $exe (code $LASTEXITCODE)" }
    }
}
else { Write-Warning "Windows Defender wasn't found: the programs weren't scanned." }

$zip = Join-Path $dist "$name.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
Run $tar @("-a", "-cf", $zip, "-C", $dist, $name) "Packing"
Write-Host ("Made {0} ({1:N0} MB)" -f $zip, ((Get-Item $zip).Length / 1MB))
Write-Host "SHA-256: $((Get-FileHash $zip -Algorithm SHA256).Hash.ToLower())"
Write-Host "To test it, run $stage\VampireRainSetup.exe. The folder $build can be deleted."
