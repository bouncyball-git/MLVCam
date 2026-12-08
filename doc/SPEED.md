# Where a frame's time goes

Measured on a Pixel 9 Pro XL (Tensor G4: 4 little Cortex-A520 at 1.95 GHz, cpu 0-3; 3 middle
Cortex-A720 at 2.6 GHz, cpu 4-6; 1 big Cortex-X4 at 3.1 GHz, cpu 7), 2026-12-07, Android 17, the
app's build (clang -O3, arm64 baseline: NEON, no SVE). The phone charging over USB, warm: thermal
status 1, the big core capped at 2.5-2.9 GHz, the middle ones at 2.45. Clocks are the governor's
(no root to fix them): short memory-bound work runs at 1.2-1.4 GHz, long work goes up; so every
stage below says the clock it ran at, and runs differ by up to a third.

(HTJ2K, measured below, is no longer in MLVCam since 2026-12-08: ~10 times as slow as LJ92 here,
and lossy LJ92 does its job; the figures are kept for the record, with why below.)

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

## Playback: LJ92 decoding and unpacking

The reader decodes LJ92 with its own decoder now (`core/lj92/lj92_decoder.cpp`), liblj92 only
for streams it leaves (other than one table, predictor 1 or 6):
- **Up to three samples a lookup:** a 12-bit table (32 KB) holds, for each 12 bits, the
  differences of the whole samples in them; a longer sample (0.4% at 6 bits a pixel, none at 4)
  takes liblj92's full table. A lookup gets 1.7 samples at 5.9 bits a pixel, 2.1 at 4.8, 2.5 at
  4.0.
- **The bits as liblj92 reads them** (its 8-byte refill, a marker or the end as zeros), so even
  damaged frames give its values; a refill only when fewer than 12 bits wait (refilling below 32
  mispredicted twice as often: 28 ms against 26 on the big core; refilling every 4 lookups
  without a check was slower still, 36 ms: its load then waits on the lookups).
- **The differences straight into the frame**, each row's prediction after it in place: NEON
  for predictor 1 (a running sum within the vector).

| ms a frame (GHz), 4080 x 3072 10-bit | little (cpu 0) | middle (cpu 4) | big (cpu 7) |
|---|---|---|---|
| 5.9 bits/px: ours | 82 (1.9) | 33.1 (2.6) | 26.2 (2.7) |
| 5.9 bits/px: liblj92 | 103 (1.9) | 50.3 (2.6) | 39.8 (3.1) |
| 4.8 bits/px: ours / liblj92 | 80 / 103 | 27.1 / 48.3 | 21.4 / 38.9 |
| 4.0 bits/px (as the phone's dark frames): ours / liblj92 | 67 / 102 | 22.0 / 48.7 | 17.2 / 39.5 |
| unpacking 10 bits, NEON (`tbl`) (before) | 13.9 (44.5) | 1.43 (14.8) | 1.25 (13.3) |
| unpacking 12 / 14 bits | 15.6 / 22.1 | 1.56 / 3.09 | 1.91 / 2.47 |

A real recording (176 frames of 4080 x 3070 at 4.0 bits a value) decodes the same value for value
both ways; on the desktop (i7-1165G7, no NEON) 16.6 ms a frame against 36.7. In the app it plays
at its 29.7 fps, ~80 ms a frame a decoder thread (reading, decoding, the picture). The picture
(`renderHalf`, 31-60 ms) is now the larger part; HTJ2K decoding (OpenJPH, 95-128 ms) is unchanged.

## Playback: the picture

`renderHalf` (`core/play/render.cpp`) works a band of 16 cell rows at a time:
- **Gains once a row:** the shading map's gain for each cell and CFA position, the white
  balance in it: the map down between its two rows first, then along the row, one multiply-add
  per cell between two map columns (they were 12 lerps a cell).
- **The colour in NEON**, 8 cells at a time: black, gain, the clip at white, the matrix (times
  4096, the curve's steps: a power of two, the same values), the clamp; the sRGB curve's three
  lookups a pixel stay scalar (no gather in NEON).
- **The turn after:** at 90 and 270 degrees each cell column is a picture row; the band's 16
  rows go there together, 4 x 4 blocks transposed in registers (each pixel was written to its
  own picture row: a cache line a pixel).

The picture is the first one's (`test_play` against it: exact on the desktop; on the phone 1 value
in 350 000 a level off, the multiply-adds' rounding).

| ms a frame (GHz), 4080 x 3072 to 1536 x 2040, map 17 x 13, turned 90 | little (cpu 0) | middle (cpu 4) | big (cpu 7) |
|---|---|---|---|
| before | 256 (1.9) | 59.1 (2.6) | 31.2 (3.1) |
| now | 79 (1.7) | 17.1 (2.6) | 12.1 (3.0) |

Now ~55% the colour loop, ~20% the curve's lookups, ~10% the gains, the rest the turn. In the app
a 4080 x 1706 recording at 60 fps plays at its 59.4 fps, 36 ms a frame a decoder thread (reading,
decoding, the picture).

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
| unpacking | no; now NEON by hand |
| HTJ2K: our curve into OpenJPH's lines | no (a table per value) |
| OpenJPH's wavelet transform | mostly yes |
| OpenJPH's block coder and decoder | no (it has SSE/AVX2/AVX-512/WASM versions, none for ARM) |
| the picture's main loop | no (a table per value, the turn's switch); now NEON by hand |
| liblj92's decoder | no (ours: its prediction NEON by hand) |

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
4. **HTJ2K**: removed instead. Two tries first: OpenJPH's WASM SIMD code (its block decoder,
   wavelet and conversions) built for arm64 through a NEON `wasm_simd128.h` came out slower than
   its portable code (decoding: little cores +50%, middle +9%, big the same); decoding the four
   planes together gained ~2%. Only skipping the finest wavelet level (a quarter of the picture)
   was fast (3.6-3.9 times). Lossy LJ92 instead: ~15% over lossless LJ92's time (the curve's lookup
   a value), at 3.0 bits a pixel against 5.9 on these frames.

Playback (todo 5):

5. **The picture**: done, above: 12-17 ms a frame on the fast cores (was 31-60).
6. **LJ92 decoding**: done, above: ~1.5 to 2.3 times as fast as liblj92's.
7. **Unpacking**: done (NEON, ~9 times as fast).

Also: little cores at 5-7 times slower; the system keeps the encoders off them now, but if it ever
doesn't, frames will wait (the recorder could keep its threads to the fast cores).
