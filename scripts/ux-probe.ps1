# ux-probe.ps1 - Programmatic UX verification helper for LitePDF Phase 4
#
# Usage:
#   ux-probe.ps1 capture <output.png>                     - Capture litepdf window
#   ux-probe.ps1 children                                 - List child controls
#   ux-probe.ps1 sendkey <vk_hex>                         - Send WM_KEYDOWN/UP to litepdf (e.g. 0x74 for F5)
#   ux-probe.ps1 mru-read                                 - Read HKCU\Software\LitePDF\MRU entries
#   ux-probe.ps1 mru-write <path1> [path2] ...            - Write entries to MRU (most-recent first)
#   ux-probe.ps1 mru-clear                                - Delete the MRU registry key
#   ux-probe.ps1 file-menu                                - Trigger WM_INITMENUPOPUP, enumerate File submenu items
#   ux-probe.ps1 tab-enum                                 - JSON dump of tab control state (count/active/labels)
#   ux-probe.ps1 find-bar-state                           - JSON dump of find-bar child state (present/visible/counter/rect)
#   ux-probe.ps1 find-open                                - Post WM_COMMAND IDM_FIND (40042) — convenience wrapper
#   ux-probe.ps1 cross-tab-find                           - Post WM_COMMAND IDM_CROSS_TAB_FIND (40045) — show ResultsPanel
#   ux-probe.ps1 results-panel-state                      - JSON dump of ResultsPanel child state (present/visible/rows/rect)
#   ux-probe.ps1 results-query <text>                     - Type <text> into the results panel's query box and post VK_RETURN to it
#   ux-probe.ps1 results-click <row>                     - Click row <row> (0-based, scrolled into view) of the results list
#   ux-probe.ps1 send-cmd <id> [count]                    - Post WM_COMMAND <id> to the main window <count> times (default 1), back to back
#   ux-probe.ps1 canvas-scroll                            - JSON dump of the canvas scrollbar: present/vscroll/min/max/page/pos/client_w/client_h/dpi/wheel_lines
#   ux-probe.ps1 page-box                                 - JSON dump of the status-bar page box: present/text
#   ux-probe.ps1 zoom-readout                             - JSON: present/text of the status bar's zoom readout
#   ux-probe.ps1 page-box-go <n>                         - Type <n> into the page box and post VK_RETURN to it
#   ux-probe.ps1 zoom-box-set <text>                      - Type <text> into the zoom box and post VK_RETURN to it
#   ux-probe.ps1 canvas-wheel <delta> [count]             - Post <count> WM_MOUSEWHEEL (default 1) of <delta> to the canvas centre
#   ux-probe.ps1 canvas-key <vk_hex>                      - Post WM_KEYDOWN/UP <vk_hex> to the canvas (Home/End/PgUp/PgDn are canvas keys)
#   ux-probe.ps1 menu-state <id> [id...]                  - JSON: for each command id, found/grayed/checked in the main menu (after WM_INITMENUPOPUP to its submenu)
#   ux-probe.ps1 find-text <query>                        - Set the find bar's query text (no Enter); the bar arms its own debounce
#   ux-probe.ps1 send-chord <vk_hex> [vk_hex...]          - Real key-downs in order, key-ups in reverse (SendInput); exit 2 unless litepdf is the foreground window
#   ux-probe.ps1 copy-dialog-state                        - JSON: present/title/owner_enabled of the copy progress window (#258)
#   ux-probe.ps1 copy-dialog-esc                          - Post WM_KEYDOWN/UP VK_ESCAPE to the copy progress window; exit 2 if none, 3 if a post fails (a key-up to an already closed window is not a failure)
#
#   ux-probe.ps1 window-state                             - JSON: present/has_caption/has_menu/show/window/normal/monitor/client/canvas/status_bar_visible/tab_strip_visible/outline_visible/thumbs_visible
#   ux-probe.ps1 maximize                                 - ShowWindow(main, SW_MAXIMIZE)
#   ux-probe.ps1 move <dx> <dy>                           - Move the main window by (dx, dy) without resizing (positive deltas only under -File)
#   ux-probe.ps1 place <x> <y> <w> <h>                    - SetWindowPlacement(SW_SHOWNORMAL, rcNormalPosition = x,y,x+w,y+h; work-area coordinates)
#   ux-probe.ps1 splitter-drag <client_y>                 - Drag the results-panel splitter to <client_y> in the main window's client coordinates
#   ux-probe.ps1 sys-command <hex>                        - Post WM_SYSCOMMAND <hex> (e.g. F020 minimize, F120 restore) to the main window
#   ux-probe.ps1 close                                    - Post WM_CLOSE to the main window (the clean-exit path)
#
# The probe is per-monitor DPI aware (see below), so every size it reports is in physical
# pixels; divide by dpi / 96 for DIPs.

param(
  [Parameter(Mandatory=$true, Position=0)] [string] $Action,
  [Parameter(Position=1)] [string] $Arg1,
  [Parameter(Position=2, ValueFromRemainingArguments=$true)] [string[]] $Rest
)

