"""Reproduce the Windows archive measurements without a music library."""
import argparse
import csv
import random
import subprocess
import tarfile
import wave
import zipfile
from pathlib import Path


def prepare(folder, archiver):
    raw = folder / "raw"
    raw.mkdir(parents=True)
    # Deterministic test noise. Keep the upper byte in a small range so
    # compressors have some work to do without getting an all-zero input.
    rng = random.Random(130)
    table = bytes(x & 15 for x in range(256))
    for number, mib in enumerate((12, 12, 80), 1):
        with wave.open(str(raw / f"{number:02}.wav"), "wb") as wav:
            wav.setparams((2, 2, 48000, 0, "NONE", "not compressed"))
            for _ in range(mib):
                buf = bytearray(rng.randbytes(1024 * 1024))
                buf[1::2] = buf[1::2].translate(table)
                wav.writeframesraw(buf)
    files = sorted(raw.glob("*.wav"))
    for name, method in (("store.zip", zipfile.ZIP_STORED), ("deflate.zip", zipfile.ZIP_DEFLATED)):
        with zipfile.ZipFile(folder / name, "x", method, compresslevel=6) as z:
            for f in files:
                z.write(f, f.name)
    for name, mode in (("plain.tar", "x"), ("packed.tar.gz", "x:gz")):
        kwargs = {"compresslevel": 6} if name.endswith(".gz") else {}
        with tarfile.open(folder / name, mode, format=tarfile.USTAR_FORMAT, **kwargs) as t:
            for f in files:
                t.add(f, f.name)
    for name, solid in (("solid.7z", "on"), ("separate.7z", "off")):
        subprocess.run([archiver, "a", "-t7z", "-m0=lzma2:d=4m", "-mmt=2", "-mx=1", "-mf=off",
                        "-ms=" + solid, str(folder / name), *[p.name for p in files]],
                       cwd=raw, check=True, stdout=subprocess.DEVNULL)


CASES = ("raw", "store.zip", "deflate.zip", "plain.tar", "packed.tar.gz", "separate.7z", "solid.7z")


def run(folder, probe, rounds, cases, output):
    with output.open("x", encoding="utf-8", newline="") as out:
        writer = None
        for r in range(rounds):
            # Rotate formats; never run two players at the same time.
            start = r % len(cases)
            for name in cases[start:] + cases[:start]:
                source = folder / name
                total = sum(f.stat().st_size for f in source.glob("*.wav")) if source.is_dir() else source.stat().st_size
                print(f"Round {r+1}/{rounds}: {name}", flush=True)
                for mode in ("archive", "decode"):
                    text = subprocess.check_output([probe, mode, source], cwd=folder, timeout=180, text=True)
                    for line in text.splitlines():
                        stage, *values = line.split()
                        row = dict(round=r+1, source=name, size_bytes=total, stage=stage)
                        row.update(v.split("=", 1) for v in values)
                        if writer is None:
                            writer = csv.DictWriter(out, fieldnames=list(row))
                            writer.writeheader()
                        writer.writerow(row)
                    out.flush()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--archiver", default="7z")
    parser.add_argument("--probe", type=Path, default=Path("build/Release/resource_probe.exe"))
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--reuse", action="store_true", help="use an existing, prepared dataset")
    parser.add_argument("--cases", nargs="+", choices=CASES, default=CASES)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    folder = args.directory.resolve()
    if not args.reuse:
        prepare(folder, args.archiver)
    if args.rounds > 0:
        run(folder, args.probe.resolve(), args.rounds, args.cases, args.output or folder / "measurements.csv")
