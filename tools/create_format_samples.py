"""Generate and independently decode MyMusic's twelve stereo test files.

Run with Python 3 and an FFmpeg executable supporting libvorbis and libopus.
Only creates files that do not yet exist. The player does not bundle FFmpeg.
"""
from array import array
from math import pi, sin, cos, exp, sqrt
from pathlib import Path
from argparse import ArgumentParser
import subprocess

RATE = 48000
FORMATS = [
    ("01-AAC-LC.aac", "aac", "adts", ["-b:a", "160k", "-profile:a", "aac_low"]),
    ("02-WMA-v2.wma", "wmav2", "asf", ["-b:a", "160k"]),
    ("03-Ogg-Vorbis.ogg", "libvorbis", "ogg", ["-q:a", "5"]),
    ("04-Ogg-Opus.opus", "libopus", "opus", ["-b:a", "128k"]),
    ("05-Ogg-Vorbis.oga", "libvorbis", "oga", ["-q:a", "5"]),
    ("06-AAC-Book.m4b", "aac", "ipod", ["-b:a", "160k", "-profile:a", "aac_low",
                                         "-brand", "M4B ", "-metadata", "media_type=2"]),
    ("07-AIFF-16bit.aif", "pcm_s16be", "aiff", []),
    ("08-AIFF-24bit.aiff", "pcm_s24be", "aiff", []),
    ("09-MP3.mp3", "libmp3lame", "mp3", ["-b:a", "192k"]),
    ("10-WAV-16bit.wav", "pcm_s16le", "wav", []),
    ("11-FLAC-16bit.flac", "flac", "flac", ["-sample_fmt", "s16"]),
    ("12-M4A-AAC.m4a", "aac", "ipod", ["-b:a", "160k", "-profile:a", "aac_low"]),
]


def melody():
    # Distinct channel cues, then a six-second stereo phrase. The same
    # samples are used for every encoding, including both Vorbis containers.
    audio = array("f", [0.0]) * (8 * RATE * 2)

    def note(start, length, midi, position, level):
        omega = 2 * pi * 440 * 2 ** ((midi - 69) / 12)
        left, right = cos(position * pi / 2), sin(position * pi / 2)
        begin = round(start * RATE)
        for j in range(min(round(length * RATE), 8 * RATE - begin)):
            t = j / RATE
            phase = omega * t
            env = min(1, t / .012, (length - t) / .075) * exp(-2.5 * t / length)
            value = level * env * (sin(phase) + .2 * sin(2 * phase) + .08 * sin(3 * phase))
            i = 2 * (begin + j)
            audio[i] += left * value
            audio[i+1] += right * value

    note(0, .90, 69, 0, .42)
    note(1, .90, 76, 1, .42)
    for i, chord in enumerate(((50,57,64), (47,54,62), (43,50,59), (45,52,61))):
        for k, pitch in enumerate(chord):
            note(2+i*1.5+.035*k, 1.40, pitch, .30+.20*k, .15-.02*k)
    for i, pitch in enumerate((66,69,76,73,71,66,62,69,67,71,74,78,76,73,69,74)):
        note(2 + i*.375, .72, pitch, (.22,.52,.78,.48)[i%4], .28)
    return audio.tobytes()


def verify(ffmpeg, dest):
    cmd = [ffmpeg, "-v", "error", "-xerror", "-i", str(dest), "-map", "0:a:0",
           "-f", "f32le", "-c:a", "pcm_f32le", "pipe:1"]
    data = array("f", subprocess.check_output(cmd))
    seconds = len(data) / (2 * RATE)
    if abs(seconds - 8) > .18:
        raise ValueError(f"{dest.name}: invalid decoded length {seconds}")
    def rms(start, channel):
        cue = data[int(start*RATE)*2+channel:int((start+.55)*RATE)*2:2]
        return sqrt(sum(s*s for s in cue) / len(cue))

    if not (rms(.1, 0) > .01 and rms(1.1, 1) > .01 and
            rms(.1, 0) > 8*rms(.1, 1) and rms(1.1, 1) > 8*rms(1.1, 0)):
        raise ValueError(f"{dest.name}: stereo cue check failed")
    print(f"{dest.name:24s} {dest.stat().st_size:8d} bytes  {seconds:.3f}s  stereo OK", flush=True)


def main():
    parser = ArgumentParser()
    parser.add_argument("directory", type=Path)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    args = parser.parse_args()
    args.directory.mkdir(parents=True, exist_ok=True)
    signal = melody()
    for name, codec, muxer, settings in FORMATS:
        dest = args.directory / name
        if not dest.exists():
            cmd = [args.ffmpeg, "-v", "error", "-n", "-f", "f32le", "-ar", str(RATE),
                   "-ac", "2", "-i", "pipe:0", "-map", "0:a:0", "-c:a", codec, *settings,
                   "-metadata", "title=" + dest.stem, "-metadata", "artist=MyMusic",
                   "-f", muxer, str(dest)]
            subprocess.run(cmd, input=signal, check=True)
        verify(args.ffmpeg, dest)


if __name__ == "__main__":
    main()