# --- Win32 P/Invoke ---
Add-Type -Namespace W -Name U32 -MemberDefinition @"
[DllImport("user32.dll", SetLastError=true, CharSet=CharSet.Auto)]
public static extern IntPtr FindWindow(string lpClassName, string lpWindowName);
[DllImport("user32.dll", SetLastError=true)]
public static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string cls, string name);
[DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr parent, int id);
[DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
[DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
[DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
[DllImport("user32.dll", CharSet=CharSet.Auto)]
public static extern int GetClassName(IntPtr h, System.Text.StringBuilder buf, int n);
[DllImport("user32.dll", CharSet=CharSet.Auto)]
public static extern int GetWindowText(IntPtr h, System.Text.StringBuilder buf, int n);
[DllImport("user32.dll")] public static extern IntPtr GetMenu(IntPtr h);
[DllImport("user32.dll")] public static extern IntPtr GetSubMenu(IntPtr m, int pos);
[DllImport("user32.dll")] public static extern int GetMenuItemCount(IntPtr m);
[DllImport("user32.dll")] public static extern uint GetMenuItemID(IntPtr m, int pos);
[DllImport("user32.dll", CharSet=CharSet.Auto)]
public static extern int GetMenuString(IntPtr m, uint id, System.Text.StringBuilder buf, int n, uint flag);
[DllImport("user32.dll")] public static extern uint GetMenuState(IntPtr m, uint id, uint flag);
[DllImport("user32.dll", SetLastError=true)]
public static extern IntPtr SendMessage(IntPtr h, int msg, IntPtr w, IntPtr l);
[DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
[DllImport("kernel32.dll", SetLastError=true)]
public static extern IntPtr OpenProcess(uint access, bool inherit, uint pid);
[DllImport("kernel32.dll", SetLastError=true)]
public static extern IntPtr VirtualAllocEx(IntPtr proc, IntPtr addr, IntPtr size, uint type, uint protect);
[DllImport("kernel32.dll", SetLastError=true)]
public static extern bool VirtualFreeEx(IntPtr proc, IntPtr addr, IntPtr size, uint type);
[DllImport("kernel32.dll", SetLastError=true)]
public static extern bool WriteProcessMemory(IntPtr proc, IntPtr addr, byte[] buf, IntPtr size, out IntPtr written);
[DllImport("kernel32.dll", SetLastError=true)]
public static extern bool ReadProcessMemory(IntPtr proc, IntPtr addr, byte[] buf, IntPtr size, out IntPtr read);
[DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr h);
[DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, int msg, IntPtr w, IntPtr l);
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
[DllImport("user32.dll")] public static extern bool BringWindowToTop(IntPtr h);
[DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
[DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flag);
[DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
[DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr value);
[DllImport("user32.dll")] public static extern bool GetScrollInfo(IntPtr h, int bar, ref SCROLLINFO si);
[DllImport("user32.dll", EntryPoint="GetWindowLongPtrW")] public static extern IntPtr GetWindowLongPtr(IntPtr h, int index);
[DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
[DllImport("user32.dll", EntryPoint="SystemParametersInfoW")] public static extern bool SystemParametersInfo(uint action, uint param, ref uint pv, uint winIni);
[DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
[DllImport("user32.dll", EntryPoint="SendMessageW", CharSet=CharSet.Unicode)]
public static extern IntPtr SendMessage(IntPtr h, int msg, IntPtr w, System.Text.StringBuilder l);
[DllImport("user32.dll", EntryPoint="SendMessageW", CharSet=CharSet.Unicode)]
public static extern IntPtr SendMessage(IntPtr h, int msg, IntPtr w, string l);
[StructLayout(LayoutKind.Sequential)]
public struct RECT { public int Left, Top, Right, Bottom; }
[StructLayout(LayoutKind.Sequential)]
public struct POINT { public int X, Y; }
[DllImport("user32.dll")] public static extern bool GetWindowPlacement(IntPtr h, ref WINDOWPLACEMENT wp);
[DllImport("user32.dll")] public static extern bool SetWindowPlacement(IntPtr h, ref WINDOWPLACEMENT wp);
[DllImport("user32.dll")] public static extern IntPtr MonitorFromWindow(IntPtr h, uint flags);
[DllImport("user32.dll", EntryPoint="GetMonitorInfoW")] public static extern bool GetMonitorInfo(IntPtr mon, ref MONITORINFO mi);
[DllImport("user32.dll")] public static extern bool GetGUIThreadInfo(uint thread, ref GUITHREADINFO gti);
[DllImport("user32.dll")] public static extern bool ScreenToClient(IntPtr h, ref POINT p);
[StructLayout(LayoutKind.Sequential)]
public struct WINDOWPLACEMENT { public uint length, flags, showCmd; public POINT ptMinPosition, ptMaxPosition; public RECT rcNormalPosition; }
[StructLayout(LayoutKind.Sequential)]
public struct MONITORINFO { public uint cbSize; public RECT rcMonitor, rcWork; public uint dwFlags; }
[StructLayout(LayoutKind.Sequential)]
public struct GUITHREADINFO { public uint cbSize, flags; public IntPtr hwndActive, hwndFocus, hwndCapture, hwndMenuOwner, hwndMoveSize, hwndCaret; public RECT rcCaret; }
[StructLayout(LayoutKind.Sequential)]
public struct SCROLLINFO { public uint cbSize, fMask; public int nMin, nMax; public uint nPage; public int nPos, nTrackPos; }
"@

# litepdf is PerMonitorV2; powershell.exe is DPI-unaware, so without this GetClientRect is
# virtualised (halved at 200 %) while GetDpiForWindow still reports the real DPI.
# -4 = DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2. smoke-test.ps1 runs this script in-process
# many times; a repeat call returns false harmlessly, so the result is ignored.
[void][W.U32]::SetProcessDpiAwarenessContext([IntPtr](-4))

function Get-LitePdfHwnd {
  $hwnd = [W.U32]::FindWindow('LitePDFMainWindow', $null)
  if ($hwnd -eq [IntPtr]::Zero) {
    # #60: dev builds title the window "LitePDF <version>-dev", so match by prefix.
    $p = Get-Process litepdf -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowTitle -like 'LitePDF*' } | Select-Object -First 1
    if ($p) { $hwnd = $p.MainWindowHandle }
  }
  if ($hwnd -eq [IntPtr]::Zero) {
    # Try by partial title match via Get-Process
    $p = Get-Process litepdf -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($p) { $hwnd = $p.MainWindowHandle }
  }
  return $hwnd
}

function Capture-Window([IntPtr]$hwnd, [string]$outPath) {
  Add-Type -AssemblyName System.Drawing
  $r = New-Object W.U32+RECT
  [void][W.U32]::GetWindowRect($hwnd, [ref]$r)
  $w = $r.Right - $r.Left; $h = $r.Bottom - $r.Top
  $bmp = New-Object System.Drawing.Bitmap($w, $h)
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $hdc = $g.GetHdc()
  # PW_RENDERFULLCONTENT = 2 — works for DWM-composited windows
  [void][W.U32]::PrintWindow($hwnd, $hdc, 2)
  $g.ReleaseHdc($hdc)
  $g.Dispose()
  $bmp.Save($outPath, [System.Drawing.Imaging.ImageFormat]::Png)
  $bmp.Dispose()
  Write-Host "Captured ${w}x${h} -> $outPath"
}

function ScreenCap-Window([IntPtr]$hwnd, [string]$outPath) {
  # Capture from screen DC — sees actual GPU-composited content (D2D, etc.)
  # Window must be foreground + unobstructed for accurate capture.
  Add-Type -AssemblyName System.Drawing
  $r = New-Object W.U32+RECT
  [void][W.U32]::GetWindowRect($hwnd, [ref]$r)
  $w = $r.Right - $r.Left; $h = $r.Bottom - $r.Top
  [void][W.U32]::SetForegroundWindow($hwnd)
  Start-Sleep -Milliseconds 300
  $bmp = New-Object System.Drawing.Bitmap($w, $h)
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $g.CopyFromScreen($r.Left, $r.Top, 0, 0, [System.Drawing.Size]::new($w, $h))
  $g.Dispose()
  $bmp.Save($outPath, [System.Drawing.Imaging.ImageFormat]::Png)
  $bmp.Dispose()
  Write-Host "ScreenCap ${w}x${h} -> $outPath"
}

function Resize-Window([IntPtr]$hwnd, [int]$dw, [int]$dh) {
  $r = New-Object W.U32+RECT
  [void][W.U32]::GetWindowRect($hwnd, [ref]$r)
  $cw = $r.Right - $r.Left; $ch = $r.Bottom - $r.Top
  $nw = $cw + $dw; $nh = $ch + $dh
  $SWP_NOMOVE = 0x0002; $SWP_NOZORDER = 0x0004
  [void][W.U32]::SetWindowPos($hwnd, [IntPtr]::Zero, 0, 0, $nw, $nh, ($SWP_NOMOVE -bor $SWP_NOZORDER))
  Write-Host "Resized ${cw}x${ch} -> ${nw}x${nh}"
}

function List-Children([IntPtr]$parent, [int]$indent = 0) {
  # Use EnumChildWindows-equivalent via FindWindowEx loop with explicit empty IntPtr.Zero handling.
  # PowerShell's $null can mis-marshal as empty string instead of NULL.
  $child = [IntPtr]::Zero
  $maxIter = 50
  while ($maxIter-- -gt 0) {
    $child = [W.U32]::FindWindowEx($parent, $child, [String]::Empty, [String]::Empty)
    if ($child -eq [IntPtr]::Zero) {
      # Try with actual nulls via reflection
      $child = [IntPtr]::Zero
      break
    }
    $cls = New-Object System.Text.StringBuilder 256
    [void][W.U32]::GetClassName($child, $cls, 256)
    $vis = [W.U32]::IsWindowVisible($child)
    $r = New-Object W.U32+RECT
    [void][W.U32]::GetWindowRect($child, [ref]$r)
    $sp = ' ' * ($indent * 2)
    Write-Host ("{0}HWND=0x{1:X8}  class={2,-20}  visible={3}  size={4}x{5}" -f `
      $sp, $child.ToInt64(), $cls.ToString(), $vis, ($r.Right-$r.Left), ($r.Bottom-$r.Top))
    if ($indent -lt 2) { List-Children $child ($indent + 1) }
  }
}

function Find-TreeView([IntPtr]$parent) {
  # SysTreeView32 is the standard Win32 TreeView class
  return [W.U32]::FindWindowEx($parent, [IntPtr]::Zero, "SysTreeView32", [String]::Empty)
}

function Send-VK([IntPtr]$hwnd, [int]$vk) {
  # Bring foreground first so the accelerator dispatch works
  [void][W.U32]::SetForegroundWindow($hwnd)
  Start-Sleep -Milliseconds 100
  $WM_KEYDOWN = 0x0100; $WM_KEYUP = 0x0101
  [void][W.U32]::PostMessage($hwnd, $WM_KEYDOWN, [IntPtr]$vk, [IntPtr]0)
  Start-Sleep -Milliseconds 50
  [void][W.U32]::PostMessage($hwnd, $WM_KEYUP, [IntPtr]$vk, [IntPtr]0x40000000)
  Start-Sleep -Milliseconds 200
}

function Read-MRU {
  $key = 'HKCU:\Software\LitePDF\MRU'
  if (-not (Test-Path $key)) { Write-Host "(no MRU key)"; return }
  $count = (Get-ItemProperty $key -Name Count -ErrorAction SilentlyContinue).Count
  Write-Host "Count: $count"
  for ($i = 0; $i -lt 10; $i++) {
    $v = (Get-ItemProperty $key -Name "Entry$i" -ErrorAction SilentlyContinue)."Entry$i"
    if ($v) { Write-Host "  Entry${i}: $v" }
  }
}

function Write-MRU([string[]]$paths) {
  $key = 'HKCU:\Software\LitePDF\MRU'
  if (-not (Test-Path $key)) { New-Item -Path $key -Force | Out-Null }
  $n = [Math]::Min($paths.Count, 10)
  Set-ItemProperty $key -Name Count -Value $n -Type DWord
  for ($i = 0; $i -lt $n; $i++) {
    Set-ItemProperty $key -Name "Entry$i" -Value $paths[$i] -Type String
  }
  for ($i = $n; $i -lt 10; $i++) {
    Remove-ItemProperty $key -Name "Entry$i" -ErrorAction SilentlyContinue
  }
  Write-Host "Wrote $n MRU entries"
}

function Clear-MRU {
  $key = 'HKCU:\Software\LitePDF\MRU'
  if (Test-Path $key) { Remove-Item $key -Recurse -Force; Write-Host "Cleared MRU key" }
  else { Write-Host "(MRU key already absent)" }
}

function File-Menu([IntPtr]$hwnd) {
  $menu = [W.U32]::GetMenu($hwnd)
  if ($menu -eq [IntPtr]::Zero) { Write-Host "(no menu)"; return }
  $fileSub = [W.U32]::GetSubMenu($menu, 0)
  if ($fileSub -eq [IntPtr]::Zero) { Write-Host "(no File submenu)"; return }
  # Trigger WM_INITMENUPOPUP so MRU rebuilds
  $WM_INITMENUPOPUP = 0x0117
  [void][W.U32]::SendMessage($hwnd, $WM_INITMENUPOPUP, $fileSub, [IntPtr]0)
  $count = [W.U32]::GetMenuItemCount($fileSub)
  Write-Host "File submenu has $count items:"
  for ($i = 0; $i -lt $count; $i++) {
    $id = [W.U32]::GetMenuItemID($fileSub, $i)
    $sb = New-Object System.Text.StringBuilder 256
    [void][W.U32]::GetMenuString($fileSub, [uint32]$i, $sb, 256, 0x400)  # MF_BYPOSITION
    $state = [W.U32]::GetMenuState($fileSub, [uint32]$i, 0x400)
    $text = $sb.ToString()
    if ($id -eq 0xFFFFFFFF -or $id -eq 0) {
      Write-Host ("  [{0,2}] (separator)         state=0x{1:X4}" -f $i, $state)
    } else {
      Write-Host ("  [{0,2}] id={1,5}  text='{2}'  state=0x{3:X4}" -f $i, $id, $text, $state)
    }
  }
}

# For each command id: the top-level submenu that owns it gets WM_INITMENUPOPUP first
# (as File-Menu does), so the app's own enable/check pass runs, then GetMenuState reads
# MF_GRAYED (0x1) and MF_CHECKED (0x8). GetMenuState returns 0xFFFFFFFF for an id the
# menu lacks; in PS 5.1 that literal is the Int32 -1, so compare to [uint32]::MaxValue.
# Prints one line of JSON; a missing window or menu reports present=false.
function Menu-State([IntPtr]$hwnd, [string[]]$ids) {
  $notFound = [uint32]::MaxValue
  $menu = [IntPtr]::Zero
  if ($hwnd -ne [IntPtr]::Zero) { $menu = [W.U32]::GetMenu($hwnd) }
  $items = [ordered]@{}
  if ($menu -eq [IntPtr]::Zero) {
    foreach ($s in $ids) { $items[$s] = [ordered]@{ found = $false; grayed = $false; checked = $false } }
    $obj = [ordered]@{ present = $false; items = $items }
    Write-Output ($obj | ConvertTo-Json -Compress -Depth 4)
    return
  }
  $WM_INITMENUPOPUP = 0x0117
  $MF_BYCOMMAND = [uint32]0
  $topCount = [W.U32]::GetMenuItemCount($menu)
  foreach ($s in $ids) {
    $id = [uint32]$s
    $entry = [ordered]@{ found = $false; grayed = $false; checked = $false }
    for ($pos = 0; $pos -lt $topCount; $pos++) {
      $sub = [W.U32]::GetSubMenu($menu, $pos)
      if ($sub -eq [IntPtr]::Zero) { continue }
      if ([W.U32]::GetMenuState($sub, $id, $MF_BYCOMMAND) -eq $notFound) { continue }
      [void][W.U32]::SendMessage($hwnd, $WM_INITMENUPOPUP, $sub, [IntPtr]$pos)
      $state = [W.U32]::GetMenuState($sub, $id, $MF_BYCOMMAND)
      if ($state -eq $notFound) { break }   # the init pass removed it
      $entry.found   = $true
      $entry.grayed  = (($state -band 0x1) -ne 0)
      $entry.checked = (($state -band 0x8) -ne 0)
      break
    }
    $items[$s] = $entry
  }
  $obj = [ordered]@{ present = $true; items = $items }
  Write-Output ($obj | ConvertTo-Json -Compress -Depth 4)
}

function Tab-Enum([IntPtr]$parent) {
  # Find the SysTabControl32 child of the LitePDF main window, read tab count,
  # active index, and each tab's label via TCM_GETITEMW. Emits one line of JSON
  # to stdout so callers (smoke-test.ps1) can parse directly. Any diagnostics
  # must go to stderr via [Console]::Error.WriteLine so stdout stays JSON-clean.
  $tabc = [W.U32]::FindWindowEx($parent, [IntPtr]::Zero, "SysTabControl32", [String]::Empty)
  if ($tabc -eq [IntPtr]::Zero) {
    Write-Output '{"count":0,"active":-1,"labels":[]}'
    return
  }
  $TCM_GETITEMCOUNT = 0x1304
  $TCM_GETCURSEL    = 0x130B
  $TCM_GETITEMW     = 0x133C
  $TCIF_TEXT        = 0x0001

  $count  = [W.U32]::SendMessage($tabc, $TCM_GETITEMCOUNT, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
  $active = [W.U32]::SendMessage($tabc, $TCM_GETCURSEL,    [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()

  # Windows does not marshal TCM_* messages across processes: the control
  # reads lParam, and the pszText inside it, in litepdf's own address space.
  # So the TCITEMW and its text buffer are allocated INSIDE litepdf and read
  # back from there. A pointer from this process made litepdf's tab control
  # read unmapped memory and crash on every call (#155).
  [uint32]$tabPid = 0
  [void][W.U32]::GetWindowThreadProcessId($tabc, [ref]$tabPid)
  # PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE
  $hProc = [W.U32]::OpenProcess(0x0038, $false, $tabPid)
  if ($hProc -eq [IntPtr]::Zero) {
    $err = [System.Runtime.InteropServices.Marshal]::GetLastWin32Error()
    throw "tab-enum: OpenProcess($tabPid) failed (error $err)"
  }

  # TCITEMW on x64: UINT mask (4) + DWORD dwState (4) + DWORD dwStateMask (4)
  # + 4 bytes padding + LPWSTR pszText (8) + int cchTextMax (4) + int iImage (4)
  # + LPARAM lParam (8). Offsets: mask=0, pszText=16, cchTextMax=24. Use 64 bytes
  # to be safe against any compiler padding. The text buffer follows it.
  # 260 wchars covers MAX_PATH, which is well above any legitimate Tab::label
  # (currently path.filename()). Under-sizing would silently truncate —
  # TCM_GETITEMW has no error signal.
  $structSize = 64
  $bufLen     = 260
  $bufSize    = $bufLen * 2
  # MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE
  $remote = [W.U32]::VirtualAllocEx($hProc, [IntPtr]::Zero, [IntPtr]($structSize + $bufSize), 0x3000, 0x04)
  if ($remote -eq [IntPtr]::Zero) {
    $err = [System.Runtime.InteropServices.Marshal]::GetLastWin32Error()
    [void][W.U32]::CloseHandle($hProc)
    throw "tab-enum: VirtualAllocEx in pid $tabPid failed (error $err)"
  }
  $remoteBuf = [IntPtr]($remote.ToInt64() + $structSize)

  $labels = @()
  try {
    for ($i = 0; $i -lt $count; $i++) {
      # A fresh, zeroed struct and text buffer each iteration.
      $struct = New-Object byte[] $structSize
      [BitConverter]::GetBytes([int32]$TCIF_TEXT).CopyTo($struct, 0)
      [BitConverter]::GetBytes($remoteBuf.ToInt64()).CopyTo($struct, 16)
      [BitConverter]::GetBytes([int32]$bufLen).CopyTo($struct, 24)
      $text = New-Object byte[] $bufSize
      $n = [IntPtr]::Zero
      if (-not [W.U32]::WriteProcessMemory($hProc, $remote, $struct, [IntPtr]$structSize, [ref]$n) -or
          -not [W.U32]::WriteProcessMemory($hProc, $remoteBuf, $text, [IntPtr]$bufSize, [ref]$n)) {
        $err = [System.Runtime.InteropServices.Marshal]::GetLastWin32Error()
        throw "tab-enum: WriteProcessMemory failed (error $err)"
      }

      [void][W.U32]::SendMessage($tabc, $TCM_GETITEMW, [IntPtr]$i, $remote)
      if (-not [W.U32]::ReadProcessMemory($hProc, $remoteBuf, $text, [IntPtr]$bufSize, [ref]$n)) {
        $err = [System.Runtime.InteropServices.Marshal]::GetLastWin32Error()
        throw "tab-enum: ReadProcessMemory failed (error $err)"
      }
      $label = [System.Text.Encoding]::Unicode.GetString($text)
      $nul = $label.IndexOf([char]0)
      if ($nul -ge 0) { $label = $label.Substring(0, $nul) }
      $labels += $label
    }
  } finally {
    # MEM_RELEASE
    [void][W.U32]::VirtualFreeEx($hProc, $remote, [IntPtr]::Zero, 0x8000)
    [void][W.U32]::CloseHandle($hProc)
  }

  $obj = [ordered]@{ count = $count; active = $active; labels = $labels }
  # ConvertTo-Json -Compress forces a single line; force array on labels so a
  # single-tab case still serializes as ["foo"] not "foo".
  $json = $obj | ConvertTo-Json -Compress
  Write-Output $json
}

function Find-ChildByClass([IntPtr]$parent, [string]$cls) {
  # The name argument is [NullString]::Value, never [String]::Empty: PS 5.1 marshals ""
  # as a title filter that matches only empty-titled windows, so a control that shows
  # text (the page box) would never be found.
  return [W.U32]::FindWindowEx($parent, [IntPtr]::Zero, $cls, [NullString]::Value)
}

function Find-Canvas([IntPtr]$main) { return Find-ChildByClass $main 'LitePDFPdfCanvas' }

function Find-PageBox([IntPtr]$main) {
  # By control id 1 (kIdEdit, src/ui/StatusBar.cpp), not by class: the zoom box (id 3) is
  # an Edit too.
  $sb = Find-ChildByClass $main 'msctls_statusbar32'
  if ($sb -eq [IntPtr]::Zero) { return [IntPtr]::Zero }
  return [W.U32]::GetDlgItem($sb, 1)
}

function Find-ZoomBox([IntPtr]$main) {
  # Control id 3 (kIdZoom, src/ui/StatusBar.cpp).
  $sb = Find-ChildByClass $main 'msctls_statusbar32'
  if ($sb -eq [IntPtr]::Zero) { return [IntPtr]::Zero }
  return [W.U32]::GetDlgItem($sb, 3)
}

function Get-WheelLines {
  # SPI_GETWHEELSCROLLLINES (0x0068): the lines per wheel notch the canvas reads. 0xFFFFFFFF
  # (4294967295) is "one screen at a time". A system setting, so it is read even when the
  # window is missing; the canvas falls back to 3 when the query fails, and so does this.
  $lines = [uint32]3
  [void][W.U32]::SystemParametersInfo(0x0068, 0, [ref]$lines, 0)
  return [int64]$lines
}

function Canvas-Scroll([IntPtr]$main) {
  # One line of JSON; a missing window reports present=false and zeros (the find-bar-state
  # contract), plus wheel_lines, which does not depend on the window.
  $wheelLines = Get-WheelLines
  $zero = '{"present":false,"vscroll":false,"min":0,"max":0,"page":0,"pos":0,"client_w":0,"client_h":0,"dpi":0,"wheel_lines":' + $wheelLines + '}'
  if ($main -eq [IntPtr]::Zero) { Write-Output $zero; return }
  $cv = Find-Canvas $main
  if ($cv -eq [IntPtr]::Zero) { Write-Output $zero; return }
  $GWL_STYLE = -16; $WS_VSCROLL = 0x00200000; $SB_VERT = 1; $SIF_ALL = 0x17
  $style = [W.U32]::GetWindowLongPtr($cv, $GWL_STYLE).ToInt64()
  $si = New-Object W.U32+SCROLLINFO
  $si.cbSize = [System.Runtime.InteropServices.Marshal]::SizeOf([type][W.U32+SCROLLINFO])
  $si.fMask = $SIF_ALL
  [void][W.U32]::GetScrollInfo($cv, $SB_VERT, [ref]$si)
  $r = New-Object W.U32+RECT
  [void][W.U32]::GetClientRect($cv, [ref]$r)
  $obj = [ordered]@{
    present  = $true
    vscroll  = [bool](($style -band $WS_VSCROLL) -ne 0)
    min      = [int]$si.nMin
    max      = [int]$si.nMax
    page     = [int]$si.nPage
    pos      = [int]$si.nPos
    client_w = [int]($r.Right - $r.Left)
    client_h = [int]($r.Bottom - $r.Top)
    dpi      = [int][W.U32]::GetDpiForWindow($cv)
    wheel_lines = $wheelLines
  }
  Write-Output ($obj | ConvertTo-Json -Compress)
}

function Read-ControlText([IntPtr]$edit) {
  # WM_GETTEXT is one of the few messages Windows marshals across processes; the buffer is
  # a StringBuilder on this side, never a raw pointer into litepdf (#155).
  $WM_GETTEXT = 0x000D
  $sb = New-Object System.Text.StringBuilder 256
  [void][W.U32]::SendMessage($edit, $WM_GETTEXT, [IntPtr]256, $sb)
  return $sb.ToString()
}

function Post-Key([IntPtr]$hwnd, [int]$vk) {
  # No SetForegroundWindow or sleeps: posted straight to the target window.
  $WM_KEYDOWN = 0x0100; $WM_KEYUP = 0x0101
  [void][W.U32]::PostMessage($hwnd, $WM_KEYDOWN, [IntPtr]$vk, [IntPtr]1)
  [void][W.U32]::PostMessage($hwnd, $WM_KEYUP, [IntPtr]$vk, [IntPtr]([int64]3221225473))  # 0xC0000001
}

function Rect-Obj($r) { return [ordered]@{ l = [int]$r.Left; t = [int]$r.Top; r = [int]$r.Right; b = [int]$r.Bottom } }

function Get-Placement([IntPtr]$hwnd) {
  $wp = New-Object W.U32+WINDOWPLACEMENT
  $wp.length = [System.Runtime.InteropServices.Marshal]::SizeOf([type][W.U32+WINDOWPLACEMENT])
  [void][W.U32]::GetWindowPlacement($hwnd, [ref]$wp)
  return $wp
}

function Test-ChildVisible([IntPtr]$main, [string]$cls) {
  $c = Find-ChildByClass $main $cls
  if ($c -eq [IntPtr]::Zero) { return $false }
  return [bool][W.U32]::IsWindowVisible($c)
}

function Window-State([IntPtr]$main) {
  # One line of JSON, physical pixels. window/monitor/canvas are screen coordinates,
  # normal is rcNormalPosition (work-area coordinates). A missing window reports
  # present=false, exit 0, like find-bar-state.
  if ($main -eq [IntPtr]::Zero) { Write-Output '{"present":false}'; return }
  $GWL_STYLE = -16; $WS_CAPTION = 0x00C00000
  $style = [W.U32]::GetWindowLongPtr($main, $GWL_STYLE).ToInt64()
  $wr = New-Object W.U32+RECT
  [void][W.U32]::GetWindowRect($main, [ref]$wr)
  $cr = New-Object W.U32+RECT
  [void][W.U32]::GetClientRect($main, [ref]$cr)
  $wp = Get-Placement $main
  $mon = [W.U32]::MonitorFromWindow($main, 2)   # MONITOR_DEFAULTTONEAREST
  $mi = New-Object W.U32+MONITORINFO
  $mi.cbSize = [System.Runtime.InteropServices.Marshal]::SizeOf([type][W.U32+MONITORINFO])
  [void][W.U32]::GetMonitorInfo($mon, [ref]$mi)
  $canvasRect = New-Object W.U32+RECT
  $cv = Find-Canvas $main
  if ($cv -ne [IntPtr]::Zero) { [void][W.U32]::GetWindowRect($cv, [ref]$canvasRect) }
  # Any visible direct-child list view is a tab's thumbnail list; the results panel's own
  # list is the panel's child, so it is not found here.
  $thumbs = $false
  $lv = [IntPtr]::Zero
  for ($i = 0; $i -lt 64; $i++) {
    $lv = [W.U32]::FindWindowEx($main, $lv, 'SysListView32', [NullString]::Value)
    if ($lv -eq [IntPtr]::Zero) { break }
    if ([W.U32]::IsWindowVisible($lv)) { $thumbs = $true; break }
  }
  $tv = Find-TreeView $main
  $outline = $false
  if ($tv -ne [IntPtr]::Zero) { $outline = [bool][W.U32]::IsWindowVisible($tv) }
  $obj = [ordered]@{
    present            = $true
    has_caption        = [bool](($style -band $WS_CAPTION) -eq $WS_CAPTION)
    has_menu           = [bool]([W.U32]::GetMenu($main) -ne [IntPtr]::Zero)
    show               = [int]$wp.showCmd
    window             = Rect-Obj $wr
    normal             = Rect-Obj $wp.rcNormalPosition
    monitor            = Rect-Obj $mi.rcMonitor
    client             = [ordered]@{ w = [int]($cr.Right - $cr.Left); h = [int]($cr.Bottom - $cr.Top) }
    canvas             = Rect-Obj $canvasRect
    status_bar_visible = (Test-ChildVisible $main 'msctls_statusbar32')
    tab_strip_visible  = (Test-ChildVisible $main 'SysTabControl32')
    outline_visible    = $outline
    thumbs_visible     = $thumbs
  }
  Write-Output ($obj | ConvertTo-Json -Compress -Depth 4)
}

# #258: the copy progress window (CopyProgressDlg) is a visible top-level #32770 on
# litepdf's UI thread, owned by the main window, whose title starts with "Copying"
# ("Copying", then "Copying page n of N"). Returns [IntPtr]::Zero when there is none.
function Find-CopyDialog([IntPtr]$main) {
  if ($main -eq [IntPtr]::Zero) { return [IntPtr]::Zero }
  Add-Type -Namespace W -Name CopyDlg -MemberDefinition @"
public delegate bool EnumProc(IntPtr h, IntPtr l);
[DllImport("user32.dll")] static extern bool EnumThreadWindows(uint tid, EnumProc cb, IntPtr l);
[DllImport("user32.dll")] public static extern IntPtr GetWindow(IntPtr h, uint cmd);
[DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr h);
[DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
[DllImport("user32.dll", SetLastError=true)] public static extern bool PostMessageW(IntPtr h, int msg, IntPtr w, IntPtr l);
public static IntPtr[] ThreadWindows(uint tid) {
  var list = new System.Collections.Generic.List<IntPtr>();
  EnumThreadWindows(tid, (h, l) => { list.Add(h); return true; }, IntPtr.Zero);
  return list.ToArray();
}
"@
  $procId = [uint32]0
  $tid = [W.U32]::GetWindowThreadProcessId($main, [ref]$procId)
  $GW_OWNER = 4
  foreach ($w in [W.CopyDlg]::ThreadWindows($tid)) {
    if (-not [W.U32]::IsWindowVisible($w)) { continue }
    if ([W.CopyDlg]::GetWindow($w, $GW_OWNER) -ne $main) { continue }
    $cls = New-Object System.Text.StringBuilder 64
    [void][W.U32]::GetClassName($w, $cls, 64)
    if ($cls.ToString() -ne '#32770') { continue }
    $title = New-Object System.Text.StringBuilder 256
    [void][W.U32]::GetWindowText($w, $title, 256)
    if ($title.ToString().StartsWith('Copying')) { return $w }
  }
  return [IntPtr]::Zero
}

function Pack-Lparam([int]$x, [int]$y) {
  # Two signed 16-bit words as one unsigned 32-bit value held in an int64, so a negative
  # word is not sign-extended into the high half.
  return [IntPtr]([int64]((([int64]$y -band 0xFFFF) * 65536) + ([int64]$x -band 0xFFFF)))
}

# --- Dispatch ---
switch ($Action) {
  'capture' {
    if (-not $Arg1) { Write-Error "Usage: capture <out.png>"; exit 1 }
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    Write-Host "Found HWND 0x$($h.ToInt64().ToString('X8'))"
    Capture-Window $h $Arg1
  }
  'children' {
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    Write-Host "Top HWND: 0x$($h.ToInt64().ToString('X8'))"
    List-Children $h
  }
  'treeview' {
    # Find SysTreeView32 child + report its visibility + size
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $tv = Find-TreeView $h
    if ($tv -eq [IntPtr]::Zero) { Write-Host "(no TreeView child found)"; exit 0 }
    $vis = [W.U32]::IsWindowVisible($tv)
    $r = New-Object W.U32+RECT
    [void][W.U32]::GetWindowRect($tv, [ref]$r)
    Write-Host ("TreeView HWND=0x{0:X8}  visible={1}  size={2}x{3}" -f $tv.ToInt64(), $vis, ($r.Right-$r.Left), ($r.Bottom-$r.Top))
  }
  'screencap' {
    if (-not $Arg1) { Write-Error "Usage: screencap <out.png>"; exit 1 }
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    ScreenCap-Window $h $Arg1
  }
  'resize' {
    if (-not $Arg1) { Write-Error "Usage: resize <dw> <dh>"; exit 1 }
    $dw = [int]$Arg1
    $dh = if ($Rest) { [int]$Rest[0] } else { 0 }
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    Resize-Window $h $dw $dh
  }
  'sendkey' {
    if (-not $Arg1) { Write-Error "Usage: sendkey <vk_hex>"; exit 1 }
    $vk = [Convert]::ToInt32($Arg1, 16)
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    Send-VK $h $vk
    Write-Host "Sent VK 0x$($vk.ToString('X2')) to HWND 0x$($h.ToInt64().ToString('X8'))"
  }
  'mru-read'   { Read-MRU }
  'mru-write'  {
    $list = @()
    if ($Arg1) { $list += $Arg1 }
    if ($Rest) { $list += $Rest }
    if (-not $list) { Write-Error "Usage: mru-write <path1> [path2] ..."; exit 1 }
    Write-MRU $list
  }
  'mru-clear'  { Clear-MRU }
  'file-menu'  {
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    File-Menu $h
  }
  'menu-state' {
    # One line of JSON, exit 0 even when the window is missing (present=false).
    $ids = @()
    if ($Arg1) { $ids += $Arg1 }
    if ($Rest) { $ids += $Rest }
    if (-not $ids) { Write-Error "Usage: menu-state <id> [id...]"; exit 1 }
    Menu-State (Get-LitePdfHwnd) $ids
  }
  'send-cmd' {
    # PostMessage WM_COMMAND with the given control ID (e.g. 40020 for IDM_MRU_1)
    # Optional count (default 1): the posts run back to back from this one process with no
    # waits, so a race row really sends them without a gap.
    if (-not $Arg1) { Write-Error "Usage: send-cmd <id> [count]"; exit 1 }
    $id = [int]$Arg1
    $count = 1
    if ($Rest) { $count = [int]$Rest[0] }
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $WM_COMMAND = 0x0111
    for ($i = 0; $i -lt $count; $i++) {
      [void][W.U32]::PostMessage($h, $WM_COMMAND, [IntPtr]$id, [IntPtr]0)
    }
    if ($count -eq 1) {
      Write-Host "Posted WM_COMMAND id=$id to HWND 0x$($h.ToInt64().ToString('X8'))"
    } else {
      Write-Host "Posted WM_COMMAND id=$id x$count to HWND 0x$($h.ToInt64().ToString('X8'))"
    }
  }
  'canvas-scroll' {
    # Canvas scrollbar state: stdout is exactly one line of JSON; a missing window reports
    # present=false rather than a non-zero exit.
    Canvas-Scroll (Get-LitePdfHwnd)
  }
  'page-box' {
    $h = Get-LitePdfHwnd
    $edit = [IntPtr]::Zero
    if ($h -ne [IntPtr]::Zero) { $edit = Find-PageBox $h }
    if ($edit -eq [IntPtr]::Zero) {
      Write-Output '{"present":false,"text":"","focused":false}'
      exit 0
    }
    # focused: the UI thread's focus window is the edit. GetGUIThreadInfo fills a struct in
    # this process; no pointer goes to litepdf.
    [uint32]$uiPid = 0
    $uiThread = [W.U32]::GetWindowThreadProcessId($h, [ref]$uiPid)
    $gti = New-Object W.U32+GUITHREADINFO
    $gti.cbSize = [System.Runtime.InteropServices.Marshal]::SizeOf([type][W.U32+GUITHREADINFO])
    $focused = $false
    if ([W.U32]::GetGUIThreadInfo($uiThread, [ref]$gti)) { $focused = ($gti.hwndFocus -eq $edit) }
    $obj = [ordered]@{ present = $true; text = (Read-ControlText $edit); focused = [bool]$focused }
    Write-Output ($obj | ConvertTo-Json -Compress)
  }
  'zoom-readout' {
    # #254: the status bar's zoom readout, the zoom box (an Edit since the zoom became
    # editable) with control id 3 (kIdZoom, src/ui/StatusBar.cpp). It reports the text the
    # box shows, not pixels. A missing window, bar or control reports present=false, exit 0.
    $h = Get-LitePdfHwnd
    $zoom = [IntPtr]::Zero
    if ($h -ne [IntPtr]::Zero) { $zoom = Find-ZoomBox $h }
    if ($zoom -eq [IntPtr]::Zero) {
      Write-Output '{"present":false,"text":""}'
      exit 0
    }
    # Read-ControlText is plain WM_GETTEXT into a StringBuilder: no pointer into litepdf.
    $obj = [ordered]@{ present = $true; text = (Read-ControlText $zoom) }
    Write-Output ($obj | ConvertTo-Json -Compress)
  }
  'window-state' {
    Window-State (Get-LitePdfHwnd)
  }
  'maximize' {
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    [void][W.U32]::ShowWindow($h, 3)   # SW_MAXIMIZE
    Write-Host "Maximized HWND 0x$($h.ToInt64().ToString('X8'))"
  }
  'move' {
    if (-not $Arg1 -or -not $Rest) { Write-Error "Usage: move <dx> <dy>"; exit 1 }
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $r = New-Object W.U32+RECT
    [void][W.U32]::GetWindowRect($h, [ref]$r)
    $nx = $r.Left + [int]$Arg1; $ny = $r.Top + [int]$Rest[0]
    # SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE
    [void][W.U32]::SetWindowPos($h, [IntPtr]::Zero, $nx, $ny, 0, 0, (0x0001 -bor 0x0004 -bor 0x0010))
    Write-Host "Moved to $nx,$ny"
  }
  'place' {
    if (-not $Arg1 -or $Rest.Count -lt 3) { Write-Error "Usage: place <x> <y> <w> <h>"; exit 1 }
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $x = [int]$Arg1; $y = [int]$Rest[0]; $w = [int]$Rest[1]; $ht = [int]$Rest[2]
    $wp = Get-Placement $h
    $wp.showCmd = 1   # SW_SHOWNORMAL
    # A whole-struct assignment: a write to a field of a nested value-type property changes a copy.
    $nr = New-Object W.U32+RECT
    $nr.Left = $x; $nr.Top = $y; $nr.Right = $x + $w; $nr.Bottom = $y + $ht
    $wp.rcNormalPosition = $nr
    if (-not [W.U32]::SetWindowPlacement($h, [ref]$wp)) { Write-Error "SetWindowPlacement failed"; exit 1 }
    Write-Host "Placed normal rect $x,$y ${w}x${ht}"
  }
  'splitter-drag' {
    # <client_y> is in the main window's client coordinates. The splitter maps its own client
    # point to the parent's, so the MOVE goes at client_y - splitter_top (splitter-relative,
    # usually negative). DOWN, MOVE and UP are posted back to back, so the UP lands before
    # any capture-synthesised move.
    if ($null -eq $Arg1 -or $Arg1 -eq '') { Write-Error "Usage: splitter-drag <client_y>"; exit 1 }
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $sp = Find-ChildByClass $h 'LitePDFSplitter'
    if ($sp -eq [IntPtr]::Zero) { Write-Error "splitter not found"; exit 1 }
    $sr = New-Object W.U32+RECT
    [void][W.U32]::GetWindowRect($sp, [ref]$sr)
    $top = New-Object W.U32+POINT
    $top.X = $sr.Left; $top.Y = $sr.Top
    [void][W.U32]::ScreenToClient($h, [ref]$top)
    $cx = [int](($sr.Right - $sr.Left) / 2)
    $cy = [int](($sr.Bottom - $sr.Top) / 2)
    $ty = [int]$Arg1 - $top.Y
    $WM_MOUSEMOVE = 0x0200; $WM_LBUTTONDOWN = 0x0201; $WM_LBUTTONUP = 0x0202; $MK_LBUTTON = 1
    [void][W.U32]::PostMessage($sp, $WM_LBUTTONDOWN, [IntPtr]$MK_LBUTTON, (Pack-Lparam $cx $cy))
    [void][W.U32]::PostMessage($sp, $WM_MOUSEMOVE, [IntPtr]$MK_LBUTTON, (Pack-Lparam $cx $ty))
    [void][W.U32]::PostMessage($sp, $WM_LBUTTONUP, [IntPtr]0, (Pack-Lparam $cx $ty))
    Write-Host "Dragged splitter HWND 0x$($sp.ToInt64().ToString('X8')) to client y=$([int]$Arg1) (splitter-relative $ty)"
  }
  'sys-command' {
    if (-not $Arg1) { Write-Error "Usage: sys-command <hex>"; exit 1 }
    $sc = [Convert]::ToInt32(($Arg1 -replace '^0x', ''), 16)
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $WM_SYSCOMMAND = 0x0112
    [void][W.U32]::PostMessage($h, $WM_SYSCOMMAND, [IntPtr]$sc, [IntPtr]0)
    Write-Host "Posted WM_SYSCOMMAND 0x$($sc.ToString('X4')) to HWND 0x$($h.ToInt64().ToString('X8'))"
  }
  'close' {
    # WM_CLOSE: the clean-exit path (WM_DESTROY runs). Stop-LitePDF force-kills and never gets there.
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    [void][W.U32]::PostMessage($h, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)
    Write-Host "Posted WM_CLOSE to HWND 0x$($h.ToInt64().ToString('X8'))"
  }
  'page-box-go' {
    # Type <n> into the status-bar page box and press Enter in it. WM_SETTEXT is marshalled
    # across processes (a string, not a raw pointer); the box's subclass commits on
    # VK_RETURN (StatusBar.cpp status_bar_edit_subclass).
    if (-not $Arg1) { Write-Error "Usage: page-box-go <n>"; exit 1 }
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $edit = Find-PageBox $h
    if ($edit -eq [IntPtr]::Zero) { Write-Error "page box not found"; exit 1 }
    $WM_SETTEXT = 0x000C
    [void][W.U32]::SendMessage($edit, $WM_SETTEXT, [IntPtr]::Zero, [string]$Arg1)
    Post-Key $edit 0x0D
    Write-Host "Posted page-box-go $Arg1 to HWND 0x$($edit.ToInt64().ToString('X8'))"
  }
  'zoom-box-set' {
    # Type <text> into the status-bar zoom box and press Enter in it, as page-box-go does
    # for the page box. The box's subclass commits on VK_RETURN.
    if (-not $Arg1) { Write-Error "Usage: zoom-box-set <text>"; exit 1 }
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $zoom = Find-ZoomBox $h
    if ($zoom -eq [IntPtr]::Zero) { Write-Error "zoom box not found"; exit 1 }
    $WM_SETTEXT = 0x000C
    [void][W.U32]::SendMessage($zoom, $WM_SETTEXT, [IntPtr]::Zero, [string]$Arg1)
    Post-Key $zoom 0x0D
    Write-Host "Posted zoom-box-set $Arg1 to HWND 0x$($zoom.ToInt64().ToString('X8'))"
  }
  'find-text' {
    # Set the find bar's query: WM_SETTEXT on its EDIT child, as page-box-go does for the
    # page box. No Enter: the edit's EN_CHANGE arms the find bar's debounce, and the query
    # reaches the search when it fires. The bar must already be shown (IDM_FIND), or
    # show_or_focus overwrites this text with its prefill.
    if (-not $Arg1) { Write-Error "Usage: find-text <query>"; exit 1 }
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $fb = Find-ChildByClass $h 'LitePDFFindBar'
    if ($fb -eq [IntPtr]::Zero) { Write-Error "find bar not found"; exit 1 }
    $edit = Find-ChildByClass $fb 'Edit'
    if ($edit -eq [IntPtr]::Zero) { Write-Error "find bar edit not found"; exit 1 }
    $WM_SETTEXT = 0x000C
    [void][W.U32]::SendMessage($edit, $WM_SETTEXT, [IntPtr]::Zero, [string]$Arg1)
    Write-Host "Set find-text '$Arg1' on HWND 0x$($edit.ToInt64().ToString('X8'))"
  }
  'send-chord' {
    # Real input for an accelerator row: TranslateAccelerator reads the async modifier
    # state, which a posted WM_KEYDOWN does not set. SendInput types into whatever window
    # is in front, so refuse (exit 2) unless that is litepdf's main window. The message
    # goes to stderr, never Write-Error: smoke-test.ps1 runs this script in-process with
    # $ErrorActionPreference = Stop, which would turn it into a throw.
    $vks = @()
    if ($Arg1) { $vks += $Arg1 }
    if ($Rest) { $vks += $Rest }
    if (-not $vks) { Write-Error "Usage: send-chord <vk_hex> [vk_hex...]"; exit 1 }
    $codes = @($vks | ForEach-Object { [uint16][Convert]::ToInt32(($_ -replace '^0x', ''), 16) })
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    # The INPUT struct must be the full union size: type, 4 bytes of padding on x64, then
    # the union, whose largest member is MOUSEINPUT (40 bytes in all on x64). A struct
    # holding only KEYBDINPUT is too small, and SendInput returns 0 with error 87.
    Add-Type -Namespace W -Name Kbd -MemberDefinition @"
[StructLayout(LayoutKind.Sequential)]
public struct MOUSEINPUT { public int dx, dy; public uint mouseData, dwFlags, time; public IntPtr dwExtraInfo; }
[StructLayout(LayoutKind.Sequential)]
public struct KEYBDINPUT { public ushort wVk, wScan; public uint dwFlags, time; public IntPtr dwExtraInfo; }
[StructLayout(LayoutKind.Explicit)]
public struct InputUnion { [FieldOffset(0)] public MOUSEINPUT mi; [FieldOffset(0)] public KEYBDINPUT ki; }
[StructLayout(LayoutKind.Sequential)]
public struct INPUT { public uint type; public InputUnion u; }
[DllImport("user32.dll", SetLastError=true)]
public static extern uint SendInput(uint count, INPUT[] inputs, int size);
[DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
// Key-downs in order, then key-ups in reverse, in one SendInput call. Built here, not
// in PowerShell, where a write to a nested struct field changes a copy.
public static INPUT[] Chord(ushort[] vks) {
  int n = vks.Length;
  INPUT[] a = new INPUT[2 * n];
  for (int i = 0; i < n; i++) {
    a[i].type = 1;                       // INPUT_KEYBOARD
    a[i].u.ki.wVk = vks[i];
    a[n + i].type = 1;
    a[n + i].u.ki.wVk = vks[n - 1 - i];
    a[n + i].u.ki.dwFlags = 2;           // KEYEVENTF_KEYUP
  }
  return a;
}
"@
    $size = [System.Runtime.InteropServices.Marshal]::SizeOf([type][W.Kbd+INPUT])
    if ([IntPtr]::Size -eq 8 -and $size -ne 40) { throw "send-chord: INPUT is $size bytes, expected 40 on x64" }
    $fg = [W.Kbd]::GetForegroundWindow()
    if ($fg -ne $h) {
      [Console]::Error.WriteLine("send-chord: litepdf (HWND 0x$($h.ToInt64().ToString('X8'))) is not the foreground window (HWND 0x$($fg.ToInt64().ToString('X8')))")
      exit 2
    }
    $inputs = [W.Kbd]::Chord([uint16[]]$codes)
    $sent = [W.Kbd]::SendInput([uint32]$inputs.Length, $inputs, $size)
    if ($sent -ne $inputs.Length) {
      $err = [System.Runtime.InteropServices.Marshal]::GetLastWin32Error()
      throw "send-chord: SendInput sent $sent of $($inputs.Length) inputs (error $err)"
    }
    Write-Host ("Sent chord " + (($codes | ForEach-Object { '0x{0:X2}' -f $_ }) -join ' ') + " to the foreground window HWND 0x$($h.ToInt64().ToString('X8'))")
    exit 0
  }
  'canvas-wheel' {
    # Post <count> WM_MOUSEWHEEL to the canvas: wParam = delta << 16 as a 32-bit value
    # (keystate 0), lParam = the canvas centre in screen coordinates.
    if (-not $Arg1) { Write-Error "Usage: canvas-wheel <delta> [count]"; exit 1 }
    $delta = [int]$Arg1
    $count = 1
    if ($Rest) { $count = [int]$Rest[0] }
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $cv = Find-Canvas $h
    if ($cv -eq [IntPtr]::Zero) { Write-Error "canvas not found"; exit 1 }
    $r = New-Object W.U32+RECT
    [void][W.U32]::GetClientRect($cv, [ref]$r)
    $pt = New-Object W.U32+POINT
    $pt.X = [int](($r.Right - $r.Left) / 2)
    $pt.Y = [int](($r.Bottom - $r.Top) / 2)
    [void][W.U32]::ClientToScreen($cv, [ref]$pt)
    $WM_MOUSEWHEEL = 0x020A
    # Build both words as unsigned 32-bit values in int64 so a negative delta or a
    # negative screen coordinate is not sign-extended into the high half.
    $wp = [IntPtr]([int64]((([int64]$delta -band 0xFFFF) * 65536)))
    $lp = [IntPtr]([int64]((([int64]$pt.Y -band 0xFFFF) * 65536) + ([int64]$pt.X -band 0xFFFF)))
    for ($i = 0; $i -lt $count; $i++) {
      [void][W.U32]::PostMessage($cv, $WM_MOUSEWHEEL, $wp, $lp)
    }
    Write-Host "Posted WM_MOUSEWHEEL delta=$delta x$count to HWND 0x$($cv.ToInt64().ToString('X8'))"
  }
  'canvas-key' {
    # Key goes to the canvas, not the main window: Home/End/PgUp/PgDn are canvas keys.
    if (-not $Arg1) { Write-Error "Usage: canvas-key <vk_hex>"; exit 1 }
    $vk = [Convert]::ToInt32($Arg1, 16)
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $cv = Find-Canvas $h
    if ($cv -eq [IntPtr]::Zero) { Write-Error "canvas not found"; exit 1 }
    Post-Key $cv $vk
    Write-Host "Posted VK 0x$($vk.ToString('X2')) to canvas HWND 0x$($cv.ToInt64().ToString('X8'))"
  }
  'find-dialog' {
    # Look for an active dialog (class "#32770") that's a child of the litepdf top-level window
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    # Find any "#32770" dialog window (MessageBox uses this class)
    $dlg = [W.U32]::FindWindow("#32770", [String]::Empty)
    if ($dlg -eq [IntPtr]::Zero) { Write-Host "(no dialog found)"; exit 0 }
    $title = New-Object System.Text.StringBuilder 256
    [void][W.U32]::GetWindowText($dlg, $title, 256)
    Write-Host ("Dialog HWND=0x{0:X8}  title='{1}'" -f $dlg.ToInt64(), $title.ToString())
    # Try to capture its text content via child enumeration (static control with text)
    $static = [W.U32]::FindWindowEx($dlg, [IntPtr]::Zero, "Static", [String]::Empty)
    while ($static -ne [IntPtr]::Zero) {
      $txt = New-Object System.Text.StringBuilder 1024
      [void][W.U32]::GetWindowText($static, $txt, 1024)
      $t = $txt.ToString()
      if ($t.Length -gt 0 -and $t -ne 'LitePDF') { Write-Host "  Text: $t" }
      $static = [W.U32]::FindWindowEx($dlg, $static, "Static", [String]::Empty)
    }
  }
  'dismiss-dialog' {
    # Send Enter to the active dialog to dismiss it (default = OK button)
    $dlg = [W.U32]::FindWindow("#32770", [String]::Empty)
    if ($dlg -eq [IntPtr]::Zero) { Write-Error "no dialog found"; exit 1 }
    [void][W.U32]::SetForegroundWindow($dlg)
    Start-Sleep -Milliseconds 150
    $WM_KEYDOWN = 0x0100; $WM_KEYUP = 0x0101
    [void][W.U32]::PostMessage($dlg, $WM_KEYDOWN, [IntPtr]0x0D, [IntPtr]0)  # VK_RETURN
    [void][W.U32]::PostMessage($dlg, $WM_KEYUP, [IntPtr]0x0D, [IntPtr]0x40000000)
    Write-Host "Sent VK_RETURN to dialog HWND 0x$($dlg.ToInt64().ToString('X8'))"
  }
  'find-bar-state' {
    # Locate a LitePDFFindBar child of the main window, report its
    # presence / visibility / rect as one line of JSON on stdout. Missing
    # window reports present=false rather than a non-zero exit, so
    # callers can poll without try/catch noise. counter is the text of the bar's
    # one Static child, "3 / 57" (#274); it is kept up to date while the bar is hidden.
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) {
      Write-Output '{"present":false,"visible":false}'
      exit 0
    }
    $fb = [W.U32]::FindWindowEx($h, [IntPtr]::Zero, "LitePDFFindBar", [String]::Empty)
    if ($fb -eq [IntPtr]::Zero) {
      Write-Output '{"present":false,"visible":false}'
      exit 0
    }
    $vis = [W.U32]::IsWindowVisible($fb)
    $r = New-Object W.U32+RECT
    [void][W.U32]::GetWindowRect($fb, [ref]$r)
    $counter = Find-ChildByClass $fb 'Static'
    $obj = [ordered]@{
      present = $true
      visible = [bool]$vis
      counter = $(if ($counter -ne [IntPtr]::Zero) { Read-ControlText $counter } else { $null })
      rect    = @{ left = $r.Left; top = $r.Top; right = $r.Right; bottom = $r.Bottom }
    }
    $obj | ConvertTo-Json -Compress
  }
  'find-open' {
    # Convenience: post WM_COMMAND IDM_FIND (40042) and return. Smoke
    # test has its own send-cmd call; this wrapper exists so a human
    # running the script manually doesn't need to remember the magic id.
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $WM_COMMAND = 0x0111
    [void][W.U32]::PostMessage($h, $WM_COMMAND, [IntPtr]40042, [IntPtr]0)
    Write-Host "Posted IDM_FIND to HWND 0x$($h.ToInt64().ToString('X8'))"
  }
  'cross-tab-find' {
    # Phase 6 Task 14: post WM_COMMAND IDM_CROSS_TAB_FIND (40045). This
    # shows the bottom-docked ResultsPanel (creating height on first call).
    # Caller is responsible for the subsequent assertions (results-panel-state
    # below) — this action is intentionally fire-and-forget so it composes
    # into scripted UX tours the same way find-open does.
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $WM_COMMAND = 0x0111
    [void][W.U32]::PostMessage($h, $WM_COMMAND, [IntPtr]40045, [IntPtr]0)
    Write-Host "Posted IDM_CROSS_TAB_FIND to HWND 0x$($h.ToInt64().ToString('X8'))"
  }
  'results-panel-state' {
    # Report whether the bottom-docked ResultsPanel child is present and
    # visible. Contract matches find-bar-state: stdout is always one line
    # of JSON, missing state reports present=false rather than a non-zero
    # exit so smoke-test can poll without try/catch noise.
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) {
      Write-Output '{"present":false,"visible":false}'
      exit 0
    }
    $rp = [W.U32]::FindWindowEx($h, [IntPtr]::Zero, "LitePDFResultsPanel", [String]::Empty)
    if ($rp -eq [IntPtr]::Zero) {
      Write-Output '{"present":false,"visible":false}'
      exit 0
    }
    $vis = [W.U32]::IsWindowVisible($rp)
    $r = New-Object W.U32+RECT
    [void][W.U32]::GetWindowRect($rp, [ref]$r)
    # LVM_GETITEMCOUNT (0x1004) passes no pointer, so it is safe across processes.
    $rows = -1
    $list = Find-ChildByClass $rp 'SysListView32'
    if ($list -ne [IntPtr]::Zero) {
      $rows = [W.U32]::SendMessage($list, 0x1004, [IntPtr]::Zero, [IntPtr]::Zero).ToInt32()
    }
    $obj = [ordered]@{
      present = $true
      visible = [bool]$vis
      rows    = $rows
      rect    = @{ left = $r.Left; top = $r.Top; right = $r.Right; bottom = $r.Bottom }
    }
    $obj | ConvertTo-Json -Compress
  }
  'results-query' {
    # Type <text> into the results panel's query box and press Enter in it, as page-box-go
    # does for the page box. The box's subclass submits on VK_RETURN (ResultsPanel.cpp).
    if (-not $Arg1) { Write-Error "Usage: results-query <text>"; exit 1 }
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $rp = Find-ChildByClass $h 'LitePDFResultsPanel'
    if ($rp -eq [IntPtr]::Zero) { Write-Error "results panel not found"; exit 1 }
    $edit = Find-ChildByClass $rp 'Edit'
    if ($edit -eq [IntPtr]::Zero) { Write-Error "results panel edit not found"; exit 1 }
    $WM_SETTEXT = 0x000C
    [void][W.U32]::SendMessage($edit, $WM_SETTEXT, [IntPtr]::Zero, [string]$Arg1)
    Post-Key $edit 0x0D
    Write-Host "Posted results-query '$Arg1' to HWND 0x$($edit.ToInt64().ToString('X8'))"
  }
  'results-click' {
    # Click row <n> (0-based) of the results list; the row must be scrolled into view. Its
    # place comes from the header's height and the row height, which
    # LVM_APPROXIMATEVIEWRECT gives without a pointer into litepdf (LVM_GETITEMRECT needs one).
    if (-not $Arg1) { Write-Error "Usage: results-click <row>"; exit 1 }
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) { Write-Error "litepdf window not found"; exit 1 }
    $rp = Find-ChildByClass $h 'LitePDFResultsPanel'
    if ($rp -eq [IntPtr]::Zero) { Write-Error "results panel not found"; exit 1 }
    $list = Find-ChildByClass $rp 'SysListView32'
    if ($list -eq [IntPtr]::Zero) { Write-Error "results list not found"; exit 1 }
    $LVM_APPROXIMATEVIEWRECT = 0x1040
    $h1, $h2 = 1, 2 | ForEach-Object {
      ([W.U32]::SendMessage($list, $LVM_APPROXIMATEVIEWRECT, [IntPtr]$_, [IntPtr](-1)).ToInt64() -shr 16) -band 0xFFFF
    }
    $rowH = $h2 - $h1
    $top = 0
    $header = Find-ChildByClass $list 'SysHeader32'
    if ($header -ne [IntPtr]::Zero) {
      $r = New-Object W.U32+RECT
      [void][W.U32]::GetWindowRect($header, [ref]$r)
      $top = $r.Bottom - $r.Top
    }
    $y = [int]($top + $rowH * ([int]$Arg1 + 0.5))
    [void][W.U32]::PostMessage($list, 0x0201, [IntPtr]1, (Pack-Lparam 20 $y))   # WM_LBUTTONDOWN
    [void][W.U32]::PostMessage($list, 0x0202, [IntPtr]0, (Pack-Lparam 20 $y))   # WM_LBUTTONUP
    Write-Host "Clicked results row $Arg1 at y $y (header $top, row $rowH)"
  }
  'tab-enum' {
    # Unlike sibling actions (capture, sendkey, ...), this action must
    # never exit non-zero on "window not found" — smoke-test polls with
    # retry and treats empty JSON as "not up yet". The contract is:
    # stdout is always exactly one line of valid JSON; any missing-state
    # reports as count=0 rather than throwing. The one exception: once the
    # tab control is found, failing to read litepdf's memory (OpenProcess,
    # VirtualAllocEx, Write/ReadProcessMemory) throws with the reason, since
    # a process that vanished mid-read is a result, not "not up yet" (#155).
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) {
      Write-Output '{"count":0,"active":-1,"labels":[]}'
      exit 0
    }
    Tab-Enum $h
  }
  'copy-dialog-state' {
    # #258: one line of JSON, exit 0 even when the window is missing (present=false).
    # owner_enabled is IsWindowEnabled(main): a waiting copy disables the main window.
    $h = Get-LitePdfHwnd
    if ($h -eq [IntPtr]::Zero) {
      Write-Output '{"present":false,"title":"","owner_enabled":false}'
      exit 0
    }
    $dlg = Find-CopyDialog $h
    $title = ''
    if ($dlg -ne [IntPtr]::Zero) {
      $sb = New-Object System.Text.StringBuilder 256
      [void][W.U32]::GetWindowText($dlg, $sb, 256)
      $title = $sb.ToString()
    }
    $obj = [ordered]@{
      present       = ($dlg -ne [IntPtr]::Zero)
      title         = $title
      owner_enabled = [bool][W.CopyDlg]::IsWindowEnabled($h)
    }
    Write-Output ($obj | ConvertTo-Json -Compress)
  }
  'copy-dialog-esc' {
    # #258: post a bare Esc to the copy progress window. A posted key goes through
    # litepdf's message loop, so IsDialogMessageW turns it into IDCANCEL only if it
    # runs before the accelerators (spec 5.4). Posting to the dialog's own HWND ends
    # the copy even when the dialog is not the foreground window (probed 2026-12-21:
    # another window held the foreground, and the copy ended 0.3 s after the post).
    # Unlike send-cmd and Post-Key, both PostMessageW results are checked: a lost Esc
    # must not read as a surviving mutant. Exit 2: no dialog; exit 3: a post failed
    # (except a key-up to a closed window, below).
    $h = Get-LitePdfHwnd
    $dlg = Find-CopyDialog $h
    if ($dlg -eq [IntPtr]::Zero) { Write-Error "no copy progress window found"; exit 2 }
    $WM_KEYDOWN = 0x0100; $WM_KEYUP = 0x0101; $VK_ESCAPE = 0x1B
    $down = [W.CopyDlg]::PostMessageW($dlg, $WM_KEYDOWN, [IntPtr]$VK_ESCAPE, [IntPtr]1)
    if (-not $down) { Write-Error "PostMessageW(WM_KEYDOWN VK_ESCAPE) failed: $([System.Runtime.InteropServices.Marshal]::GetLastWin32Error())"; exit 3 }
    $up = [W.CopyDlg]::PostMessageW($dlg, $WM_KEYUP, [IntPtr]$VK_ESCAPE, [IntPtr]([int64]3221225473))  # 0xC0000001
    $upErr = [System.Runtime.InteropServices.Marshal]::GetLastWin32Error()
    # The key-down alone ends the copy, so the window can be gone before the key-up is
    # posted. Only that error (1400, ERROR_INVALID_WINDOW_HANDLE) passes: the key-down was
    # already queued, and the caller checks that the copy ended.
    if (-not $up -and $upErr -ne 1400) { Write-Error "PostMessageW(WM_KEYUP VK_ESCAPE) failed: $upErr"; exit 3 }
    Write-Host "Posted VK_ESCAPE to copy dialog HWND 0x$($dlg.ToInt64().ToString('X8'))"
    exit 0   # set $LASTEXITCODE: an in-process caller must not read an earlier command's code
  }
  default { Write-Error "Unknown action: $Action"; exit 1 }
}
