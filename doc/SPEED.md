# Where a frame's time goes

Measured on a Pixel 9 Pro XL (Tensor G4: 4 little Cortex-A520 at 1.95 GHz, cpu 0-3; 3 middle
Cortex-A720 at 2.6 GHz, cpu 4-6; 1 big Cortex-X4 at 3.1 GHz, cpu 7), 2026-12-07, Android 17, the
app's build (clang -O3, arm64 baseline: NEON, no SVE). The phone charging over USB, warm: thermal
status 1, the big core capped at 2.5-2.9 GHz, the middle ones at 2.45. Clocks are the governor's
(no root to fix them): short memory-bound work runs at 1.2-1.4 GHz, long work goes up; so every
stage below says the clock it ran at, and runs differ by up to a third.

## Each stage, one core

`tools/android-bench.sh --stagebench --stages-only --seconds 2`: the app's code on a 4080 x 3072
10-bit photo-like frame (`tools/bayer_synth.h`: LJ92 5.9 bits a pixel, more than the phone's
real frames so far, 3.9 to 4.8), pinned to one core of each kind; ms a frame (the core's clock,
GHz).

| stage | little (cpu 0) | middle (cpu 4) | big (cpu 7) |
|---|---|---|---|
| memcpy, a frame (25 MB) | 7.2 (1.4) | 3.1 (1.3) | 4.8 (1.2) |
| **rec**: staging copy (clipped) | 9.5 (1.4) | 3.1 (1.3) | 4.9 (1.2) |
| rec: 2x2 binning | 10.4 (1.4) | 4.2 (1.3) | 4.7 (1.2) |
| rec: bit packing, 10 bits | 21.2 (1.4) | 10.3 (1.3) | 7.7 (1.2) |
| rec: LJ92 (the app's: two components, one pass; the scalar coder) | 143.6 (1.5) | 29.6 (2.6) | 20.9 (3.0) |
| rec: HTJ2K, our curve into OpenJPH's lines | 81.1 (1.7) | 12.3 (2.4) | 8.7 (2.9) |
| rec: HTJ2K medium, whole | 654 (1.7) | 191 (2.6) | 142 (2.9) |
| rec: the encoded frame into the write ring | 1.1 | 0.7 | 0.7 |
| **play**: LJ92 decoding (liblj92) | 109 (1.7) | 53.1 (2.4) | 46.0 (2.7) |
| play: HTJ2K medium decoding | 489 (1.7) | 139 (2.4) | 116 (2.5) |
| play: unpacking, 10 bits | 44.5 (1.7) | 14.8 (2.4) | 13.3 (2.3) |
| play: the half-size picture | 272 (1.7) | 60.1 (2.6) | 43.8 (2.1) |

The little cores are 5 to 7 times slower than the others at the encoders: a frame encoded there
takes 140 ms (LJ92). Copies run at ~16 GB/s.

## Frames a second, many cores

`stagebench --threads-only`: a thread a core, each encoding frames of its own, two runs.

| cores | LJ92 | HTJ2K medium |
|---|---|---|
| 4 little | 22-26 | 2-3 |
| 3 middle | 54-62 | 4.5-9 |
| 1 big | 19-24 | 2.5-3 |
| all 8 | 92-94 | 10.5-11 |
| 6 threads, unpinned (as the recorder) | 82-88 | 9 |

All cores working share the memory and the heat: a middle core then does ~19 frames a second, not
the 34 it does alone. Heat matters as much: on a cooler phone (an earlier day, `lj92bench`) four
threads did 126 frames a second of the same frames.

## In the app, recording

The recorder times each stage and where its 6 encoder threads ran (`adb logcat -s MLVCam`, the
`stages:` line at a recording's end). The main camera, a dark scene, LJ92:

| | 4080 x 3070, 30 fps, 10 s | 4080 x 2286, 60 fps, 10 s |
|---|---|---|
| frames, dropped | 293, 0 | 590, 0 |
| staging copy (the camera's thread) | 5.4 ms, at most 15.4 | 2.8 ms, at most 9.6 |
| encoding a frame | 49.4 ms | 37.5 ms |
| into the ring | 1.2 ms | 0.8 ms |
| a write (a frame or more) | 6.6 ms, 953 MB/s | 6.4 ms, 767 MB/s |
| frames encoded on cpu 4 / 5 / 6 / 7 | 94 / 86 / 88 / 25 | 170 / 168 / 169 / 81 |
| on the little cores | none | 2 (at 54 ms) |

The system put the encoders on the middle and big cores. They take longer than pinned at full
clock (49 ms against 21-30): at 30 fps they have time to spare and the governor slows the clocks.
At 60 fps the four fast cores keep up with ~105 frames a second of these frames (dark: 3.9 bits a
pixel). A lit scene's frames have more bits and take longer: not measured yet (a lit recording),
nor what minutes of 60 fps do to the clocks (heat).

## LJ92's coder in NEON

Since these figures, LJ92's entropy coder has a NEON form, the app's on arm64
(`core/lj92/lj92_encoder.cpp`):
- **Building the samples:** eight samples at a time, each in its 16-bit lane: the category from
  the leading zeros, then a table lookup (`tbl`) for the code already shifted past the value bits
  and another for the length.
- **Merging:** pairs merged in 32-bit lanes, then fours in 64-bit lanes.
- **Writing:** a branch-free writer puts the fours (two at once when they fit 56 bits) in a row
  buffer, and the row is copied out with a 0x00 after each 0xFF.
- **Long samples:** a sample over 16 bits is rare (0.1% at 10 bits, 0.4% at 12 and 14). The
  length table marks it, so its four is put sample by sample, with no branch in the vector loop.

Its streams are byte for byte the scalar coder's (`test_lj92` compares them on every depth,
both layouts, on the phone and the desktop). Same frames, same moment (2026-12-08, cool: thermal
status 0, on USB):

| ms a frame (GHz) | little (cpu 0) | middle (cpu 4) | big (cpu 7) |
|---|---|---|---|
| 10 bits (5.9 bits/px): NEON | 110 (1.7) | 21.4 (2.6) | 13.6 (3.0) |
| 10 bits: scalar | 150 (1.7) | 31.0 (2.6) | 20.7 (3.0) |
| 12 bits (8.0 bits/px): NEON / scalar | 119 / 206 | 24.3 / 44.3 | 15.1 / 32.5 |
| 14 bits (10.1 bits/px): NEON / scalar | 122 / 209 | 24.7 / 41.0 | 16.0 / 29.1 |

| frames a second, 10 bits | NEON | scalar |
|---|---|---|
| 4 little | 38 | 28 |
| 3 middle | 155 | 99 |
| 1 big | 69 | 44 |
| all 8 | 248 | 149 |
| 6 threads, unpinned (as the recorder) | 227 | 138 |

The scalar coder goes to pairs at 12 and 14 bits; NEON keeps fours, so it gains more there (about
twice as fast). A sample a lane is what NEON pays for: building them is ~45% of the time now
(about 26 instructions for 8 samples), the writer ~15%, the predictors ~12%.

In the app (the same dark scene as above, the NEON coder):

| | 4080 x 3070, 30 fps, 10 s | 4080 x 2286, 60 fps, 10 s |
|---|---|---|
| frames, dropped | 292, 0 | 592, 0 |
| encoding a frame | 35.9 ms (49.4 before) | 27.8 ms (37.5 before) |
| frames encoded on cpu 4 / 5 / 6 / 7 | 71 / 67 / 68 / 86 | 149 / 157 / 143 / 137 |
| on the little cores | none | 6 |
| a write | 7.3 ms, 876 MB/s | 20.3 ms, 336 MB/s |

At 60 fps the phone's storage wrote at 336 MB/s that time (767 the day before), just above the
recording's 315 MB/s: the buffer reached 140 MB and the stop took 7.9 s to write it out. The
storage, not the encoders, is then the limit.

## Where the time goes inside (simpleperf)

`simpleperf record -e cpu-clock:u ./stagebench --cpus 4 --only "<stage>"` on the phone:

- **LJ92 encoding** (the scalar coder): 79% the entropy coder (the categories, the codes, the bit
  writer: one loop in `Encoder::encode`), 5% the predictors (`Diffs`, already NEON). The NEON
  coder: above.
- **HTJ2K encoding**: 66% OpenJPH's block coder (`ojph_encode_codeblock32`), ~10% its wavelet
  transform (`gen_irv_*`, mostly vectorized by the compiler), 6% our curve into its lines.
- **LJ92 decoding**: 86% liblj92's Huffman decoder (`parseFast`).
- **HTJ2K decoding**: ~53% OpenJPH's block decoder (`ojph_decode_codeblock32`, its fetches and
  MEL), 16% its wavelet synthesis, 9% our part (the codes into the frame).
- **The picture**: 86% `renderHalf`.

## What the compiler makes NEON already

`tools/vectorize-report.sh`: clang's remarks for the hot files at the app's flags.

| loop | NEON |
|---|---|
| staging copy, 2x2 binning (`rec/bayer.cpp`) | yes (8 lanes) |
| LJ92's predictors | yes (8 lanes) |
| LJ92's histogram, codes, bit writer | no (serial); the coder now NEON by hand |
| bit packing: 10 bits / 12 / 14 | no (not worth it, it judges; now NEON by hand) / yes / no |
| unpacking | no |
| HTJ2K: our curve into OpenJPH's lines | no (a table per value) |
| OpenJPH's wavelet transform | mostly yes |
| OpenJPH's block coder and decoder | no (it has SSE/AVX2/AVX-512/WASM versions, none for ARM) |
| the picture's main loop | no (a table per value, the turn's switch) |
| liblj92's decoder | no |

