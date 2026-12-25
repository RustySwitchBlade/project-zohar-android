<#
.SYNOPSIS
    Builds Project Zohar for Android (arm64): the native libraries with CMake and the NDK, then the
    package with Gradle.

.DESCRIPTION
    1. Configures and builds the target "zohar" (libmain.so) and SDL (libSDL3.so) in build/android-arm64.
    2. Puts the two libraries into app/src/main/jniLibs/arm64-v8a.
    3. Puts the program's own files into app/src/main/assets/zohar: the interface language files, the
       launcher's documents and fonts, the project data packs, and the list manifest.txt that the
       program unpacks them by on the device (base/infra/platform/zp.cpp).
    4. Builds the package with Gradle: app/build/outputs/apk/debug/app-debug.apk.

    Needs CMake 3.25+, Ninja, a JDK 17, and the Android SDK with the NDK, a platform and build tools.

.PARAMETER ProgramDir
    The folder of a build or a release of the program for this computer. Its project data packs
    (x1.project.zpk and the others) go into the package: a build for Android cannot run the tool that
    writes them. Without it the package has none, and a game session reports their absence.

.PARAMETER Install
    Installs the package on the connected device afterwards (adb install -r), keeping its data.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File android\build.ps1 -ProgramDir C:\Games\zohar-0.1.1 -Install
