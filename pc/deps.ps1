# m.bat sets the default locations. Allow offline builds with local SDKs.
$ErrorActionPreference = 'Stop'
$cache = Join-Path $env:LOCALAPPDATA 'ntvdm'
function Get-Archive($url,$digest) {
    New-Item -ItemType Directory -Force $cache | Out-Null
    $file = Join-Path $cache ($url.Split('/')[-1])
    if (!(Test-Path $file)) {
        Invoke-WebRequest -UseBasicParsing $url -OutFile $file
    }
    if ((Get-FileHash $file -Algorithm SHA256).Hash -ne $digest) {
        throw "Unexpected SHA-256 for $file"
    }
    return $file
}
if (!(Test-Path "$env:SDL2_DIR\include\SDL.h")) {
    if ($env:SDL2_DIR -ne "$cache\SDL2-2.32.10") { throw 'Check SDL2_DIR' }
    $file = Get-Archive 'https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-devel-2.32.10-VC.zip' 'af347939395a58b365846aaea27391e69f9ec9d4dd650d6ac40802159b418a6e'
    Expand-Archive -Path $file -DestinationPath $cache -Force
}
& "$PSScriptRoot\font.ps1"
