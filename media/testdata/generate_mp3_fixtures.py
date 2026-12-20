#!/usr/bin/env python3
"""Generates tiny synthetic MP3 test fixtures for deejai_media tests.

All audio is synthesized mathematically (sine waves and impulse clicks) and
released under CC0-1.0 (Public Domain). No commercial or external audio is used.

Usage:
    python generate_mp3_fixtures.py <path-to-ffmpeg-with-libmp3lame> <output-dir>
"""

import math
import pathlib
import struct
import subprocess
import sys
import tempfile
import wave


def write_wav_pcm16(path: pathlib.Path, sample_rate: int, channels: int, samples: list[float]) -> None:
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(channels)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        pcm = bytearray(len(samples) * 2)
        for i, s in enumerate(samples):
            clamped = max(-1.0, min(1.0, s))
            val = int(round(clamped * 32767.0))
            struct.pack_into("<h", pcm, i * 2, val)
        wf.writeframes(bytes(pcm))


def encode_mp3(ffmpeg_exe: str, wav_path: pathlib.Path, mp3_path: pathlib.Path, bitrate: str = "128k") -> None:
    cmd = [
        ffmpeg_exe,
        "-y",
        "-v",
        "error",
        "-i",
        str(wav_path),
        "-c:a",
        "libmp3lame",
        "-b:a",
        bitrate,
        "-write_xing",
        "1",
        "-id3v2_version",
        "0",
        str(mp3_path),
    ]
    subprocess.run(cmd, check=True)


def main() -> int:
    if len(sys.argv) != 3:
        print("Usage: generate_mp3_fixtures.py <ffmpeg-exe> <output-dir>", file=sys.stderr)
        return 2

    ffmpeg_exe = sys.argv[1]
    out_dir = pathlib.Path(sys.argv[2])
    out_dir.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory() as tmp:
        tmp_dir = pathlib.Path(tmp)

        # 1. 1.0 s stereo 44.1 kHz, 440 Hz sine (L) and 880 Hz sine (R) at amplitude 0.5 (-6 dBFS).
        sr = 44100
        frames = sr
        stereo = []
        for n in range(frames):
            t = n / sr
            stereo.append(0.5 * math.sin(2.0 * math.pi * 440.0 * t))
            stereo.append(0.5 * math.sin(2.0 * math.pi * 880.0 * t))
        wav1 = tmp_dir / "sine_440hz_44100_stereo.wav"
        write_wav_pcm16(wav1, sr, 2, stereo)
        encode_mp3(ffmpeg_exe, wav1, out_dir / "sine_440hz_44100_stereo.mp3", "128k")

        # 2. 0.5 s mono 44.1 kHz with a sharp bandwidth-limited click centered at exact sample 4410 (100.0 ms)
        #    so encoder delay/padding (Xing/Info LAME tag) and resampling alignment can be verified precisely.
        frames2 = sr // 2
        click_center = 4410
        mono_click = [0.0] * frames2
        for k in range(-3, 4):
            idx = click_center + k
            # Narrow Hann-windowed impulse centered at sample 4410 so MP3 MDCT preserves a crisp peak at 4410.
            w = 0.5 * (1.0 + math.cos(math.pi * k / 4.0))
            mono_click[idx] = 0.9 * w
        wav2 = tmp_dir / "click_44100_mono.wav"
        write_wav_pcm16(wav2, sr, 1, mono_click)
        encode_mp3(ffmpeg_exe, wav2, out_dir / "click_44100_mono.mp3", "128k")

        # 3. 0.3 s mono 48 kHz, 660 Hz sine at amplitude 0.5 (also concatenated in mid-stream rate-change tests).
        sr3 = 48000
        frames3 = int(sr3 * 0.3)
        mono48 = [0.5 * math.sin(2.0 * math.pi * 660.0 * (n / sr3)) for n in range(frames3)]
        wav3 = tmp_dir / "sine_660hz_48000_mono.wav"
        write_wav_pcm16(wav3, sr3, 1, mono48)
        encode_mp3(ffmpeg_exe, wav3, out_dir / "sine_660hz_48000_mono.mp3", "128k")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