#>
param(
    [string]$Sdk = $(if ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { "$env:LOCALAPPDATA\Android\Sdk" }),
    [string]$NdkVersion = '27.2.12479018',
    [string]$BuildType = 'RelWithDebInfo',
    [string]$ProgramDir = '',
    [switch]$SkipNative,
    [switch]$SkipPackage,
    [switch]$Install
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build\android-arm64'
$ndk = Join-Path $Sdk "ndk\$NdkVersion"
$app = Join-Path $PSScriptRoot 'app\src\main'

function Invoke-Checked {
    param([string]$What, [scriptblock]$Command)
    & $Command
    if ($LASTEXITCODE -ne 0) { throw "$What failed with status $LASTEXITCODE" }
}

if (-not (Test-Path "$ndk\build\cmake\android.toolchain.cmake")) {
    throw "The NDK $NdkVersion is not in $Sdk\ndk. Install it with the SDK manager, or give -Sdk and -NdkVersion."
}

# ---- 1. The native libraries -------------------------------------------------------------------
if (-not $SkipNative) {
    $cache = @()
    if ($env:ZOHAR_DEP_CACHE) { $cache = @("-DZOHAR_DEP_CACHE=$($env:ZOHAR_DEP_CACHE)") }
    if (-not (Test-Path "$build\build.ninja")) {
        Invoke-Checked 'The CMake configure step' {
            cmake -S $root -B $build -G Ninja `
                "-DCMAKE_TOOLCHAIN_FILE=$ndk\build\cmake\android.toolchain.cmake" `
                -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON `
                "-DCMAKE_BUILD_TYPE=$BuildType" -DZOHAR_BUILD_TESTS=OFF -DZOHAR_SYSTEM_SDL=OFF @cache
        }
    } elseif (-not (Select-String -Quiet -Path "$build\CMakeCache.txt" -Pattern '^_ffmpeg_avformat:FILEPATH=.*\.so')) {
        # The movie decoding library may have been put there since then: only a new configuration finds it.
        Invoke-Checked 'The CMake configure step' { cmake $build @cache }
    }
    Invoke-Checked 'The native build' { cmake --build $build --target zohar zohar_achievements }
}

# ---- 2. The libraries of the package -------------------------------------------------------------
$libs = Join-Path $app 'jniLibs\arm64-v8a'
New-Item -ItemType Directory -Force $libs | Out-Null
$main = Join-Path $build 'app\libmain.so'
$sdl = Get-ChildItem (Join-Path $build '_deps\sdl3-build') -Filter 'libSDL3.so' -Recurse -ErrorAction SilentlyContinue |
    Select-Object -First 1
if (-not (Test-Path $main)) { throw "The native build left no $main" }
if (-not $sdl) { throw "The native build left no libSDL3.so below $build\_deps\sdl3-build" }
Remove-Item (Join-Path $libs '*.so') -Force -ErrorAction SilentlyContinue
Copy-Item $main $libs -Force
Copy-Item $sdl.FullName $libs -Force
Copy-Item (Join-Path $build 'app\libzohar-achievements.so') $libs -Force
# The movie decoding library, when the program was built with it. android/build_ffmpeg.sh makes it, on Linux.
$found = Select-String -Path (Join-Path $build 'CMakeCache.txt') -Pattern '^_ffmpeg_avformat:FILEPATH=(.+)$' |
    Select-Object -First 1
$movies = if ($found) { $found.Matches[0].Groups[1].Value } else { '' }
if ($movies -and (Test-Path $movies)) {
    foreach ($name in 'avformat', 'avcodec', 'swresample', 'avutil') {
        Copy-Item (Join-Path (Split-Path $movies) "lib$name.so") $libs -Force
    }
} else {
    Write-Warning 'The program was built without the movie decoding library: it skips the movies (android/README.md, Building).'
}

# ---- 3. The program's own files ------------------------------------------------------------------
$assets = Join-Path $app 'assets\zohar'
if (Test-Path $assets) { Remove-Item -Recurse -Force $assets }
New-Item -ItemType Directory -Force $assets | Out-Null
Copy-Item (Join-Path $root 'app\lang') (Join-Path $assets 'lang') -Recurse
Copy-Item (Join-Path $root 'app\ui') (Join-Path $assets 'ui') -Recurse
$packs = @()
if ($ProgramDir) {
    $packs = @(Get-ChildItem $ProgramDir -Filter '*.project.zpk' -ErrorAction SilentlyContinue)
    foreach ($pack in $packs) { Copy-Item $pack.FullName $assets -Force }
}
if ($packs.Count -eq 0) {
    Write-Warning 'No project data packs (*.project.zpk) go into the package: give -ProgramDir with the folder of the program for this computer. The launcher opens without them; a game session reports that its pack is missing.'
}
# The list: a first line that changes when any file does, then one file per line. The program on the
# device writes the files out again when the list differs from the one it wrote them by.
$files = @(Get-ChildItem $assets -Recurse -File | Sort-Object FullName)
$sha = [System.Security.Cryptography.SHA256]::Create()
$lines = New-Object System.Collections.Generic.List[string]
$digest = New-Object System.Text.StringBuilder
foreach ($file in $files) {
    $name = $file.FullName.Substring($assets.Length + 1).Replace('\', '/')
    $hash = [BitConverter]::ToString($sha.ComputeHash([IO.File]::ReadAllBytes($file.FullName))).Replace('-', '')
    [void]$digest.Append("$name $hash`n")
    $lines.Add($name)
}
$all = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($digest.ToString()))).Replace('-', '').Substring(0, 16)
$text = "zohar-android $all`n" + ($lines -join "`n") + "`n"
[IO.File]::WriteAllText((Join-Path $assets 'manifest.txt'), $text, (New-Object System.Text.UTF8Encoding($false)))
Write-Host "Staged $($files.Count) program files ($($packs.Count) project packs), list $all"

if ($SkipPackage) { return }

# ---- 4. The package ------------------------------------------------------------------------------
# Gradle downloads itself and the build plugin on its first run. Java brings a list of certificate
# authorities of its own; with the list of Windows instead, the downloads also pass a virus scanner or
# a proxy that reads secure connections under a certificate Windows was given for it. For this run only.
if (-not $env:JAVA_TOOL_OPTIONS) {
    $env:JAVA_TOOL_OPTIONS = '-Djavax.net.ssl.trustStoreType=Windows-ROOT'
}
[IO.File]::WriteAllText((Join-Path $PSScriptRoot 'local.properties'), "sdk.dir=$($Sdk.Replace('\', '/'))`n",
    (New-Object System.Text.UTF8Encoding($false)))
Push-Location $PSScriptRoot
try {
    Invoke-Checked 'The Gradle build' { & .\gradlew.bat --console=plain assembleDebug }
} finally {
    Pop-Location
}
$apk = Join-Path $PSScriptRoot 'app\build\outputs\apk\debug\app-debug.apk'
Write-Host "Package: $apk ($([math]::Round((Get-Item $apk).Length / 1MB, 1)) MB)"

if ($Install) {
    Invoke-Checked 'The installation' { adb install -r $apk }
}
