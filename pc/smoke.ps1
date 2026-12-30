$ErrorActionPreference = 'Stop'
$dir = [IO.Directory]::CreateDirectory([IO.Path]::Combine([IO.Path]::GetTempPath(), 'pc test ' + [guid]::NewGuid()))
try {
    & "$PSScriptRoot\m.bat" --smoke $dir.FullName
    if ($LASTEXITCODE) { throw 'PC smoke build failed' }
    $hex = (Get-Content "$PSScriptRoot\smoke.hex" -Raw).Trim()
    [byte[]]$program = $hex -split '\s+' | ForEach-Object { [Convert]::ToByte($_,16) }
    [IO.File]::WriteAllBytes((Join-Path $dir.FullName 'TEST.COM'),$program)
    Push-Location $dir.FullName
    try {
        & .\pc.exe -r:. -C:50 TEST.COM ABC
        if ($LASTEXITCODE -ne 75) { throw "Expected guest exit 75, got $LASTEXITCODE" }
    } finally { Pop-Location }
    'PC SDL smoke test passed.'
} finally {
    $dir.Delete($true)
}
