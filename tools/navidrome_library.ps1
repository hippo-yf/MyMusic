# Generate tagged, silent test fixtures. No encoder, downloads or user music needed.
# Run with PowerShell 7. Existing tracks are skipped, so interrupted runs can resume.
param(
    [string] $Root = (Join-Path $PSScriptRoot '../out/navidrome-100k/music'),
    [ValidateRange(1,5000)] [int] $Albums = 5000
)
$ErrorActionPreference = 'Stop'
if (-not ('MyMusic.SilentLibrary' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Text;
namespace MyMusic {
    public static class SilentLibrary {
        static void Tag(BinaryWriter file, string id, string value) {
            byte[] text = Encoding.Unicode.GetBytes(value);
            file.Write(Encoding.ASCII.GetBytes(id));
            file.Write(System.Net.IPAddress.HostToNetworkOrder(text.Length + 3));
            file.Write((ushort)0);
            file.Write((byte)1); // ID3v2.3 UTF-16 with BOM
            file.Write((ushort)0xfeff);
            file.Write(text);
        }
        public static void Generate(string root, int albums) {
            // MPEG-2 layer III, 16 kb/s, 22050 Hz, mono. Empty spectral data
            // decodes to silence. Each track including its tags fits in 4 KiB.
            var frames = new byte[64 * 52];
            for (int i = 0; i < frames.Length; i += 52) {
                frames[i] = 0xff; frames[i+1] = 0xf3;
                frames[i+2] = 0x20; frames[i+3] = 0xc0;
            }
            using var buffer = new MemoryStream(4096);
            using var writer = new BinaryWriter(buffer);
            for (int a = 1; a <= albums; ++a) {
                string artist = "歌手 " + ((a-1)/50+1).ToString("D3");
                string album = "专辑 " + a.ToString("D4");
                var dir = Directory.CreateDirectory(Path.Combine(root, artist, album));
                for (int track = 1; track <= 20; ++track) {
                    string title = "曲目 " + ((a-1)*20+track).ToString("D6");
                    string path = Path.Combine(dir.FullName, title+".mp3");
                    if (File.Exists(path)) continue;
                    buffer.SetLength(0);
                    writer.Write(new byte[]{73,68,51,3,0,0,0,0,0,0});
                    Tag(writer,"TIT2",title); Tag(writer,"TALB",album);
                    Tag(writer,"TPE1",artist); Tag(writer,"TPE2",artist);
                    Tag(writer,"TRCK",track.ToString());
                    int size = (int)buffer.Length-10;
                    buffer.GetBuffer()[8]=(byte)(size>>7);
                    buffer.GetBuffer()[9]=(byte)(size&127);
                    writer.Write(frames);
                    using var output = new FileStream(path, FileMode.CreateNew, FileAccess.Write);
                    buffer.WriteTo(output);
                }
                if (a%500==0 || a==albums) Console.WriteLine($"{a} albums / {a*20} tracks");
            }
        }
    }
}
'@
}
[MyMusic.SilentLibrary]::Generate($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Root), $Albums)
