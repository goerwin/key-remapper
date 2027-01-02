# Builds and tests the Windows app. Everything goes to build\windows
#   build.ps1 test                       engine and runtime tests
#   build.ps1 app [-Version 1.2.3]       KeyRemapper.exe
#   build.ps1 installer [-Version 1.2.3] the app and its installer, in dist
#   build.ps1 test-config <config.json>  tests of each profile
#   build.ps1 icons                      app.ico from the icons of the Mac app
# It needs the C++ Build Tools, and Inno Setup for the installer:
#   winget install Microsoft.VisualStudio.BuildTools --override "--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
#   winget install JRSoftware.InnoSetup
param(
  [Parameter(Mandatory, Position = 0)][ValidateSet('test', 'app', 'installer', 'test-config', 'icons')][string]$Command,
  [Parameter(Position = 1)][string]$Config,
  [ValidatePattern('^\d+\.\d+\.\d+$')][string]$Version = '0.0.0'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$out = "$root\build\windows"
New-Item -ItemType Directory -Force $out | Out-Null

function Invoke-Checked([string]$exe, [string[]]$arguments) {
  & $exe @arguments
  if ($LASTEXITCODE) { throw "$(Split-Path $exe -Leaf) failed ($LASTEXITCODE)" }
}

# Adds cl and rc to the PATH of this process
function Import-BuildTools {
  if (Get-Command cl -ErrorAction SilentlyContinue) { return }
  $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
  $vs = if (Test-Path $vswhere) {
    & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  }
  if (-not $vs) { throw 'The C++ Build Tools are missing, see the top of this script' }

  $env:Path += ";$(Split-Path $vswhere)"
  cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
    $name, $value = $_ -split '=', 2
    if ($value) { Set-Item "env:$name" $value }
  }
}

# 4244 and 4267 are number conversions of the shared code
$clArguments = '/nologo', '/std:c++17', '/utf-8', '/EHsc', '/O1', '/MT', '/W3',
'/wd4244', '/wd4267', '/DUNICODE', '/D_UNICODE', '/DNOMINMAX'

function Build-Cpp([string]$source, [string]$exe, [string[]]$extra = @()) {
  Import-BuildTools
  Invoke-Checked 'cl' ($clArguments + "/Fo$out\", "/Fe$exe", "$root\$source" + $extra)
}

function Invoke-Tests {
  Import-BuildTools
  # The engine tests find their files next to them
  $builds = @{ 'index.cpp' = "$root\Tests\output.exe"; 'windowsRuntime.cpp' = "$out\runtime-tests.exe" }
  $processes = foreach ($source in $builds.Keys) {
    $arguments = $clArguments + "/Fo`"$out\\`"", "/Fe`"$($builds[$source])`"", "`"$root\Tests\$source`""
    $process = Start-Process cl $arguments -NoNewWindow -PassThru
    $null = $process.Handle # Or it has no ExitCode
    $process
  }
  $processes | Wait-Process
  if ($processes | Where-Object ExitCode) { throw "The tests don't compile" }
  Invoke-Checked "$root\Tests\output.exe"
  Invoke-Checked "$out\runtime-tests.exe" "$root\Windows\symbols.json"
}

function Build-App {
  Import-BuildTools
  @"
#define VERSION "$Version"
#define VERSION_W L"$Version"
#define VERSION_NUMBERS $($Version -replace '\.', ','),0
"@ | Set-Content -Encoding ascii "$out\version.h"

  $interception = "$root\Windows\vendors\interception"
  Invoke-Checked 'rc' '/nologo', '/c65001', "/I$out", "/fo$out\resources.res", "$root\Windows\resources.rc"
  Build-Cpp 'Windows\main.cpp' "$out\KeyRemapper.exe" @("/I$out", "$out\resources.res",
    "$interception\interception.lib", '/link', '/SUBSYSTEM:WINDOWS', '/MANIFEST:NO')
  Copy-Item "$interception\interception.dll" $out
  Write-Host "Built $out\KeyRemapper.exe"
}

function Build-Installer {
  Build-App
  $iscc = "$env:LOCALAPPDATA\Programs", ${env:ProgramFiles(x86)}, $env:ProgramFiles |
    ForEach-Object { Get-Item "$_\Inno Setup 6\ISCC.exe" -ErrorAction SilentlyContinue } |
    Select-Object -First 1
  if (-not $iscc) { throw 'Inno Setup is missing, see the top of this script' }
  Invoke-Checked $iscc.FullName '/Qp', "/DVersion=$Version", "$root\Windows\installer.iss"
}

# An .ico is a header and the PNGs, without the margin that icons have on the Mac.
# The gray one is for when it isn't remapping
function Build-Icons {
  Add-Type -AssemblyName System.Drawing
  $iconset = "$root\KeyRemapper\Assets.xcassets\AppIcon.appiconset"
  $sizes = 16, 20, 24, 32, 48, 64, 256
  $margin = 50

  foreach ($isGray in $false, $true) {
    $source = [Drawing.Image]::FromFile("$iconset\icon_512x512.png")
    $attributes = New-Object Drawing.Imaging.ImageAttributes
    if ($isGray) {
      $matrix = New-Object Drawing.Imaging.ColorMatrix
      foreach ($i in 0..2) { $matrix[0, $i] = 0.3; $matrix[1, $i] = 0.59; $matrix[2, $i] = 0.11 }
      $matrix[3, 3] = 0.6
      $attributes.SetColorMatrix($matrix)
    }

    $pngs = foreach ($size in $sizes) {
      $bitmap = New-Object Drawing.Bitmap $size, $size
      $graphics = [Drawing.Graphics]::FromImage($bitmap)
      $graphics.InterpolationMode = 'HighQualityBicubic'
      $graphics.PixelOffsetMode = 'HighQuality'
      $area = New-Object Drawing.Rectangle 0, 0, $size, $size
      $graphics.DrawImage($source, $area, $margin, $margin, $source.Width - 2 * $margin, $source.Height - 2 * $margin, 'Pixel', $attributes)
      $stream = New-Object IO.MemoryStream
      $bitmap.Save($stream, [Drawing.Imaging.ImageFormat]::Png)
      , $stream.ToArray()
    }

    $name = if ($isGray) { 'app-paused.ico' } else { 'app.ico' }
    $writer = New-Object IO.BinaryWriter ([IO.File]::Create("$root\Windows\$name"))
    foreach ($value in 0, 1, $sizes.Count) { $writer.Write([uint16]$value) }
    $offset = 6 + 16 * $sizes.Count
    for ($i = 0; $i -lt $sizes.Count; $i++) {
      $side = [byte]($sizes[$i] % 256) # 0 is 256
      $writer.Write([byte[]]($side, $side, 0, 0))
      $writer.Write([uint16]1)
      $writer.Write([uint16]32)
      $writer.Write([uint32]$pngs[$i].Length)
      $writer.Write([uint32]$offset)
      $offset += $pngs[$i].Length
    }
    foreach ($png in $pngs) { $writer.Write([byte[]]$png) }
    $writer.Close()
  }
}

switch ($Command) {
  'test' { Invoke-Tests }
  'app' { Build-App }
  'installer' { Build-Installer }
  'icons' { Build-Icons }
  'test-config' {
    Build-Cpp 'Tests\configTests.cpp' "$out\config-tests.exe"
    Invoke-Checked "$out\config-tests.exe" ($Config -replace '\\', '/'), "$root\Windows\symbols.json"
  }
}
