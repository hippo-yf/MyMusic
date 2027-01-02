# PowerShell 7 on Windows. A separate loopback-only server, with no system service.
# Place the official Windows x64 Navidrome 0.66.0 executable under
# out/navidrome-100k/server before the first run. All generated data stays in out.
param(
    [switch] $ConnectPlayer,
    [switch] $TestRanges,
    [switch] $TestLibraries,
    [switch] $Collection,
    [string] $Source
)
$ErrorActionPreference = 'Stop'
$large = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/navidrome-100k'))
$real = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/navidrome-collection'))
$exe = Join-Path $large 'server/navidrome.exe'
$dir = $large
$port = 4533
if ($Source -and !$Collection) { throw 'Specify -Collection when copying local songs.' }
if ($TestLibraries) {
    if ($TestRanges -or $Collection -or $ConnectPlayer) { throw 'Run -TestLibraries on its own.' }
    $test = Join-Path $PSScriptRoot '../build/Release/view_tests.exe'
    if (!(Test-Path -LiteralPath $test -PathType Leaf)) { throw 'Build view_tests in Release mode first.' }
    $dir = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/navidrome-multi-test'))
    $port = 4536
}
if ($Collection) {
    if ($TestRanges) { throw 'Choose either the collection or the independent range test.' }
    $dir = $real
    $port = 4535
}
if ($TestRanges) {
    if ($ConnectPlayer) { throw 'The range fixture cannot be used as the player profile.' }
    $test = Join-Path $PSScriptRoot '../build/Release/navidrome_tests.exe'
    if (!(Test-Path -LiteralPath $test -PathType Leaf)) { throw 'Build navidrome_tests in Release mode first.' }
    $dir = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/navidrome-ranges'))
    $port = 4534
}
$profilePath = Join-Path $dir 'MyMusic.navidrome'
$userFile = Join-Path $dir 'test-user.xml'
$endpoint = "http://127.0.0.1:$port"
if (!(Test-Path -LiteralPath $exe -PathType Leaf)) {
    throw "Missing Navidrome executable at $exe."
}
if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -ne
    'FF046C56BF9ECDC053E0732DE3EB60145FD0186209E5A84629B6ADFCF4CD8AFF') {
    throw 'This test fixture expects the official Windows x64 Navidrome 0.66.0 binary.'
}