## So: what NEON work pays

Recording:

1. **LJ92's entropy coder** (79% of LJ92): done, above: 1.5 times as fast at 10 bits, twice at
   12 and 14, the same streams.
2. **Bit packing** at 10 bits (only for uncompressed recordings): done, NEON by hand (two groups
   of 8 values a step: pairs and fours merged in lanes, the 20 bytes in order by `tbl`). Against
   the scalar loop, back to back: 3.5-3.7 ms against 5.6 (middle), 3.0 against 3.25 (big: memory
   bound, ~13 GB/s), 17-18 against 18.8 (little). The same bytes (`test_mlv` against a bit-by-bit
   packer).
3. Not the staging copy: NEON already, ~3-5 ms, bound by memory.
4. **HTJ2K**: OpenJPH's block coder is two thirds of it; a NEON version from its AVX2 one (todo
   6). Our curve part is 6%.

Playback (todo 5):

5. **The picture**: ~45-60 ms a frame, scalar. NEON (or the GPU) for the matrix and the curve, the
   turn done outside the inner loop.
6. **LJ92 decoding**: liblj92's decoder ~50 ms; a table-driven decoder as our encoder's.
7. **Unpacking** (not vectorized, ~14 ms); HTJ2K decoding: OpenJPH's block decoder (it has SSSE3,
   AVX2 and WASM versions to port from).

Also: little cores at 5-7 times slower; the system keeps the encoders off them now, but if it ever
doesn't, frames will wait (the recorder could keep its threads to the fast cores).
