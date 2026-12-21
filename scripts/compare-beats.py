"""Compare private mono/stereo WAV files with the F1-15 CLI without logging names."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile


def compare(wav, args):
    with tempfile.TemporaryDirectory() as directory:
        folder = Path(directory)
        shutil.copyfile(wav, folder / "input.wav")
        subprocess.run(
            [args.reference.resolve(), "--model", args.model.resolve(), "--wav", "input.wav",
             "--resampler", "swr_default", "--json-out", "./reference.json"],
            cwd=folder, check=True, capture_output=True,
        )
        track = json.loads((folder / "reference.json").read_text(encoding="utf-8"))["tracks"][0]
        subprocess.run([args.tests.resolve(), "[.beatComparison]"], cwd=folder, check=True)
        header, beats, downbeats = (folder / "positions.txt").read_text().splitlines()
        rate, bpm = map(float, header.split())
        differences = []
        if abs(bpm - track["bpm"]) > 0.0001:
            differences.append("BPM")
        for key, line in (("beats", beats), ("downbeats", downbeats)):
            actual = list(map(int, line.split()))
            expected = track[key]
            if len(actual) != len(expected) or any(
                abs(sample - seconds * rate) > 1 for sample, seconds in zip(actual, expected)
            ):
                differences.append(key)
        return differences


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("reference", type=Path)
    parser.add_argument("tests", type=Path)
    parser.add_argument("model", type=Path)
    args = parser.parse_args()
    files = sorted(p for p in args.folder.iterdir() if p.is_file() and p.suffix.lower() == ".wav")
    if not files:
        parser.error("Nenhum WAV encontrado.")
    failed = False
    for index, wav in enumerate(files, 1):
        try:
            differences = compare(wav, args)
        except (OSError, subprocess.CalledProcessError, ValueError, KeyError, IndexError):
            differences = ["erro ao ler ou analisar"]
        failed |= bool(differences)
        print(f"{index}/{len(files)}", ", ".join(differences) or "OK", flush=True)
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
