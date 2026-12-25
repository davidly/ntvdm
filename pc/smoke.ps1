# Check the DOS command tail, keyboard, exit status and window lifetime.
$ErrorActionPreference = 'Stop'
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class IBMPCTest {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern IntPtr FindWindow(string cls, string name);
    [DllImport("user32.dll")]
    public static extern IntPtr SendMessage(IntPtr hwnd, int msg, int key, int flags);
    [DllImport("user32.dll")]
    public static extern int GetWindowLong(IntPtr hwnd, int index);
    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hwnd, [Out] int[] rect);
    [DllImport("user32.dll")]
    public static extern IntPtr MonitorFromWindow(IntPtr hwnd, int flags);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern bool GetMonitorInfo(IntPtr monitor, [In,Out] int[] info);
    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr hwnd, int msg, int key, int flags);
}
"@
function Get-CrtWindow { [IBMPCTest]::FindWindow('IBMPCCRT', 'IBM PC') }
if ((Get-CrtWindow) -ne [IntPtr]::Zero) { throw 'Close existing IBMPC windows before this test.' }
$dir = [IO.Directory]::CreateDirectory([IO.Path]::Combine([IO.Path]::GetTempPath(), 'pc test ' + [guid]::NewGuid()))
try {
    # Check the first non-space argument letter, then return the BIOS
    # keystroke (folded to uppercase) via DOS function 4Ch.
    [byte[]]$program = @(
        0xbe,0x81,0, 0xac, 0x3c,0x20, 0x74,0xfb, 0x24,0xdf, 0x3c,65, 0x75,10,
        0x31,0xc0, 0xcd,0x16, 0x24,0xdf, 0xb4,0x4c, 0xcd,0x21,
        0xb8,1,0x4c, 0xcd,0x21
    )
    [IO.File]::WriteAllBytes((Join-Path $dir.FullName 'test.com'),$program)
    $p = Start-Process -WindowStyle Hidden -PassThru -WorkingDirectory $dir.FullName -FilePath (Join-Path $PSScriptRoot 'pc.exe') -ArgumentList 'test.com ABC'
    for ($i=0; $i -lt 100 -and !$p.HasExited; $i++) {
        Start-Sleep -Milliseconds 50
        $window = Get-CrtWindow
        if ($window -ne [IntPtr]::Zero) { break }
    }
    if (!$window -or $p.HasExited) { throw "No CRT, exit code $($p.ExitCode)" }
    Start-Sleep -Milliseconds 300
    $before = [int[]]::new(4)
    $after = [int[]]::new(4)
    $monitor = [int[]]::new(10)
    $monitor[0] = 40
    $id = [IBMPCTest]::MonitorFromWindow($window,2)
    if (![IBMPCTest]::GetMonitorInfo($id,$monitor) -or ![IBMPCTest]::GetWindowRect($window,$before)) {
        throw 'Cannot query monitor or CRT bounds'
    }
    # F11 down, auto-repeat and release must toggle once without reaching DOS.
    [void][IBMPCTest]::SendMessage($window,0x100,122,0x570001)
    [void][IBMPCTest]::SendMessage($window,0x100,122,0x40570001)
    [void][IBMPCTest]::SendMessage($window,0x101,122,0xC0570001)
    if (([IBMPCTest]::GetWindowLong($window,-16) -band 0xCF0000) -or
        ![IBMPCTest]::GetWindowRect($window,$after) -or "$after" -ne "$($monitor[1..4])") {
        throw "Expected borderless monitor bounds $($monitor[1..4]), got $after"
    }
    [void][IBMPCTest]::SendMessage($window,0x100,122,0x570001)
    [void][IBMPCTest]::SendMessage($window,0x101,122,0xC0570001)
    if (!([IBMPCTest]::GetWindowLong($window,-16) -band 0xCF0000) -or
        ![IBMPCTest]::GetWindowRect($window,$after) -or "$after" -ne "$before") {
        throw "Expected restored window bounds $before, got $after"
    }
    if (![IBMPCTest]::PostMessage($window,0x100,75,0x250001)) { throw 'Sending K failed' }
    if (!$p.WaitForExit(5000) -or $p.ExitCode -ne 75 -or (Get-CrtWindow) -ne [IntPtr]::Zero) {
        throw "Expected window closure and exit code 75, got $($p.ExitCode)"
    }
    'IBMPC smoke test passed.'
} finally {
    if ($window -and $p -and !$p.HasExited) {
        [void][IBMPCTest]::PostMessage($window,0x10,0,0)
        [void]$p.WaitForExit(2000)
    }
    [IO.File]::Delete((Join-Path $dir.FullName 'test.com'))
    $dir.Delete()
}