# Work only with explicitly provided MP3 files, matching lyrics and the
# project's full DSD samples. Never give the server access to the source tree.
function Copy-CollectionSample([IO.FileInfo] $InputFile, [string] $Folder) {
    if ($InputFile.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Expected a regular file.' }
    $destination = Join-Path $Folder $InputFile.Name
    if (!(Test-Path -LiteralPath $destination)) {
        [IO.File]::Copy($InputFile.FullName,$destination,$false)
    }
    if ((Get-FileHash -LiteralPath $destination).Hash -ne (Get-FileHash -LiteralPath $InputFile.FullName).Hash) {
        throw "A test copy differs from its source. Original and copy left untouched: $destination"
    }
}
if ($Collection -and $Source) {
    $songs = @(Get-ChildItem -LiteralPath $Source -File -Filter '*.mp3')
    if (!$songs.Count) { throw 'No MP3 tracks in the specified source directory.' }
    $mp3Folder = [IO.Directory]::CreateDirectory("$dir/music/MP3").FullName
    $dsdFolder = [IO.Directory]::CreateDirectory("$dir/music/DSD").FullName
    $lyrics = 0
    foreach ($song in $songs) {
        Copy-CollectionSample $song $mp3Folder
        $lrc = [IO.Path]::ChangeExtension($song.FullName,'.lrc')
        if (Test-Path -LiteralPath $lrc -PathType Leaf) {
            Copy-CollectionSample (Get-Item -LiteralPath $lrc) $mp3Folder
            ++$lyrics
        }
    }
    $dsd = @(Get-ChildItem -LiteralPath "$PSScriptRoot/../测试音频" -Filter 'decaud-*-dsd*.dsf' -File)
    foreach ($sample in $dsd) { Copy-CollectionSample $sample $dsdFolder }
    Write-Output "Verified $($songs.Count) MP3, $lyrics LRC and $($dsd.Count) DSF files."
}
if ($Collection -and !(Test-Path -LiteralPath "$dir/music/MP3" -PathType Container)) {
    throw 'Use -Collection -Source <your MP3 folder> to prepare the collection on first use.'
}
$listener = Get-NetTCPConnection -LocalPort $port -State Listen -ErrorAction SilentlyContinue
$server = $null
try {
    if ($listener) {
        if ($TestRanges -or $TestLibraries -or $listener.LocalAddress -ne '127.0.0.1' -or (Get-Process -Id $listener.OwningProcess).Path -ne $exe) {
            throw "Another server is using port $port."
        }
    } else {
        $musicPath = "$dir\music"
        if ($TestLibraries) {
            # Same artist, two albums, each in its own music folder.
            & "$PSScriptRoot/navidrome_library.ps1" -Root "$dir/tracks" -Albums 2
            $musicPath = "$dir\tracks\歌手 001\专辑 0001"
        } elseif ($TestRanges) {
            $null = New-Item -ItemType Directory -Path "$dir/music" -Force
            $wave = Join-Path $dir 'music/seek-marker.wav'
            if (!(Test-Path -LiteralPath $wave)) {
                $out = [IO.BinaryWriter]::new([IO.File]::Open($wave,[IO.FileMode]::CreateNew))
                try {
                    $size = 180*44100*4
                    $out.Write([Text.Encoding]::ASCII.GetBytes('RIFF'))
                    $out.Write([int](36+$size))
                    $out.Write([Text.Encoding]::ASCII.GetBytes('WAVEfmt '))
                    $out.Write([int]16)
                    $out.Write([short]1)
                    $out.Write([short]2)
                    $out.Write([int]44100)
                    $out.Write([int]176400)
                    $out.Write([short]4)
                    $out.Write([short]16)
                    $out.Write([Text.Encoding]::ASCII.GetBytes('data'))
                    $out.Write([int]$size)
                    $out.BaseStream.SetLength(44+$size)
                    $out.BaseStream.Position = 44+150*44100*4
                    $out.Write([short]16384)
                } finally { $out.Dispose() }
            }
        } elseif (!$Collection -and !(Test-Path -LiteralPath "$dir/data/navidrome.db")) {
            & "$PSScriptRoot/navidrome_library.ps1"
        }
        $null = New-Item -ItemType Directory -Path "$dir/data" -Force
        @"
Address = "127.0.0.1"
Port = $port
DataFolder = '$dir\data'
MusicFolder = '$musicPath'
EnableExternalServices = false
EnableInsightsCollector = false
EnableLogRedacting = true
EnableSharing = false
DefaultLanguage = "zh-Hans"
Scanner.Schedule = "0"
Scanner.WatcherWait = "0s"
"@ | Set-Content -LiteralPath "$dir/navidrome.toml" -Encoding utf8NoBOM
        $server = Start-Process -FilePath $exe -WorkingDirectory $dir -WindowStyle Hidden -PassThru -ArgumentList @(
            '--configfile','navidrome.toml','--address','127.0.0.1','--port',"$port"
        ) -RedirectStandardOutput "$dir/stdout.log" -RedirectStandardError "$dir/stderr.log"
        for ($i=0; $i -lt 60; $i++) {
            if ($server.HasExited) { throw "Server exited. See $dir\stderr.log." }
            Start-Sleep -Milliseconds 500
            $listener = Get-NetTCPConnection -LocalAddress 127.0.0.1 -LocalPort $port -State Listen -ErrorAction SilentlyContinue
            if ($listener -and $listener.OwningProcess -eq $server.Id) { break }
        }
        if (!$listener -or $listener.OwningProcess -ne $server.Id) { throw 'Server startup timed out.' }
    }
    if (!(Test-Path -LiteralPath $userFile)) {
        $random = [Convert]::ToHexString([Security.Cryptography.RandomNumberGenerator]::GetBytes(24))
        $secret = ConvertTo-SecureString -String $random -AsPlainText -Force
        $creds = [PSCredential]::new('mymusic',$secret)
        $body = @{username=$creds.UserName;password=$random} | ConvertTo-Json -Compress
        $null = Invoke-RestMethod -Uri "$endpoint/auth/createAdmin" -Method Post -Body $body -ContentType 'application/json' -NoProxy -MaximumRedirection 0
        $creds | Export-Clixml -LiteralPath $userFile -NoClobber
    }
    if (!(Test-Path -LiteralPath $profilePath)) {
        $creds = Import-Clixml -LiteralPath $userFile
        $lines = $endpoint, $creds.UserName, $creds.GetNetworkCredential().Password
        $bytes = [Text.Encoding]::Unicode.GetBytes(($lines -join [char]10))
        $cipher = [Security.Cryptography.ProtectedData]::Protect($bytes,$null,[Security.Cryptography.DataProtectionScope]::CurrentUser)
        [IO.File]::WriteAllBytes($profilePath,$cipher)
        [Array]::Clear($bytes,0,$bytes.Length)
    }
    if ($ConnectPlayer) {
        $destination = Join-Path $PSScriptRoot '../bin/MyMusic.navidrome'
        $other = if ($Collection) { "$large/MyMusic.navidrome" } else { "$real/MyMusic.navidrome" }
        if (!(Test-Path -LiteralPath $destination)) {
            [IO.File]::Copy($profilePath,$destination,$false)
        } elseif ((Get-FileHash -LiteralPath $destination).Hash -eq (Get-FileHash -LiteralPath $profilePath).Hash) {
            Write-Output 'MyMusic already uses this test profile.'
        } elseif ((Test-Path -LiteralPath $other) -and
                  (Get-FileHash -LiteralPath $destination).Hash -eq (Get-FileHash -LiteralPath $other).Hash) {
            # Replace only a byte-for-byte copy of our other generated test profile.
            [IO.File]::Copy($profilePath,$destination,$true)
            Write-Output 'Switched MyMusic to this test profile. The other profile is preserved.'
        } else {
            Write-Output 'An existing personal MyMusic connection was left unchanged.'
        }
    }
    if ($TestLibraries) {
        $creds = Import-Clixml -LiteralPath $userFile
        $password = $creds.GetNetworkCredential().Password
        $body = @{username=$creds.UserName;password=$password} | ConvertTo-Json -Compress
        $local = @{NoProxy=$true;MaximumRedirection=0;TimeoutSec=20}
        $login = Invoke-RestMethod -Uri "$endpoint/auth/login" -Method Post -Body $body -ContentType 'application/json' @local
        $headers = @{'X-ND-Authorization'="Bearer $($login.token)"}
        $libs = Invoke-RestMethod -Uri "$endpoint/api/library" -Headers $headers @local
        if ($libs.Count -eq 1) {
            $body = @{name='Studio B';path="$dir\tracks\歌手 001\专辑 0002"} | ConvertTo-Json -Compress
            $null = Invoke-RestMethod -Uri "$endpoint/api/library" -Method Post -Headers $headers -Body $body -ContentType 'application/json' @local
        }
        function Invoke-LibraryTestApi([string] $Method) {
            $salt = [Convert]::ToHexString([Security.Cryptography.RandomNumberGenerator]::GetBytes(12))
            $token = [Convert]::ToHexString([Security.Cryptography.MD5]::HashData([Text.Encoding]::UTF8.GetBytes($password+$salt))).ToLowerInvariant()
            $form = @{u=$creds.UserName;s=$salt;t=$token;c='MyMusic';f='json';v='1.16.1'}
            $reply = Invoke-RestMethod -Uri "$endpoint/rest/$Method.view" -Method Post -Body $form @local
            return $reply.'subsonic-response'
        }
        $null = Invoke-LibraryTestApi startScan
        for ($i=0; $i -lt 60; $i++) {
            Start-Sleep -Milliseconds 500
            $scan = (Invoke-LibraryTestApi getScanStatus).scanStatus
            if (!$scan.scanning -and $scan.count -eq 40) { break }
        }
        if ($scan.count -ne 40 -or $scan.scanning) { throw 'Expected two scanned libraries with 20 songs each.' }
        Push-Location "$PSScriptRoot/../build"
        try {
            & $test --navidrome-libraries $dir
            if ($LASTEXITCODE) { throw "Multi-library tests failed with exit code $LASTEXITCODE." }
        } finally { Pop-Location }
    } elseif ($TestRanges) {
        & $test $profilePath
        if ($LASTEXITCODE) { throw "Range tests failed with exit code $LASTEXITCODE." }
    } else {
        Write-Output "Navidrome test library at $endpoint (PID $($listener.OwningProcess)). Initial scanning may take several minutes."
    }
} finally {
    if (($TestRanges -or $TestLibraries) -and $server -and !$server.HasExited) {
        Stop-Process -InputObject $server
        $server.WaitForExit()
    }
}
