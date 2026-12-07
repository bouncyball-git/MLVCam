# mlvrec

A raw video and stills recorder for Android phones: stills as DNG, video as MLV (Magic Lantern
Video, v2.0: losslessly compressed or bit-packed raw frames, sound, and the phone's metadata), so
the recordings open in MLV-App, MLVRaw Lab and Magic Lantern's tools.

GPL-2.0-or-later (its MLV writer comes from Magic Lantern's, GPLv2 or later).

## Where it is

Steps 1 and 2 of the plan, on the desktop: the MLV writer and the LJ92 encoder the phone will
use, tested; the encoder's benchmark built for the phone too.

- `core/mlv/mlv_blocks.h`: MLV v2.0's blocks, Magic Lantern's (`mlv_rec/mlv.h`, `src/raw.h`),
  their sizes checked, 64-bit safe.
- `core/mlv/mlv_writer.h`: builds a recording's blocks in the recorder's memory (Magic Lantern's
  `raw_vidx/mlv_3.c` design, `mlv_lite`'s file headers): frame slots the frame data is packed or
  compressed straight into, the headers written around it; sound; bit packing.
- `core/mlv/mlv_phone.h`: the phone's metadata (colour matrices, each frame's white balance,
  levels, noise and lens shading map), as DEBG blocks every MLV reader skips (the default) or as
  blocks of their own: [doc/MLV-PHONE.md](doc/MLV-PHONE.md).
- `core/mlv/mlv_file.h`: writes the slots to NAME.MLV, NAME.M00... (splitting at a size, e.g. 4 GiB
  for FAT32), `writev`, optional `O_DIRECT` and preallocation; the counts set at the end.
- `core/mlv/mlv_reader.h`: reads a recording strictly (what MLV-App would take as damage is an
  error); the tests' and `mlvcheck`'s.
- `core/lj92/lj92_encoder.h`: the lossless JPEG encoder, writing into the slot, in the two layouts
  LJ92 MLVs are known to have (Canon's: 2 components, predictor 1; MLV-App's: 1 component,
  predictor 6), one pass (the table from the thread's previous frame) or two.
- `core/mlv/frame_encoder.h`: a frame, read where the camera left it (a pointer and a row stride),
  written into its slot as LJ92 or packed bits. RAWI says 14 bits for LJ92, as mlv_lite; a frame
  that would pass MLV-App's buffer for it (`w x h x 14 / 8`) is refused, not written.
- `third_party/liblj92`: MLV-App's LJ92 library with MLVRaw Lab's fixes: the decoder the reader and
  the tests use (MIT).

## Building and testing

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
build/mlv_synth out/test.MLV --frames 60 --size 1920x1080 --bpp 12   # a synthetic recording
build/mlvcheck out/test.MLV
build/mlv_synth out/lj.MLV --lj92                                     # LJ92 frames (Canon's layout)
tools/android-bench.sh --size 4000x3000 --bits 10 --threads 4       # on a phone, through adb
```

`lj92bench` (also `build/lj92bench` on the desktop) times the encoder in both layouts, one and two
passes, on one thread and on several, against liblj92's own encoder, on photo-like frames or a raw
dump (`--raw`). On an i7-1165G7 laptop, 12 MP 10-bit photo-like frames: Canon's layout, one pass,
27 ms a frame on one thread (450 MP/s), 146 fps on four; liblj92's encoder 56 ms. Packing bits
(uncompressed frames) 6 ms a frame.

The tests write recordings at 10, 12, 14 and 16 bits, split and not, with and without sound, in
both metadata forms, uncompressed and LJ92 in both layouts, and read every pixel, sound block and
metadata record back; the encoder's streams are decoded by liblj92's original decoder (MLV-App's)
and its fast one (MLVRaw Lab's), noise, flat, extreme, cropped and photo-like frames.

Checked against Magic Lantern's own `mlv_dump` (built from `modules/raw_video/mlv_rec` for the
host): it reads the files, split ones too, without an error; its DNGs of the frames (with
`--no-stripes --no-fixcp --no-fixfp`, which would change the synthetic pattern) have exactly the
written values at 10, 12 and 14 bits, uncompressed and LJ92 in both layouts; its WAV exactly the
written sound.

## Next

2. (Left of it: running the benchmark on phones; choosing the layout on real frames.)
3. The Android app: the camera (NDK Camera2, RAW16), the slot ring, the writer thread; DNG stills.
4. Sound and its sync; then crop and binning modes, HTJ2K, recording to a USB SSD.
