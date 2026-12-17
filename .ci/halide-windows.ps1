$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

# the LLVM wheel and the generators use the x64 MSVC ABI on both Windows runners
$vs = & "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
& "$vs/Common7/Tools/Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation

$workspace = $env:GITHUB_WORKSPACE.Replace('\', '/')
$halide = "$workspace/halide"
$generators = "$workspace/generators"
if (!(Test-Path "$halide/lib/cmake/Halide/HalideConfig.cmake")) {
    cmake -P "$PSScriptRoot/build-halide.cmake" $halide
}

cmake -G Ninja -S "$PSScriptRoot/../src/halide/generators" -B $generators "-DHalide_ROOT=$halide" -DCMAKE_BUILD_TYPE=Release
cmake --build $generators

$arch = if ($env:RUNNER_ARCH -eq 'ARM64') { 'arm' } else { 'x86' }
"ECO=$env:ECO -DHalide_ROOT=$halide -Ddarktable-halide_generators_DIR=$generators/cmake -DHalide_CMAKE_TARGET=$arch-64-windows -DHalide_TARGET=cmake" >> $env:GITHUB_ENV
