# From the source root, after a Release x64 build:
# powershell -NoProfile -File .\tools\package_portable.ps1
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$root = Split-Path -Parent $PSScriptRoot
$bin = Join-Path $root 'bin'
$exe = Join-Path $bin 'MyMusic.exe'
$version = (Get-Item -LiteralPath $exe).VersionInfo.FileVersion
if ($version -notmatch '^\d+\.\d+\.\d+$') { throw 'Missing file version' }
if (-not ([IO.File]::ReadAllText((Join-Path $root 'CMakeLists.txt'))).Contains("project(MyMusic VERSION $version ")) {
    throw 'Build version differs from CMakeLists.txt'
}
$pe = [IO.File]::ReadAllBytes($exe)
if ([BitConverter]::ToUInt16($pe, [BitConverter]::ToInt32($pe, 60) + 4) -ne 0x8664) {
    throw 'Expected a Windows x64 executable'
}
$release = Join-Path $root 'build\Release\MyMusic.exe'
if ((Get-FileHash -LiteralPath $exe).Hash -ne (Get-FileHash -LiteralPath $release).Hash) {
    throw 'Build the MyMusicBin Release target first'
}
# Never zip the working bin directory. The user's playlist, caches and backups
# stay local. An empty marker opts into portable storage on first launch.
$files = @('MyMusic.exe','7z.dll','LICENSE','README.md','docs/guide.md','docs/navidrome.md','docs/performance.md','docs/MonkeyAudio-LICENSE.txt','docs/7-Zip.txt','docs/zlib.txt',
           'artwork/mymusic.png','artwork/封面2.png','artwork/screenshot.png',
           'artwork/mini.png','artwork/equalizer.png','artwork/themes.png','artwork/navidrome.png')
foreach ($file in $files) {
    $source = if ($file -eq '7z.dll') { 'third_party/7zip/7z.dll' } else { $file }
    if ($file -ne 'MyMusic.exe' -and (Get-FileHash -LiteralPath (Join-Path $root $source)).Hash -ne
        (Get-FileHash -LiteralPath (Join-Path $bin $file)).Hash) { throw "Outdated file in bin: $file" }
}
$archive = Join-Path $root "MyMusic-$version-Windows-x64-Portable.zip"
if (Test-Path -LiteralPath $archive) {throw "Refusing to replace $archive"}
$zip = [IO.Compression.ZipFile]::Open($archive,[IO.Compression.ZipArchiveMode]::Create,[Text.Encoding]::UTF8)
try {
    foreach ($file in $files) {
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,(Join-Path $bin $file),$file,
            [IO.Compression.CompressionLevel]::Optimal)
    }
    [void]$zip.CreateEntry('MyMusic.playlist')
    [void]$zip.CreateEntry('cache/covers/')
} finally { $zip.Dispose() }

$zip = [IO.Compression.ZipFile]::OpenRead($archive)
try {
    if ($zip.Entries.Count -ne $files.Count+2 -or $zip.GetEntry('MyMusic.playlist').Length -ne 0 -or
        $zip.GetEntry('cache/covers/').Length -ne 0) { throw 'Unexpected archive structure' }
    foreach ($file in $files) {
        $stream = $zip.GetEntry($file).Open()
        try {
            if ((Get-FileHash -InputStream $stream).Hash -ne (Get-FileHash -LiteralPath (Join-Path $bin $file)).Hash) {
                throw "Archive verification failed for $file"
            }
        } finally { $stream.Dispose() }
    }
} finally { $zip.Dispose() }
Get-FileHash -LiteralPath $archive -Algorithm SHA256
