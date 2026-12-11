"""Generate a BlueCaster L2HC playback test clip with the bundled encoder."""

import argparse
import pathlib
import subprocess
import tempfile


FRAMES = 500


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=pathlib.Path, help="where to create the test clip")
    parser.add_argument("--cc", default="gcc", help="GCC or Clang executable (default: gcc)")
    parser.add_argument("--bitrate", type=int, choices=(320, 480, 640, 960), default=320,
                        help="fixed codec bitrate in kbps (default: 320)")
    parser.add_argument("--channel-check", action="store_true",
                        help="left only, right only, then both channels (different pitches)")
    args = parser.parse_args()
    expected_bytes = FRAMES * args.bitrate * 10 // 8
    magic = f"BC-L2HC{args.bitrate}\n".encode("ascii")
    source = pathlib.Path(__file__).resolve().parents[2] / "app/src/crates/l2hc-sys/csrc"
    driver = pathlib.Path(__file__).resolve().with_name("test_clip.c")
    if args.output.exists():
        parser.error("output already exists; choose a new path")
    try:
        with tempfile.TemporaryDirectory(prefix="bluecaster-local-l2hc-") as tmp:
            exe = pathlib.Path(tmp) / "test_clip.exe"
            subprocess.run([args.cc, "-O2", "-std=c11", "-I", str(source), str(driver),
                            str(source / "l2hc_native.c"), "-lm", "-o", str(exe)], check=True)
            command = [str(exe), str(args.bitrate)]
            if args.channel_check:
                command.append("--channel-check")
            frames = subprocess.check_output(command)
        if len(frames) != expected_bytes:
            parser.error(f"encoder wrote {len(frames)} bytes, expected {expected_bytes}")
        with args.output.open("xb") as file:
            file.write(magic + frames)
    except (OSError, subprocess.CalledProcessError) as e:
        parser.exit(1, f"Could not generate L2HC test clip: {e}\n")
    print(f"Wrote {args.output} ({args.bitrate} kbps, 5 s, {FRAMES} frames, {expected_bytes} L2HC bytes)")


if __name__ == "__main__":
    main()
