param(
    [string]$Configuration = 'Release'
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$exePath = Join-Path $root "build\$Configuration\TrayNote.exe"
if (-not (Test-Path $exePath)) {
    throw "Executable not found: $exePath. Build the project first."
}

$noteFilePath = 'D:\syn\LWF\记事本.txt'
$noteFileName = '记事本.txt'

Add-Type @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

public static class TrayNoteTestNative {
    public delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);

    [StructLayout(LayoutKind.Sequential)]
    public struct RECT {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct NOTIFYICONIDENTIFIER {
        public uint cbSize;
        public IntPtr hWnd;
        public uint uID;
        public Guid guidItem;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct MENUITEMINFOW {
        public uint cbSize;
        public uint fMask;
        public uint fType;
        public uint fState;
        public uint wID;
        public IntPtr hSubMenu;
        public IntPtr hbmpChecked;
        public IntPtr hbmpUnchecked;
        public IntPtr dwItemData;
        public string dwTypeData;
        public uint cch;
        public IntPtr hbmpItem;
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr FindWindow(string className, string windowTitle);

    [DllImport("user32.dll")]
    public static extern bool EnumWindows(EnumWindowsProc callback, IntPtr lParam);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetClassName(IntPtr hWnd, StringBuilder className, int maxCount);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetWindowText(IntPtr hWnd, StringBuilder text, int maxCount);

    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern bool IsWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr hWnd, uint message, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern IntPtr SendMessage(IntPtr hWnd, uint message, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint processId);

    [DllImport("user32.dll")]
    public static extern bool SetCursorPos(int x, int y);

    [DllImport("user32.dll")]
    public static extern int GetMenuItemCount(IntPtr hMenu);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern bool GetMenuItemInfoW(IntPtr hMenu, uint item, bool byPosition, ref MENUITEMINFOW itemInfo);

    [DllImport("user32.dll")]
    public static extern bool GetMenuItemRect(IntPtr hWnd, IntPtr hMenu, uint item, out RECT itemRect);

    [DllImport("user32.dll")]
    public static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extraInfo);

    [DllImport("shell32.dll")]
    public static extern int Shell_NotifyIconGetRect(ref NOTIFYICONIDENTIFIER identifier, out RECT iconLocation);

    public static uint GetProcessId(IntPtr hWnd) {
        uint processId;
        GetWindowThreadProcessId(hWnd, out processId);
        return processId;
    }

    // 找出所有可见的、类名匹配的窗口句柄。
    public static IntPtr[] FindVisibleWindowsByClass(string targetClass) {
        List<IntPtr> result = new List<IntPtr>();
        EnumWindows(delegate(IntPtr hWnd, IntPtr lParam) {
            if (!IsWindowVisible(hWnd)) {
                return true;
            }

            StringBuilder className = new StringBuilder(256);
            GetClassName(hWnd, className, className.Capacity);
            if (className.ToString() == targetClass) {
                result.Add(hWnd);
            }
            return true;
        }, IntPtr.Zero);
        return result.ToArray();
    }

    // 找出标题里包含指定文本的记事本窗口。
    public static IntPtr[] FindNotepadWindowsFor(string fileNamePart) {
        List<IntPtr> result = new List<IntPtr>();
        EnumWindows(delegate(IntPtr hWnd, IntPtr lParam) {
            if (!IsWindowVisible(hWnd)) {
                return true;
            }

            StringBuilder className = new StringBuilder(256);
            GetClassName(hWnd, className, className.Capacity);
            if (className.ToString() != "Notepad") {
                return true;
            }

            StringBuilder title = new StringBuilder(512);
            GetWindowText(hWnd, title, title.Capacity);
            if (title.ToString().IndexOf(fileNamePart, StringComparison.OrdinalIgnoreCase) >= 0) {
                result.Add(hWnd);
            }
            return true;
        }, IntPtr.Zero);
        return result.ToArray();
    }

    public static string GetWindowTitle(IntPtr hWnd) {
        StringBuilder title = new StringBuilder(512);
        GetWindowText(hWnd, title, title.Capacity);
        return title.ToString();
    }
}
'@

$trayCallbackMessage = 0x8001
$trayIconId = [IntPtr]1
$wmLeftButtonUp = [IntPtr]0x0202
$wmRightButtonUp = [IntPtr]0x0205
$wmClose = 0x0010
$menuExitCommand = [uint32]2000
$menuStartupCommand = [uint32]2001

$runKeyPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$startupValueName = 'TrayNote'

$script:passCount = 0
$script:failCount = 0
$script:originalStartupValue = $null
$script:originalStartupExists = $false
$script:process = $null
$script:trayWindow = [IntPtr]::Zero
$script:notepadWindowsToClose = New-Object System.Collections.Generic.List[IntPtr]

function Write-TestResult {
    param(
        [bool]$Condition,
        [string]$Message
    )

    if ($Condition) {
        $script:passCount++
        Write-Host "PASS: $Message"
    } else {
        $script:failCount++
        Write-Host "FAIL: $Message"
    }
}

function Get-TrayWindow {
    param([int]$ProcessId)

    $window = [TrayNoteTestNative]::FindWindow('TrayNoteWindowClass', 'TrayNote')
    if ($window -eq [IntPtr]::Zero) {
        return [IntPtr]::Zero
    }

    if ([TrayNoteTestNative]::GetProcessId($window) -ne $ProcessId) {
        return [IntPtr]::Zero
    }

    return $window
}

function Wait-TrayWindow {
    param(
        [int]$ProcessId,
        [int]$TimeoutMilliseconds = 10000
    )

    $deadline = [DateTime]::UtcNow.AddMilliseconds($TimeoutMilliseconds)
    while ([DateTime]::UtcNow -lt $deadline) {
        $window = Get-TrayWindow -ProcessId $ProcessId
        if ($window -ne [IntPtr]::Zero) {
            return $window
        }
        Start-Sleep -Milliseconds 100
    }

    return [IntPtr]::Zero
}

function Test-TrayIconRegistered {
    param([IntPtr]$TrayWindow)

    $identifier = New-Object TrayNoteTestNative+NOTIFYICONIDENTIFIER
    $identifier.cbSize = [System.Runtime.InteropServices.Marshal]::SizeOf($identifier)
    $identifier.hWnd = $TrayWindow
    $identifier.uID = 1
    $identifier.guidItem = [Guid]::Empty

    $iconRect = New-Object TrayNoteTestNative+RECT
    $result = [TrayNoteTestNative]::Shell_NotifyIconGetRect([ref]$identifier, [ref]$iconRect)
    return $result -eq 0
}

function Get-StartupValue {
    $value = (Get-ItemProperty -Path $runKeyPath -Name $startupValueName -ErrorAction SilentlyContinue).$startupValueName
    if ($null -eq $value) {
        return $null
    }

    $text = [string]$value
    if ($text.Length -eq 0) {
        return $null
    }
    return $text
}

function Set-StartupValue {
    param([object]$Value)

    $text = if ($null -eq $Value) { $null } else { [string]$Value }
    if ($null -eq $text -or $text.Length -eq 0) {
        Remove-ItemProperty -Path $runKeyPath -Name $startupValueName -ErrorAction SilentlyContinue
        return
    }

    if (-not (Test-Path $runKeyPath)) {
        New-Item -Path $runKeyPath -Force | Out-Null
    }
    Set-ItemProperty -Path $runKeyPath -Name $startupValueName -Value $text -Type String
}

function Invoke-TrayMenuItem {
    param(
        [IntPtr]$TrayWindow,
        [uint32]$CommandId,
        [int]$TimeoutMilliseconds = 5000
    )

    [TrayNoteTestNative]::SetCursorPos(100, 100) | Out-Null
    [TrayNoteTestNative]::PostMessage(
        $TrayWindow,
        $trayCallbackMessage,
        $trayIconId,
        $wmRightButtonUp) | Out-Null

    $trayProcessId = [TrayNoteTestNative]::GetProcessId($TrayWindow)
    $menuWindow = [IntPtr]::Zero
    $deadline = [DateTime]::UtcNow.AddMilliseconds($TimeoutMilliseconds)

    while ([DateTime]::UtcNow -lt $deadline) {
        $candidate = [TrayNoteTestNative]::FindWindow('#32768', $null)
        if ($candidate -ne [IntPtr]::Zero -and
            [TrayNoteTestNative]::GetProcessId($candidate) -eq $trayProcessId) {
            $menuWindow = $candidate
            break
        }
        Start-Sleep -Milliseconds 50
    }

    if ($menuWindow -eq [IntPtr]::Zero) {
        return $false
    }

    $menuHandle = [TrayNoteTestNative]::SendMessage(
        $menuWindow,
        0x01E1,
        [IntPtr]::Zero,
        [IntPtr]::Zero)
    if ($menuHandle -eq [IntPtr]::Zero) {
        return $false
    }

    $itemCount = [TrayNoteTestNative]::GetMenuItemCount($menuHandle)
    $itemIndex = -1
    for ($index = 0; $index -lt $itemCount; $index++) {
        $itemInfo = New-Object TrayNoteTestNative+MENUITEMINFOW
        $itemInfo.cbSize = [System.Runtime.InteropServices.Marshal]::SizeOf($itemInfo)
        $itemInfo.fMask = 0x00000002
        if ([TrayNoteTestNative]::GetMenuItemInfoW(
                $menuHandle,
                [uint32]$index,
                $true,
                [ref]$itemInfo) -and
            $itemInfo.wID -eq $CommandId) {
            $itemIndex = $index
            break
        }
    }

    if ($itemIndex -lt 0) {
        return $false
    }

    $itemRect = New-Object TrayNoteTestNative+RECT
    if (-not [TrayNoteTestNative]::GetMenuItemRect(
            $menuWindow,
            $menuHandle,
            [uint32]$itemIndex,
            [ref]$itemRect)) {
        return $false
    }

    $clickX = [int](($itemRect.Left + $itemRect.Right) / 2)
    $clickY = [int](($itemRect.Top + $itemRect.Bottom) / 2)
    [TrayNoteTestNative]::SetCursorPos($clickX, $clickY) | Out-Null
    Start-Sleep -Milliseconds 150
    [TrayNoteTestNative]::mouse_event(0x0002, 0, 0, 0, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 50
    [TrayNoteTestNative]::mouse_event(0x0004, 0, 0, 0, [UIntPtr]::Zero)

    $deadline = [DateTime]::UtcNow.AddSeconds(3)
    while ([DateTime]::UtcNow -lt $deadline) {
        if (-not [TrayNoteTestNative]::IsWindow($menuWindow)) {
            return $true
        }
        Start-Sleep -Milliseconds 50
    }

    return $false
}

function Wait-StartupState {
    param(
        [bool]$Enabled,
        [int]$TimeoutMilliseconds = 5000
    )

    $deadline = [DateTime]::UtcNow.AddMilliseconds($TimeoutMilliseconds)
    while ([DateTime]::UtcNow -lt $deadline) {
        $value = Get-StartupValue
        if ($Enabled -and $null -ne $value) {
            return $value
        }
        if (-not $Enabled -and $null -eq $value) {
            return $null
        }
        Start-Sleep -Milliseconds 100
    }

    return Get-StartupValue
}

function Invoke-TrayLeftClick {
    param([IntPtr]$TrayWindow)

    [TrayNoteTestNative]::SendMessage(
        $TrayWindow,
        $trayCallbackMessage,
        $trayIconId,
        $wmLeftButtonUp) | Out-Null
    # 程序内部对连续点击做了 300ms 去重，测试里隔开，模拟真实的两次点击。
    Start-Sleep -Milliseconds 600
}

function Close-NotepadWindows {
    param([IntPtr[]]$Windows)

    foreach ($window in $Windows) {
        if ([TrayNoteTestNative]::IsWindow($window)) {
            [TrayNoteTestNative]::PostMessage($window, $wmClose, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
        }
    }
}

function Stop-TestNotepads {
    # 关闭测试期间打开的记事本窗口，未保存提示可能会出现，用强制结束兜底。
    Close-NotepadWindows -Windows $script:notepadWindowsToClose.ToArray()
    Start-Sleep -Milliseconds 500

    foreach ($window in $script:notepadWindowsToClose.ToArray()) {
        if ([TrayNoteTestNative]::IsWindow($window)) {
            $processId = [TrayNoteTestNative]::GetProcessId($window)
            Stop-Process -Id $processId -Force -ErrorAction SilentlyContinue
        }
    }
}

$script:preExistingNotepadIds = @()

try {
    $script:originalStartupValue = Get-StartupValue
    $script:originalStartupExists = $null -ne $script:originalStartupValue

    # 测试前把已打开的记事本窗口记下来，后续只看测试自己新开出来的窗口。
    $script:preExistingNotepadIds = @(
        [TrayNoteTestNative]::FindNotepadWindowsFor($noteFileName) |
            ForEach-Object { $_.ToInt64() }
    )

    $script:process = Start-Process -FilePath $exePath -PassThru
    $script:trayWindow = Wait-TrayWindow -ProcessId $script:process.Id

    Write-TestResult ($script:trayWindow -ne [IntPtr]::Zero) 'tray window created'
    if ($script:trayWindow -eq [IntPtr]::Zero) {
        throw 'Tray window was not created.'
    }
    Write-TestResult (Test-TrayIconRegistered -TrayWindow $script:trayWindow) 'tray icon registered'

    # 单实例：再启动一个进程应立刻自行退出，进程数保持为 1。
    Start-Process -FilePath $exePath | Out-Null
    $singleInstanceKept = $false
    $deadline = [DateTime]::UtcNow.AddSeconds(5)
    while ([DateTime]::UtcNow -lt $deadline) {
        $instances = @(Get-Process -Name 'TrayNote' -ErrorAction SilentlyContinue)
        if ($instances.Count -eq 1) {
            $singleInstanceKept = $true
            break
        }
        Start-Sleep -Milliseconds 100
    }
    Start-Sleep -Milliseconds 500
    $finalInstances = @(Get-Process -Name 'TrayNote' -ErrorAction SilentlyContinue)
    $stillAlive = $null -ne (Get-Process -Id $script:process.Id -ErrorAction SilentlyContinue)
    Write-TestResult `
        ($singleInstanceKept -and $finalInstances.Count -eq 1 -and $stillAlive) `
        'second launch exits and keeps a single tray icon'

    # 先确保笔记文件没有被打开，这样第一次点击才会真的去启动记事本。
    $alreadyOpen = @(Get-Process -Name 'notepad' -ErrorAction SilentlyContinue)
    foreach ($item in $alreadyOpen) {
        $windows = @([TrayNoteTestNative]::FindNotepadWindowsFor($noteFileName))
        if ($windows.Count -gt 0) {
            Close-NotepadWindows -Windows $windows
            Start-Sleep -Milliseconds 500
            foreach ($window in $windows) {
                if ([TrayNoteTestNative]::IsWindow($window)) {
                    Stop-Process -Id ([TrayNoteTestNative]::GetProcessId($window)) -Force -ErrorAction SilentlyContinue
                }
            }
        }
    }
    Start-Sleep -Milliseconds 300

    $baselineWindows = @([TrayNoteTestNative]::FindNotepadWindowsFor($noteFileName))
    $baselineCount = $baselineWindows.Count
    $baselineProcessIds = @(Get-Process -Name 'notepad' -ErrorAction SilentlyContinue | ForEach-Object { $_.Id })

    # 第一次点击：文件没打开，应该真的启动记事本并打开笔记。
    Invoke-TrayLeftClick -TrayWindow $script:trayWindow

    $openedWindows = @()
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    while ([DateTime]::UtcNow -lt $deadline) {
        $openedWindows = @([TrayNoteTestNative]::FindNotepadWindowsFor($noteFileName))
        if ($openedWindows.Count -gt $baselineCount) {
            break
        }
        Start-Sleep -Milliseconds 200
    }

    foreach ($window in $openedWindows) {
        if ($script:preExistingNotepadIds -notcontains $window.ToInt64()) {
            $script:notepadWindowsToClose.Add($window)
        }
    }

    Write-TestResult ($openedWindows.Count -gt $baselineCount) 'first left click opens the note in Notepad'

    if ($openedWindows.Count -gt 0) {
        $title = [TrayNoteTestNative]::GetWindowTitle($openedWindows[0])
        Write-TestResult ($title.IndexOf($noteFileName, [StringComparison]::OrdinalIgnoreCase) -ge 0) `
            "opened Notepad window title contains the note file name (actual: $title)"
    }

    # 第二次点击：文件已经打开，应该什么都不做。
    Start-Sleep -Milliseconds 800
    $countBeforeSecondClick = @([TrayNoteTestNative]::FindNotepadWindowsFor($noteFileName)).Count
    $processIdsBeforeSecondClick = @(Get-Process -Name 'notepad' -ErrorAction SilentlyContinue | ForEach-Object { $_.Id })

    Invoke-TrayLeftClick -TrayWindow $script:trayWindow
    Start-Sleep -Milliseconds 2500

    $countAfterSecondClick = @([TrayNoteTestNative]::FindNotepadWindowsFor($noteFileName)).Count
    $processIdsAfterSecondClick = @(Get-Process -Name 'notepad' -ErrorAction SilentlyContinue | ForEach-Object { $_.Id })
    $newProcessIds = @($processIdsAfterSecondClick | Where-Object { $processIdsBeforeSecondClick -notcontains $_ })

    Write-TestResult ($countAfterSecondClick -eq $countBeforeSecondClick) `
        'second left click does not open another Notepad window'
    Write-TestResult ($newProcessIds.Count -eq 0) `
        'second left click does not spawn a new Notepad process'

    # 关掉记事本后再点一次，确认能重新打开（检查不是被永久锁死）。
    Close-NotepadWindows -Windows @($openedWindows)
    $closedDeadline = [DateTime]::UtcNow.AddSeconds(8)
    while ([DateTime]::UtcNow -lt $closedDeadline) {
        if (@([TrayNoteTestNative]::FindNotepadWindowsFor($noteFileName)).Count -eq 0) {
            break
        }
        $remaining = @([TrayNoteTestNative]::FindNotepadWindowsFor($noteFileName))
        foreach ($window in $remaining) {
            if ([TrayNoteTestNative]::IsWindow($window)) {
                Stop-Process -Id ([TrayNoteTestNative]::GetProcessId($window)) -Force -ErrorAction SilentlyContinue
            }
        }
        Start-Sleep -Milliseconds 400
    }
    Start-Sleep -Milliseconds 500

    Invoke-TrayLeftClick -TrayWindow $script:trayWindow
    $reopenedWindows = @()
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    while ([DateTime]::UtcNow -lt $deadline) {
        $reopenedWindows = @([TrayNoteTestNative]::FindNotepadWindowsFor($noteFileName))
        if ($reopenedWindows.Count -gt 0) {
            break
        }
        Start-Sleep -Milliseconds 200
    }
    foreach ($window in $reopenedWindows) {
        if ($script:preExistingNotepadIds -notcontains $window.ToInt64()) {
            $script:notepadWindowsToClose.Add($window)
        }
    }
    Write-TestResult ($reopenedWindows.Count -gt 0) 'left click reopens the note after Notepad is closed'

    Close-NotepadWindows -Windows $reopenedWindows
    Start-Sleep -Milliseconds 800

    # 开机自启动菜单项能双向切换并恢复原状态。
    $toggleOnSucceeded = Invoke-TrayMenuItem -TrayWindow $script:trayWindow -CommandId $menuStartupCommand
    $expectedEnabled = -not $script:originalStartupExists
    $startupValue = Wait-StartupState -Enabled $expectedEnabled
    $expectedCommand = '"' + $exePath + '"'
    $startupStateMatches = if ($expectedEnabled) {
        $null -ne $startupValue -and $startupValue -ieq $expectedCommand
    } else {
        $null -eq $startupValue
    }
    Write-TestResult ($toggleOnSucceeded -and $startupStateMatches) 'startup menu toggles the Run registry value'

    $toggleBackSucceeded = Invoke-TrayMenuItem -TrayWindow $script:trayWindow -CommandId $menuStartupCommand
    $restoredValue = Wait-StartupState -Enabled $script:originalStartupExists
    $restoredStateMatches = if ($script:originalStartupExists) {
        $null -ne $restoredValue
    } else {
        $null -eq $restoredValue
    }
    Write-TestResult ($toggleBackSucceeded -and $restoredStateMatches) 'startup menu toggles back to the original state'

    $exitSucceeded = Invoke-TrayMenuItem -TrayWindow $script:trayWindow -CommandId $menuExitCommand
    $processExited = $false
    $deadline = [DateTime]::UtcNow.AddSeconds(5)
    while ([DateTime]::UtcNow -lt $deadline) {
        if ($null -eq (Get-Process -Id $script:process.Id -ErrorAction SilentlyContinue)) {
            $processExited = $true
            break
        }
        Start-Sleep -Milliseconds 100
    }
    Write-TestResult ($exitSucceeded -and $processExited) 'exit menu closes the program'
} finally {
    Stop-TestNotepads

    if ($null -ne $script:process -and
        $null -ne (Get-Process -Id $script:process.Id -ErrorAction SilentlyContinue)) {
        if ($script:trayWindow -ne [IntPtr]::Zero) {
            [TrayNoteTestNative]::PostMessage(
                $script:trayWindow,
                $wmClose,
                [IntPtr]::Zero,
                [IntPtr]::Zero) | Out-Null
            Start-Sleep -Milliseconds 500
        }

        if ($null -ne (Get-Process -Id $script:process.Id -ErrorAction SilentlyContinue)) {
            Stop-Process -Id $script:process.Id -Force
        }
    }

    Set-StartupValue -Value $script:originalStartupValue
}

Write-Host ''
Write-Host "Passed: $script:passCount, Failed: $script:failCount"

if ($script:failCount -gt 0) {
    exit 1
}
exit 0
