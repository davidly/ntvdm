$ErrorActionPreference = 'Stop'
$rom = Join-Path $PSScriptRoot 'CGA.F08'
if (![IO.File]::Exists($rom)) {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    (New-Object Net.WebClient).DownloadFile('https://raw.githubusercontent.com/viler-int10h/vga-text-mode-fonts/master/FONTS/PC-IBM/CGA.F08', $rom)
}
$hash = [Security.Cryptography.SHA256]::Create().ComputeHash([IO.File]::ReadAllBytes($rom))
if ([BitConverter]::ToString($hash).Replace('-', '') -ne 'E1935CD2BFDF0188775E0BCFD9FDC263DCFB17C81FD465CE1C671269F3D6A2A3') {
    throw "Unexpected character ROM. Check $rom and retry."
}
