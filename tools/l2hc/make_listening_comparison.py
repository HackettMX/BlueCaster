"""Make matched-gain WAVs: input reference, no quantization, and 640/960 base quantization."""

import argparse
from pathlib import Path
import subprocess
import tempfile
import wave


BLOCK = 4800


def write_wav(path, blocks):
    with path.open("xb") as file, wave.open(file, "wb") as output:
        output.setparams((2, 3, 48000, 0, "NONE", "not compressed"))
        for block in blocks:
            output.writeframesraw(block)


def base_input(wav, raw):
    width = wav.getsampwidth()
    for data in iter(lambda: wav.readframes(BLOCK), b""):
        if len(data) % (2 * width):
            raise ValueError("WAV ends in a partial stereo sample")
        pcm = bytearray()
        reference = bytearray()
        for i in range(0, len(data), width):
            value = int.from_bytes(data[i:i + width], "little", signed=True)
            value = (value << (8 * (4 - width))) >> 8
            pcm.extend((value * 256).to_bytes(4, "little", signed=True))
            reference.extend(value.to_bytes(3, "little", signed=True))
        raw.write(pcm)
        yield reference


def from_s32(raw):
    for data in iter(lambda: raw.read(8 * BLOCK), b""):
        yield bytes(value for i, value in enumerate(data) if i % 4 != 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="48 kHz stereo integer PCM WAV (16/24/32-bit)")
    parser.add_argument("output_dir", type=Path, help="new directory for the four WAVs")
    parser.add_argument("--cc", default="gcc", help="GCC or Clang executable (default: gcc)")
    args = parser.parse_args()
    tool = Path(__file__).resolve().with_name("preview_synthesis.c")
    source = tool.parents[2] / "app/src/crates/l2hc-sys/csrc"
    try:
        with wave.open(str(args.input), "rb") as wav, tempfile.TemporaryDirectory() as temp:
            if wav.getframerate() != 48000 or wav.getnchannels() != 2 or wav.getsampwidth() not in (2, 3, 4):
                raise ValueError("expected 48 kHz stereo integer PCM WAV (16/24/32-bit)")
            if not wav.getnframes():
                raise ValueError("input WAV is empty")
            tmp = Path(temp)
            exe = tmp / "preview_synthesis.exe"
            subprocess.run([args.cc, "-O3", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(source),
                            str(tool), "-lm", "-o", str(exe)], check=True)
            args.output_dir.mkdir(parents=True, exist_ok=False)
            with (tmp / "input.raw").open("w+b") as raw, (tmp / "output.raw").open("w+b") as rendered:
                write_wav(args.output_dir / "00-reference.wav", base_input(wav, raw))
                if raw.tell() != 8 * wav.getnframes():
                    raise ValueError("input WAV is truncated")
                raw.flush()
                for mode, name in [("no-quant", "01-no-quant"), ("640", "02-base-640"), ("960", "03-base-960")]:
                    raw.seek(0)
                    rendered.seek(0)
                    rendered.truncate()
                    subprocess.run([str(exe), mode], stdin=raw, stdout=rendered, check=True)
                    if rendered.seek(0, 2) != 8 * wav.getnframes():
                        raise ValueError(f"{mode} preview has incorrect length")
                    rendered.seek(0)
                    write_wav(args.output_dir / f"{name}.wav", from_s32(rendered))
    except (OSError, ValueError, wave.Error, subprocess.CalledProcessError) as e:
        parser.exit(1, f"Could not generate listening comparison: {e}\n")
    print(f"Wrote matched-gain WAVs to {args.output_dir}")
    print("640/960 WAVs model base coefficients only; they omit residuals and Bluetooth transport.")


if __name__ == "__main__":
    main()
