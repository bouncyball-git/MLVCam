# mlvrec

A raw video and stills recorder for Android phones: stills as DNG, video as MLV (Magic Lantern
Video, v2.0: losslessly compressed or bit-packed raw frames, sound, and the phone's metadata), so
the recordings open in MLV-App, MLVRaw Lab and Magic Lantern's tools.

GPL-2.0-or-later (its MLV writer comes from Magic Lantern's, GPLv2 or later).

## Where it is

Step 1 of the plan, on the desktop: the MLV writer the phone will use, tested.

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

## Building and testing

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
build/mlv_synth out/test.MLV --frames 60 --size 1920x1080 --bpp 12   # a synthetic recording
build/mlvcheck out/test.MLV
```

The test writes recordings at 10, 12, 14 and 16 bits, split and not, with and without sound, in
both metadata forms, and reads every pixel, sound block and metadata record back.

Checked against Magic Lantern's own `mlv_dump` (built from `modules/raw_video/mlv_rec` for the
host): it reads the files, split ones too, without an error; its DNGs of the frames (with
`--no-stripes --no-fixcp --no-fixfp`, which would change the synthetic pattern) have exactly the
written values at 10, 12 and 14 bits, its WAV exactly the written sound.

## Next

2. LJ92 compression into the slots (Magic Lantern's encoder, made fast for ARM), with a benchmark
   run on a phone.
3. The Android app: the camera (NDK Camera2, RAW16), the slot ring, the writer thread; DNG stills.
4. Sound and its sync; then crop and binning modes, HTJ2K, recording to a USB SSD.
