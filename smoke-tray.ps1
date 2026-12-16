# Windows only: checks the tray app's lifetime and dialogs, then saves a picture of the screen.
# SPDX-License-Identifier: GPL-2.0-or-later
$ErrorActionPreference = 'Stop'
$exe = "$PSScriptRoot\build\PatternAgents Link Helper.exe"
$port = 21808

Add-Type @'
using System; using System.Text; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class Win {
  delegate bool Each(IntPtr window, IntPtr data);
  [DllImport("user32.dll")] static extern bool EnumWindows(Each each, IntPtr data);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr w, StringBuilder s, int n);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr w);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr w, out uint pid);
  [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr w, uint message, IntPtr a, IntPtr b);
  public static IntPtr Find(int pid, string name, bool visible) {
    IntPtr found = IntPtr.Zero;
    EnumWindows((w, d) => {
      uint owner; GetWindowThreadProcessId(w, out owner);
      var s = new StringBuilder(99); GetClassNameW(w, s, 99);
      if (owner == pid && s.ToString() == name && IsWindowVisible(w) == visible) { found = w; return false; }
      return true;
    }, IntPtr.Zero);
    return found;
  }
}
'@

function Wait-For([scriptblock]$Check, [string]$What) {
  for ($i = 0; $i -lt 100; $i++) { $value = & $Check; if ($value) { return $value }; Start-Sleep -Milliseconds 100 }
  throw "Timed out: $What"
}
function Start-Helper([string[]]$Options = @()) {
  $process = Start-Process $exe (@('--port', $port, '--offline') + $Options) -PassThru
  $null = $process.Handle # Keeps ExitCode readable.
  $process
}
function Wait-Listening { Wait-For { Get-NetTCPConnection -State Listen -LocalPort $port -ErrorAction SilentlyContinue } 'listening' }
function Find-Tray($process) { Wait-For { $w = [Win]::Find($process.Id, 'PatternAgentsLinkHelper', $false); if ($w -ne [IntPtr]::Zero) { $w } } 'tray window' }
function Find-Dialog($process) { Wait-For { $w = [Win]::Find($process.Id, '#32770', $true); if ($w -ne [IntPtr]::Zero) { $w } } 'visible dialog' }
function Stop-WithMenu($process) {
  $null = [Win]::PostMessageW((Find-Tray $process), 0x0111, [IntPtr]101, [IntPtr]::Zero) # The Quit command.
  if (-not $process.WaitForExit(5000)) { throw 'Quit did not end the app' }
  if ($process.ExitCode -ne 0) { throw "Quit ended with exit code $($process.ExitCode)" }
}

$started = @()
try {
  $first = Start-Helper; $started += $first
  $listen = Wait-Listening
  if ($listen.LocalAddress -ne '127.0.0.1') { throw "Listening on $($listen.LocalAddress)" }
  $null = Find-Dialog $first
  Write-Host 'PASS welcome dialog is shown while the helper is already serving'

  $second = Start-Helper; $started += $second
  $dialog = Find-Dialog $second
  Write-Host 'PASS a second copy shows a dialog'
  Start-Sleep 2
  Add-Type -AssemblyName System.Windows.Forms, System.Drawing
  $bounds = [System.Windows.Forms.SystemInformation]::VirtualScreen
  $bitmap = New-Object System.Drawing.Bitmap $bounds.Width, $bounds.Height
  try {
    [System.Drawing.Graphics]::FromImage($bitmap).CopyFromScreen($bounds.Location, [System.Drawing.Point]::Empty, $bounds.Size)
    $bitmap.Save("$PSScriptRoot\build\tray-smoke.png")
  } catch { Write-Host "No screen picture: $_" }
  $null = [Win]::PostMessageW($dialog, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) # WM_CLOSE
  if (-not $second.WaitForExit(5000)) { throw 'The second copy did not exit after its dialog' }
  if ($second.ExitCode -ne 1) { throw "The second copy exited with $($second.ExitCode)" }

  # Quit from the menu, with the welcome dialog open and a client attached, then start again at once.
  $client = New-Object System.Net.Sockets.TcpClient '127.0.0.1', $port
  Stop-WithMenu $first
  Write-Host 'PASS Quit ends the app'
  $again = Start-Helper @('--no-notice'); $started += $again
  $null = Wait-Listening
  Stop-WithMenu $again
  $client.Dispose()
  Write-Host 'PASS it can be opened again straight after quitting'
} finally {
  $started | Where-Object { -not $_.HasExited } | Stop-Process -Force
}
