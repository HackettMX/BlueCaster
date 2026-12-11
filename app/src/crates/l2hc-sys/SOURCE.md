# BlueCaster L2HC encoder

The C implementation is adapted from [L2HC-native-linux](https://github.com/darakcheeff/L2HC-native-linux) at revision `d702e2d44f1222b58598d144e8547721de54b83d`, copyright (c) 2026 darakcheeff, licensed under MIT. See [LICENSE.upstream](LICENSE.upstream). No Linux plugin, prebuilt binary, or hardware driver is bundled. `l2hc_tables.h` preserves the upstream provenance notice about tables extracted from libl2hc; the repository's MIT notice does not independently establish the rights to material originating elsewhere. Review that provenance before public redistribution.

The integration is deliberately limited to 48 kHz stereo, 24-bit PCM and 10 ms frames (320/480/640/960 kbps, with fixed 960 for live playback). It is built from this directory by Cargo. The C sources are not generated or patched at build time.

## DSP and realtime changes

- The window, MDCT phase and `2/N` normalization are unchanged. The transform folds the sum/difference symmetries into 480 terms per row and accumulates in double precision. The asymmetric analysis window satisfies overlap-add with its reversal as a matching synthesis window. This is a mathematical check, not a claim about the actual earbud decoder.
- The analysis uses unity input gain. The maximum absolute MDCT row sum is about 1.4174, so legal full-scale PCM can exceed the maximum spectral range even without PCM clipping. Magnitudes still saturate at the maximum representable integer, keeping the bitstream valid.
- Accept aligned PCM directly, with no intermediate packed buffer. Keep analysis history through bitrate changes and clear it on stream reset.
- Use upper band exponents, saturating magnitudes, checked bit budgets, complete residual codewords, and exact Huffman bit counts from tuple histograms. Select the original L/R spectrum without a lossy M/S round trip when L/R wins.

- The gain search uses the first setting that fits the exact Huffman bit budget. It does not try additional finer settings. Basic quantization remains required by the wire format.

## Local tests

From the repository root:

```powershell
cargo test -p l2hc-sys -p codec -p pipeline -p bt-host
gcc -O3 -std=c11 -Wall -Wextra -Werror -I app/src/crates/l2hc-sys/csrc tools/l2hc/test_quantizer.c -lm -o target/test-l2hc.exe
.\target\test-l2hc.exe
```

The C test compares the transform to a direct implementation, reconstructs the transform with the matching reversed window, and reads encoded bitstreams back to check quantized coefficients, signs and budget. It also checks that the unattenuated worst-case full-scale input still emits a valid frame even when a spectral coefficient exceeds the nominal range. It does not substitute for a reference decoder or headset playback.

## Offline no-quantization listening comparison

```powershell
python tools/l2hc/make_listening_comparison.py input-48k-stereo.wav target/l2hc-comparison
```

Use a 48 kHz stereo integer PCM WAV (16, 24 or 32 bits) and a new output directory. `00-reference.wav` and `01-no-quant.wav` use unity input gain; `01-no-quant.wav` uses the actual analysis transform followed by a matching mathematical synthesis transform, bypassing the L2HC quantizer and bitstream writer. `02-base-640.wav` and `03-base-960.wav` reconstruct only the signed base coefficients from the encoder; they omit fine residuals. Play these WAVs over the same output path, such as SBC XQ, for comparison. This tool does not send L2HC frames and does not model the actual earbud decoder or Bluetooth transport.
