# SPDX-License-Identifier: GPL-2.0-or-later
# Windows build. Needs Git and Visual Studio (or its Build Tools) with "Desktop development with C++".
#   build\link-helper.exe                        terminal version, used by the tests
#   build\PatternAgents Link Helper.exe          tray app
#   dist\PatternAgents-Link-Helper-windows.zip   what people download
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
  & $Program @Arguments
  if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE" }
}

$name = 'PatternAgents Link Helper'
$version = (Get-Content VERSION).Trim()
$commit = (Get-Content LINK_COMMIT).Trim()
$sdk = 'build/ableton-link'
$asio = "$sdk/modules/asio-standalone/include"
New-Item -ItemType Directory -Force build, dist | Out-Null

$fetched = if (Test-Path "$sdk/.git/shallow") { (Get-Content "$sdk/.git/shallow").Trim() }
if ($fetched -ne $commit -or -not (Test-Path "$asio/asio/version.hpp")) {
  Write-Host "Fetching Ableton Link $commit"
  if (Test-Path $sdk) { Remove-Item -Recurse -Force $sdk }
  Invoke-Checked git @('init', '-q', $sdk)
  Invoke-Checked git @('-C', $sdk, 'remote', 'add', 'origin', 'https://github.com/Ableton/link.git')
  Invoke-Checked git @('-C', $sdk, 'fetch', '-q', '--depth', '1', 'origin', $commit)
  Invoke-Checked git @('-C', $sdk, 'checkout', '-q', '--detach', 'FETCH_HEAD')
  Invoke-Checked git @('-C', $sdk, 'submodule', 'update', '-q', '--init', '--depth', '1', 'modules/asio-standalone')
}

# Use the x64 compiler environment of the newest Visual Studio.
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$studio = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $studio) { throw 'Visual Studio with the C++ x64 tools was not found' }
cmd /c "`"$studio\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
  if ($_ -match '^([^=]+)=(.*)$') { Set-Item -LiteralPath "env:$($Matches[1])" $Matches[2] }
}

# These definitions mirror the SDK's cmake_include/*.cmake; recheck them when moving the pin.
$asioVersion = [int](Select-String -Path "$asio/asio/version.hpp" -Pattern '^#define ASIO_VERSION (\d+)').Matches[0].Groups[1].Value
$namespace = 'link_asio_{0}_{1}_{2}' -f [math]::Floor($asioVersion / 100000), ([math]::Floor($asioVersion / 100) % 1000), ($asioVersion % 100)

# /MT: the C++ runtime is linked in, so nobody needs the Visual C++ redistributable.
$common = @('/nologo', '/std:c++17', '/permissive-', '/utf-8', '/O2', '/MT', '/EHsc', '/W4', '/DNDEBUG', '/D_WIN32_WINNT=0x0A00')
Invoke-Checked cl ($common + @('/c', 'src/protocol.cpp', '/Fobuild/protocol.obj'))
Invoke-Checked cl ($common + @('/c', 'src/server.cpp', '/Fobuild/server.obj', '/bigobj',
    '/DLINK_PLATFORM_WINDOWS=1', '/DINCL_EXTRA_HTON_FUNCTIONS=1', '/DNOMINMAX',
    '/DASIO_STANDALONE=1', '/DASIO_NO_TYPEID=1', "/DASIO_VERSION_NAMESPACE=$namespace",
    '/experimental:external', '/external:W0', "/external:I$sdk/include", "/external:I$asio"))
Invoke-Checked cl ($common + @('/c', 'src/main.cpp', '/Fobuild/main.obj'))
Invoke-Checked cl ($common + @('/c', 'src/app_win.cpp', '/Fobuild/app_win.obj'))
Set-Content build/version.h "#define VERSION_NUMBERS $($version.Replace('.', ',')),0`n#define VERSION_TEXT `"$version`""
Invoke-Checked rc @('/nologo', '/ibuild', '/fobuild/app.res', 'src/app.rc')

$core = @('build/server.obj', 'build/protocol.obj', 'avrt.lib', 'winmm.lib')
Invoke-Checked link (@('/nologo', '/SUBSYSTEM:CONSOLE', '/OUT:build/link-helper.exe', 'build/main.obj') + $core)
Invoke-Checked link (@('/nologo', '/SUBSYSTEM:WINDOWS', '/MANIFEST:NO', "/OUT:build/$name.exe", 'build/app_win.obj', 'build/app.res',
    'user32.lib', 'shell32.lib', 'comctl32.lib', 'advapi32.lib', 'ole32.lib') + $core)

$stage = "build/stage/$name"
$zip = 'dist/PatternAgents-Link-Helper-windows.zip'
$source = (git describe --always --dirty --abbrev=40 --exclude '*')
if (-not $source) { throw 'Cannot name the source commit' }
Remove-Item -Recurse -Force build/stage, $zip -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $stage | Out-Null
Copy-Item "build/$name.exe" $stage
# Notepad on older Windows 10 needs CRLF.
$texts = @{ 'READ ME FIRST.txt' = 'assets/READ-ME-FIRST-windows.txt'; 'LICENSE.txt' = 'LICENSE.md'; 'THIRD-PARTY-NOTICES.txt' = 'THIRD-PARTY-NOTICES.txt' }
foreach ($text in $texts.GetEnumerator()) {
  $content = [IO.File]::ReadAllText("$PSScriptRoot/$($text.Value)") -replace "`r?`n", "`r`n"
  $content = $content.Replace('@BUILD@', "version $version, source commit $source, Link commit $commit")
  [IO.File]::WriteAllText("$PSScriptRoot/$stage/$($text.Key)", $content)
}
Compress-Archive -Path $stage -DestinationPath $zip
Write-Host "Built $zip ($version)"
