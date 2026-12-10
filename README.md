# MLVCam

A raw video and stills recorder for Android phones: stills as DNG, video as MLV (Magic Lantern
Video, v2.0: losslessly compressed or bit-packed raw frames, sound, and the phone's metadata), so
the recordings open in MLV-App, MLVRaw Lab and Magic Lantern's tools.

GPL-2.0-or-later (its MLV writer comes from Magic Lantern's, GPLv2 or later).

## Screenshots

| | |
|:---:|:---:|
| ![The camera: the settings along the top, the histogram, a thirds grid, AF-C's focus box, the status bar](doc/screenshots/camera.jpg) | ![Manual focus: the distance wheel round the record and still buttons, focus marks on it, the histogram's clipping](doc/screenshots/manual-focus.jpg) |
| The camera, in landscape: the histogram, a thirds grid, AF-C | Manual focus: the distance wheel and its focus marks |
| ![The files: the recordings and stills, newest first, with their details](doc/screenshots/files.jpg) | ![The player: an MLV clip, paused at full size, with its timeline and controls](doc/screenshots/player.jpg) |
| The files: recordings and stills, with their details | The player: an MLV clip with its timeline |

## Where it is

Steps 1 to 3 of the plan: the MLV writer and the LJ92 encoder, the recorder that runs them on
threads, the DNG still writer, and the Android app that records with them (a first version: one
screen, the camera's automatic exposure).

- `core/mlv/mlv_blocks.h`: MLV v2.0's blocks, Magic Lantern's (`mlv_rec/mlv.h`, `src/raw.h`),
  their sizes checked, 64-bit safe.
- `core/mlv/mlv_writer.h`: builds a recording's blocks in the recorder's memory (Magic Lantern's
  `raw_vidx/mlv_3.c` design, `mlv_lite`'s file headers): frame slots the frame data is packed or
  compressed straight into, the headers written around it; sound; bit packing.
- `core/mlv/mlv_phone.h`: the phone's metadata (colour matrices, each frame's white balance,
  levels, noise and lens shading map), as DEBG blocks every MLV reader skips (MLV v2.0, the
  default) or as blocks of their own (MLV v2.1, chosen on the "MLV 2.0" balloon after STBY; MLVRaw
  Lab reads it, MLV-App and FFmpeg not yet): [doc/MLV-PHONE.md](doc/MLV-PHONE.md).
- `core/mlv/mlv_file.h`: writes the slots to NAME.MLV, NAME.M00... (splitting at a size, e.g. 4 GiB
  for FAT32), `writev`, optional `O_DIRECT` and preallocation; the counts set at the end.
- `core/mlv/mlv_reader.h`: reads a recording strictly (what MLV-App would take as damage is an
  error); the tests' and `mlvcheck`'s.
- `core/color/white_balance.h`: a colour temperature's neutral from a camera's calibration, and a
  neutral's temperature.
- `core/lj92/lj92_encoder.h`: the lossless JPEG encoder, writing into the slot, in the two layouts
  LJ92 MLVs are known to have (Canon's: 2 components, predictor 1; MLV-App's: 1 component,
  predictor 6), one pass (the table from the thread's previous frame) or two.
- `core/mlv/frame_encoder.h`: a frame, read where the camera left it (a pointer and a row stride),
  written into its slot as LJ92 or packed bits. RAWI says 14 bits for LJ92, as mlv_lite; a frame
  that would pass MLV-App's buffer for it (`w x h x 14 / 8`) is refused, not written.
- `core/rec/recorder.h`: the recorder. The camera's frame is copied into a staging buffer (values
  above the bit depth clipped) and the camera's buffer is free again; encoder threads match each
  frame with its capture result (its PFRM), encode it and put it in a byte ring (512 MB by default,
  an eighth of the phone's memory in the app) in frame order; a writer thread writes runs of
  frames. The ring absorbs storage stalls; when it and the staging buffers are full, frames are
  dropped (counted, MLVI's dropped-frames flag), never a damaged file.
- `core/dng/dng_writer.h`: a still as a DNG 1.4 with the phone's metadata (both colour matrices,
  calibration and forward matrices, black levels per CFA position, the noise profile, the lens
  shading map as GainMap opcodes), lossless JPEG in Adobe's layout (2 components, predictor 1:
  rawspeed takes no other) or uncompressed.
- `android/`: the app (Kotlin UI, the camera in native code: NDK Camera2). A RAW16 stream at the
  sensor's full size beside a preview; each frame goes from the image reader's buffer to the
  recorder, each capture result to its PFRM, with no Java in between. Frames are recorded RGGB (a
  sensor of another CFA from one row and/or column in, as MLV-App takes every frame as RGGB);
  stills keep the whole frame and the sensor's CFA. Files go to `DCIM/MLVCam` on the phone or on
  a USB drive (below).
- `core/lj92/lj92_decoder.h`: the reader's LJ92 decoder, for the streams MLVs hold (one table,
  predictor 1 or 6): up to three samples a table lookup, then each row's prediction (NEON on
  arm64). Its values are liblj92's, value for value (damaged frames too); other streams go to
  liblj92.
- `third_party/liblj92`: MLV-App's LJ92 library with MLVRaw Lab's fixes: the decoder for the
  streams ours leaves, and the tests' reference (MIT).

## Building and testing

```sh
./build.sh                  # the desktop tools and tests (build/) and the app's debug APK
./build.sh --pkg --test     # ... the release APK as build/MLVCam-<version>.apk, and the tests
./build.sh --help           # also --install (adb), --no-tools, --no-app
```

On Windows `.\build.ps1` builds the app (`--pkg`: the release APK, `--install`); the desktop tools
need a POSIX system (WSL). The version is set once, `mlvcamVersion` in
`android/app/build.gradle.kts`: the app's and the software named in its files. By hand:

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
build/mlv_synth out/test.MLV --frames 60 --size 1920x1080 --bpp 12   # a synthetic recording
build/mlvcheck out/test.MLV
build/mlv_synth out/lj.MLV --lj92                                     # LJ92 frames (Canon's layout)
tools/android-bench.sh --size 4080x3072 --bits 10 --threads 4       # on a phone, through adb
tools/android-bench.sh --stagebench                                 # each stage, each kind of core
tools/vectorize-report.sh                                           # the hot loops the compiler makes NEON

cd android && ./gradlew assembleDebug                               # the app (JDK 17+: JAVA_HOME)
adb install -r -g app/build/outputs/apk/debug/app-debug.apk
```

The debug app also runs on the emulator (x86_64; the emulated back camera has RAW).

`lj92bench` (also `build/lj92bench` on the desktop) times the encoder in both layouts, one and two
passes, on one thread and on several, against liblj92's own encoder, on photo-like frames or a raw
dump (`--raw`). 12.5 MP (4080 x 3072) 10-bit photo-like frames, Canon's layout, one pass:

| | one thread | four threads | |
|---|---|---|---|
| Pixel 9 Pro XL (Tensor G4) | 14.7 ms (855 MP/s) | 170 fps | liblj92's encoder 54 ms; packing 5.2 ms |
| i7-1165G7 laptop | 27 ms (450 MP/s) | 146 fps | liblj92's encoder 56 ms; packing 6 ms |

Canon's layout is the smaller of the two (5.94 against 6.03 bits a pixel), one pass costs nothing
in size; it is the recorder's. On arm64 the entropy coder is NEON (eight samples at once; the
Pixel's figures above; the scalar coder did 20.8 ms and 126 fps there), elsewhere scalar; both
write the same bytes (`Encoder::Options::coder` picks one, for tests).

Where a frame's time goes, stage by stage, on each kind of core, in the app while recording (the
recorder times its stages: the `stages:` line in `adb logcat -s MLVCam`), inside each stage
(simpleperf), and which loops the compiler already makes NEON: [doc/SPEED.md](doc/SPEED.md).

The recorder's tests push frames as a camera would (with a row stride, capture results before,
after or never), at full speed, on one thread, split, with `O_DIRECT`, on a slow storage (frames
dropped, the file whole), and read every value and record back; the DNG tests read the stills'
tags, opcodes and every value back (LibRaw reads them too). The tests also pass on the phone
(`tools/android-bench.sh`) and under ThreadSanitizer.

The tests write recordings at 10, 12, 14 and 16 bits, split and not, with and without sound, in
both metadata forms, uncompressed and LJ92 in both layouts, and read every pixel, sound block and
metadata record back; the encoder's streams are decoded by liblj92's original decoder (MLV-App's),
its fast one (MLVRaw Lab's) and ours, noise, flat, extreme, cropped and photo-like frames; ours
gives liblj92's values on 600 damaged streams too (changed bytes, cut short, markers in the data;
streams of liblj92's own encoder among them).

Checked against Magic Lantern's own `mlv_dump` (built from `modules/raw_video/mlv_rec` for the
host): it reads the files, split ones too, without an error; its DNGs of the frames (with
`--no-stripes --no-fixcp --no-fixfp`, which would change the synthetic pattern) have exactly the
written values at 10, 12 and 14 bits, uncompressed and LJ92 in both layouts; its WAV exactly the
written sound.

## On a phone

A Pixel 9 Pro XL records the main camera's full sensor (4080 x 3072 RAW16, 10 bits, 30 fps) as
LJ92 MLV with no dropped frames while the storage keeps up: 3.9 to 4.8 bits a pixel on real
frames (6 to 7.4 MB a frame, 180 to 220 MB/s), the encoders at about 50 ms a frame each (six of
them, a fifth of their time). Its flash takes ~185 MB/s for the first ~4 GB, then ~105 MB/s
(nearly full storage, its fast cache used up): from about half a minute in, full-sensor 30 fps
drops frames. The recorder's write-behind (FileSink) keeps the flash writing all along, so the
ring shows this at once and stopping doesn't wait for gigabytes of page cache; a stop with a full
ring takes as long as writing it out.

Recordings and stills go to `DCIM/MLVCam` (on the phone `/sdcard/DCIM/MLVCam`; over USB the
phone's DCIM folder), into the media index as they are done. MLV isn't a media type Android
knows, so writing it there takes "All files access", which the app asks for the first time.

### The screen

A cinema camera's: the picture first, the controls small at its edges on thin glass
(`android/.../Hud.kt`), upright as the phone is held, portrait or landscape. The activity itself
stays portrait, so the preview and the camera session never restart (a recording goes on through
a turn): only the layer of controls turns, laid out for each. It takes the whole screen: the
system bars hidden (a swipe from an edge shows them a moment; back for good, after another app's
window or the shade, they're hidden again at once); in landscape the side with the camera's hole
keeps its controls in by the hole's depth, clear of it. The system's green camera/microphone
indicator is Android's own (no app can hide it; after a few seconds it shrinks to a dot): the
controls take no notice of it.

- Along the top, centred, a balloon for each setting: the frame rate, shutter, ISO, exposure (AE
  auto, AE·L locked, M manual), the lens (as its choices: "1× 24mm", "0.5× 12mm", …), the format, the codec, the focus mode,
  OIS last. A
  tap opens its choices under it as a wheel, no window round it: five of them, the chosen one in a
  balloon at the centre (near the list's ends, at its place), the others fainter toward the ends;
  turned, it takes the choice it stops on; a tap on the chosen one closes it.
  Each balloon is as wide as the widest it may say, so none changes size as values change.
- Along the bottom, centred, a balloon for each part of the status: ● STBY in green
  (standby) or "● REC" and the timecode in red, the MLV version, **Assist** (the
  exposure aids and scopes, see below: it names the scope on, else the aid, else "Assist"); then
  the info balloon (**Info**; lit
  while its panel's open, amber when the panel has a warning: under 2 minutes of space left). A tap
  on it (or on the recording's state) opens the info panel at the screen's centre, kept narrow: the frame rate measured and MB/s, the space free and its minutes,
  where the lens is focused ("Focus 21 cm", in AF's state's colour), then smaller the RAW frame, the sound and,
  recording, its counts (frames, dropped, MB, buffer, staging, encode), and the phone's load as
  far as Android lets an app know it (`Load.kt`, each second): the app's CPU (its share of all the
  cores), each CPU cluster's clock (little · mid · big), the GPU's clock of its top, and the heat
  (Android's thermal headroom, 100% where it throttles hard, and its state: cool, warm, hot,
  throttling; hot and over amber, **Info** too). The whole phone's CPU load, the GPU's and the
  TPU's are closed to apps (on the Pixel, `/proc/stat`, Mali's `utilization`, the TPU's files:
  denied). A tap on it or **Info** closes it. Then **Help**, the user's guide
  (`assets/help/index.html` in `HelpActivity`'s WebView: offline, no JavaScript, the app's version
  put in, turning with the phone; the camera idle meanwhile; not while recording; ↑ to its top, ✕
  to close). Then **Rotate**, the rotation lock (below). Then
  the mute button (muted: the microphone off, the meter there but flat) and the sound's meter (a tap: the sound's panel), a bar a channel (a peak meter read each screen frame: up at
  once, down 24 dB a second, the highest held 1.5 s); last, the player's (▶): the file browser.
  The bar's balloons in two widths: the recording's state and the sound's the long ones, MLV,
  Assist and Info the widest of their three texts; in one row (landscape: the long ones 140 dp;
  portrait: the row's rest, its text a little smaller if even that won't fit).
- In MF, between them at the right (portrait: the bottom), the focus arch: a band half a ring
  round, open to the edge, the lens's distance along it, dragged; the distance by the red marker.
  The record button (pale at rest, bright with a breathing glow while recording) and the still
  button ("Still" on it) side by side, a little in from the arch's opening, centred along it. Stills (DNG) are compressed as the video is: LJ92, or uncompressed.
- The file browser (a tap on ▶, the bottom row's last balloon; not while recording): a card over the camera,
  turned with the layer, the recordings and stills of DCIM/MLVCam (the phone, a card, the USB
  drive) newest first, each with its first frame (made once, kept in the app's cache), its length,
  MLV version, size, frame, rate, codec, sound, date and where; All / Videos / Stills; a list, or a grid (the switch by ✕: the
  pictures alone, three or more a row, each with its length or DNG on it; kept). A tap plays it (the
  player; Back returns to the browser); a hold asks to delete it (a recording with its .M00...
  parts). A tap outside, ✕ or Back closes it. While it's open the camera idles (the preview
  keeps its last frame): no RAW, a small stream at its lowest rate and the microphone kept, so to
  Android both stay in use and its camera and microphone chip, which brings the status bar and
  clock over the app, isn't shown again as the camera resumes (to and from the player too). The
  app gone to the background, the camera closes.
- The recorded frame: corner marks and a centre cross. Full screen (a crop's format, under its
  choices: "Full screen"; or a pinch out, in to leave): the recorded part as large as the screen
  takes, the rest round it dimmed as far as the screen goes.
- Every balloon as wide as the most it can say (its widest choice, "AWB 88800K", "8888×8888"):
  a value changing moves nothing; each is always there. Warnings (magnified, frames dropped, the
  buffer filling, saving) have a line of their own under the settings.

(Debug builds: `am start -n org.mlvcam.app/.MainActivity --ei turn 90` or `-90` turns the layer,
for screenshots.)

### Modes

**Camera**: every view with RAW output, as zoom and 35 mm equivalent (the Pixel 9 Pro: 0.5x 12mm,
1x 24mm, 2x 49mm, 4.5x 110mm, 9x 220mm, front 18mm, front 20mm). Android lists a phone's back
cameras as one logical camera; its lenses (ultrawide, telephoto) are recorded from as physical
cameras (both streams from that lens, its own characteristics and each frame's own metadata: the
files say camera "0/3"). The Pixel also offers each back lens's sensor middle as a camera of its
own ("in-sensor zoom": the sensor's size half, read pixel for pixel, not binned; RAW at its
whole size alone, 30 fps at most): the main lens's is 2x 49mm (the 50 MP sensor's own
resolution), the telephoto's 9x 220mm (the ultrawide's, 25mm, is the main lens's view, and fails:
left out). The front camera: the whole sensor (18mm, 3840 x 2736) or its middle (20mm).

The preview is our own (`android/.../PreviewView.kt`): the camera's preview stream into a texture,
drawn with OpenGL ES into a surface that fills the screen and never changes size. Another lens,
format or rate keeps the camera and microphone open (only the capture session is made again: no
system status bar), and the picture keeps its last frame until the new session's first, which
brings the new shape with it (the frames' sensor timestamps tell the sessions apart): no black, no
squeezed frames, no layout. The recorded frame's marks are placed the same way. The preview stream
has the output's shape, or the nearest the camera offers (the front lens's 3440 x 2448 has none: 4:3),
which the camera crops from the sensor's middle; the marks, a tap's focus point and the magnifier
are mapped through that crop.

**Format**: the frame recorded, from the lens's RAW16 outputs: each whole (4080 x 3072 4:3),
at 16:9 and 2.39:1, the sensor's own binned outputs (2032 x 1536 and its crops: 60 fps, less
rolling shutter), and centred windows pixel for pixel of the 12.5 MP output (3840 x 2160, 2560 x 1440, 1920 x 1080
"crop": a narrower view). The same frame from two outputs (16:9 from 4:3, a 16:9 output) is
listed once, from the faster one. Last, a **free** crop in each output not binned ("4080 x 3072
free"): any size and place in it. "Edit crop" (under its choices) shows its frame on the preview to
drag: an edge or a corner to size it, inside it to move it; a bar in the record buttons' place keeps
a shape (Free, 16:9, 1.85, 2.39, 4:3, 1:1), says the size and MB/s as it changes, centres it, and
is closed by Done. The width goes by 8 pixels, the height by 2, at least 256 x 128; each lens and
output keeps its own. A window is drawn over the preview; the status shows the
recording's MB/s and the minutes the destination holds. (On the Pixel 9 Pro the 12.5 MP output
is itself the 50 MP quad-Bayer sensor binned 2x2 on the chip: a regular Bayer frame; its 50 MP
readout isn't offered to apps.)

**fps**: the format's rates (auto exposure: its fixed AE ranges; manual: 24, 25, 30, 48, 50, 60
up to the format's fastest, all exact on the Pixel).

**ISO, shutter**: auto, or either set: the exposure manual, the other taken on from auto's (no
jump); either back to auto: both. Shutter 180 degrees or 1/24 to 1/8000. "AE lock" holds auto
exposure and auto white balance (focus is its own, below). ISO's choices: third stops within the lens's range, with its
base (the lowest, gain 1: the most highlight room) and the top of its analog gain among them,
marked ("22 base", "704 analog max"); above that, "digital": the sensor's digital gain alone,
brighter numbers but no less noise and highlights clipped sooner (better: the analog top, raised
afterwards). The ISO balloon turns amber over it. Auto is capped there ("Cap 704: on" under auto
in ISO's choices; on by default): over it half a second, the app takes over, AE off, the ISO at
the analog top and the exposure as long as auto's allows up to the frame ("AE cap"); the frames'
mean level then says the light, and auto comes back as it would be under the top again (by a fifth
of a stop, more if it goes straight back over). The camera's AE knows no top, and its compensation
doesn't hold it in the dark: the Pixel at 24 fps stops at its analog top itself, but at 60 fps
(1/60 the longest) its main sensor goes to ISO 1410 even at -4 EV. Off: the camera's AE alone.
The limits as the Pixel 9 Pro XL gives them: main 22 to 704 (ISO 11277 digital), tele 49 to 1103,
ultrawide 53 to 1194, front 54 to 1212. On the Pixel 9 Pro XL alone (`ISO_MARKS` in `Modes.kt`, by its
model name), two more marks from a dark-frame sweep (the frame-to-frame noise a third stop at a
time, the lenses covered): "clean", where the noise in raw levels falls though the gain rises (a
cleaner gain stage: tele, ultrawide and front at 80, main at 50 and 200), and "invariant", above
which raising ISO no longer lowers the noise against the light, only the highlights' room (tele
640, ultrawide and front 800, 9x 250; the main sensor still improves at 1250). Other phones: base,
analog max and digital only, which every camera reports.

**WB**: Auto (the balloon says the temperature it has, "AWB 7200K"), **Manual**, or the camera's
presets (Daylight, Cloudy, Shade, Twilight, Tungsten, Fluorescent, Warm fluorescent). Manual opens
its panel in the record buttons' place (landscape: at the side; the picture seen meanwhile;
chosen, or tapped again in the wheel): the white's temperature (2000 K to 10000 K by 50) and tint
(-50 green to +50 magenta; a tap on a value: 5600 K, tint 0) and its R and B gains (1 / its R/G
and B/G), either pair setting the other, applied as they move. A tap on the picture puts the box
there and measures it, a pinch sizes it (3% to 60% of the frame's height; measured after): the raw frame's R, G and B in it (over black;
cells near white left out; the lens's colour shading there undone by its map) set all four
("measured: R/G 0.439 · B/G 0.706 · ≈6835 K, tint -20"). Tap focus is off and its box hidden
meanwhile. The balloon: "WB 7540K" (auto's is "AWB"); until a white is set, auto ("WB?").
Temperature and tint come from the lens's own calibration (`core/color/white_balance.h`: its
XYZ -> camera matrices weighted by 1/CCT between their illuminants, DNG's rule; the white on the
Planckian locus, off it by the tint as Adobe's: 1 = 1/3000 across it in CIE 1960 uv; a white's
temperature and tint found together). Manual sets AWB off and the gains of its white, the
preview's colours through the lens's forward matrices at its temperature; the frames carry that
neutral (PFRM, WBAL with the kelvin set, the stills' AsShotNeutral). For raw only the neutral is
recorded: the white balance can always be changed afterwards. The camera's presets report their
neutrals (Daylight 4886 K, Cloudy 5358 K, Shade 7575 K, Tungsten 2896 K, Fluorescent 3727 K on the
Pixel's front lens) and look as a temperature near them does. Auto white balance runs with manual
exposure too. In low light the Pixel's AE lengthens
frames past its fixed range (30 fps comes at 29.73); the file then says the rate the frames come
at, as of the start.

**Codec**: uncompressed (bit-packed: the values at their bit depth, no CPU), LJ92 (lossless, 4 to
5 bits a pixel on the Pixel) or LJ92 fine or small (lossy, below).

**Lossy LJ92** (`core/lj92/lj92_curve.h`): the values through a curve onto fewer codes, coded
losslessly; a CURV block takes the codes back, which current MLV-App and MLVRaw Lab apply to any
frame after decoding (an MLV-App from before its HTJ2K support ignores it: wrong tones). The curve
follows the camera's noise profile at the recording's start (this ISO's): each code a step of half
the noise (fine) or of the noise (small), never under 1; black and white codes of their own (black
exact, clipped highlights still white). Its error is about a quarter (fine) or half (small) of the
noise at most. The saving depends on the scene: on photo-like test frames fine ~34%, small ~50%;
on the Pixel's dark ISO 1410 frames (noise ~2 levels at black: fine's steps stay 1 there) fine
~0, small ~19% (2.76 MB a 4080 x 1706 frame against 3.41). The curve costs a lookup a value: an
encode 10-25% longer. (MLVCam's own 2x2 binning, sums
of four: two bits more, is still in the recorder and its tests, no longer in the app: the
sensor's binned outputs do it faster.)

On the Pixel, all of these held with no drops over 6 s: 4080 x 2286 at 60 fps (~265 MB/s, the
flash's fast part), 2032 x 1534 (the sensor's binning) at 60 fps (~85 MB/s), 2.39:1 from 4080 x
2288 at 30 fps (~100 MB/s). The ultrawide recorded 4032 x 3024 at 30 fps (118 frames, none
dropped) and a DNG; it and the telephoto run at their formats' rates (the ultrawide's 4032 x 2272
at 60 fps).

### Exposure aids, focus peaking and scopes

All but focus peaking from the RAW frames (`core/scope`), what is recorded, not the camera's
processed preview: its tone curve, its gain, its own highlights and its corrections would give a
clip, a band or a level that isn't the file's. The status bar's **Assist** opens their panel
(portrait: one column; landscape: two, the exposure's rows and the scope left, peaking, the
magnifier and the grid right); the balloon says "Assist" always, dim while none is on:

- **Exposure**: off, **zebras** or **false colour**, over the preview (its shader, from a texture
  of the raw frame's cells; the stream and the raw frame both the sensor's way, so it falls where
  the picture is). Zebras: white diagonal stripes from 95%, 98% (the default) or only the clipped
  of the white level (the brightest raw channel of a cell), red stripes where clipped. False
  colour, by the white-balanced luminance in stops under the clip (the colour matrix's, Rec.709's
  weights), the rest a grey picture: red clipped, yellow the last stop under it, pink a stop over
  middle grey (skin's highlights), green middle grey (±½ stop), blue 8 to 9 stops under the clip,
  purple deeper (the noise); its legend, in stops from the clip, in the **Info** panel while it's
  on. **Middle grey** where the panel says: 2½, 3½ (the default) or 4½ stops under the clip.
- **Scope**, in the top's left corner (a tap on it: the next): the **histogram** (each raw channel,
  not balanced, so each clips at the white: 12 stops under the clip to it, a tenth of a stop a
  bin, a bar at the right and "clip n%" for the clipped; counted by raw value, each value's count
  spread over the stops it spans, so the shadows' few values are a smooth curve, not a comb), the
  **waveform** (each column as the phone is held, the white-balanced luminance in stops, the clip
  on top, a line each 2 stops, the green line middle grey; each value's stops worked out, not
  looked up by the range's steps, and dithered over its span: no rows in the shadows; every other
  cell row, the columns evened: 3 or 4 cells each made stripes), the **RGB parade** (the raw
  channels so, side by side: which clips first; every fourth cell row) or the **vectorscope**
  (blocks of 4 x 4 cells averaged first: a cell is one pixel a channel, its colour mostly noise, a
  face a faint cloud; white-balanced, through the camera's colour matrix to sRGB, brought up so
  middle grey is 18% as a developed picture has it, else a well-kept RAW's colours sit dim by the
  centre, past white all three channels down together, the hue kept; Rec.709's curve, as Cb
  across and Cr up; the 75% bars' targets and the skin tone line; the darkest, under 8 stops, and
  the clipped left out).
- **Focus peaking**: off (the default), **red**, **green**, **yellow** or **white**, over all the
  rest (the preview's shader): the stream's luminance through a 3 x 3 Sobel filter, at its own
  texel, the edges past the **level** marked (Low 1.4, Mid 1.0 (the default), High 0.7 of the
  gradient). From the stream, not the RAW: the raw frame's cells are too coarse for an edge, and
  the magnifier's RAW window is only its part; sharpening in the stream makes edges a little
  stronger, the same for all, so what's in focus is still what's marked most. In the dark, the
  noise speckles at High.
- **Grid**, over the recorded frame (a crop's own, else the whole picture), thin and faint: off,
  **thirds**, **golden** (the phi grid: lines at 0.382 and 0.618), **diagonal** (corner to
  corner), **safe** (the 90% action-safe and 80% title-safe frames) or **spiral** (the golden
  spiral: a golden rectangle's squares, a quarter circle across each, stretched over the frame
  along its long side; a tap on Spiral again turns it, its eye in each corner in turn).

The histogram and the waveform (and parade) mark the **noise floor** with a dashed line: the read
noise, from the noise profile Android gives with each frame (its offset at black, the mean of the
four CFA positions' roots), as stops under the clip, so it moves with ISO (about 9.6 stops under
at ISO 400 on the Pixel's main camera). Under it is the sensor's own noise: a capped lens reads
there too, and the recording holds no detail there.

The lens's shading (the camera's map with each frame) is undone for all but the clipping, as a
development undoes it: without, the front lens's 2 stops of fall-off showed an evenly lit door
in rings. Clipping stays the raw value's (clipped is clipped, whatever the gain). One pass makes
them all from a 2x2 Bayer cell every 4 pixels (1008 x 568 of the Pixel's 4032 x 2272), ten times a
second, only what's on: the camera's callback gathers the cells (~3 ms), a thread of its own does
the rest (~10-30 ms on the Pixel, on a small core). A 6 s recording at 24 fps with false colour
and the vectorscope on dropped no frame.

### Focus

**OIS**: the lens's optical stabilization on (the default) or off, where the lens has it (the
Pixel: the main lens and the telephoto, with their crops; elsewhere the balloon says "no OIS"); the camera's own result confirms it (the log: "OIS: asked ..., the
result says ..."). Electronic stabilization stays off: it would crop and warp the picture, not the
RAW frame.

**Rotate** (the status bar's, after Help; lit while locked): "Auto-rotate" (the default) or
"Locked":
the controls held as they are, portrait or landscape (kept as `turnLock`/`turnLocked`), and the
stills' and frames' orientation with them (the native side given that turn's angle, not the
phone's), so shooting straight up or down doesn't flip it. The help and the player open held the
same way (`holdTurn`); let go, the controls follow the phone again from its next reading.

Apart from exposure, kept across lens switches: **AF-C** (continuous), **AF-S** (focuses once, then
holds) or **MF** (the bar: the closest focus on the left, infinity on the right; it starts where
AF had the lens). The distance beside it is the lens's, from the camera (green: in focus, red:
not found). A tap on the picture focuses there (AF-C keeps to it, AF-S focuses on it once), shown
by a box a twelfth of the frame's short side, the region the camera measures; a double tap: AF-C on
the whole frame. **Focus marks** (MF): under the focus drop-down's wheel, while MF is at its centre, three
actions, in full (a tap does one): *Set mark*
(a small red circle inside the arch at the lens's distance; kept per lens), *Clear* (all of them)
and *Speed* (a panel: the pull's time, 0.3 to 10 s, and its ease in and out, the share of the time
it speeds up and slows down). A tap on a mark pulls the focus to it in that time (along the bar;
the mark ringed meanwhile, timed by the display's frames, not the system's animation scale); a
long press clears it; touching the bar stops a pull. A long press magnifies the preview 4x about that point from the
**RAW** itself, not the camera's processed picture (its sharpening and noise reduction would show
a focus the file doesn't have): each frame the camera's callback copies the window shown (the
raw frame over the factor and a margin, ~1-2 ms) through a table per CFA position (black off,
white-balanced); the preview's shader demosaics it (Malvar, He and Cutler's 5x5: sharp, no
softening of its own), the colour matrix, middle grey to 18%, a display curve. At 4x a raw pixel
is about two of the screen's. The camera's own crop isn't used, so auto exposure and white
balance go on measuring the whole frame; the recording and DNGs are the whole frame as ever.
Another long press: the whole. Assist's **Magnifier** chooses: **RAW (GPU)** (the default, as
above) or **Android** (the camera's crop region: its processed picture zoomed, the digital zoom
at most, auto exposure and white balance held meanwhile, as they'd measure the part shown alone);
a change while magnified shows the same part by the other. All of it works while recording; each frame's PFRM says
the lens's distance and whether it was moving (`mlvcheck` counts those frames).

Every lens of the Pixel focuses: the ultrawide from 2 cm, the main from 10.5 cm, the telephoto
from 80 cm, the front from 20 cm, all to infinity, each through MF's whole range. The back lenses
take focus through the logical camera's request (they accept no focus settings of their own). On
the Pixel, a recording with two AF-S refocuses and MF moved: 32 of 300 frames with the lens moving,
none dropped. Not yet tried: whether a tap focuses on what is under it in a lit scene with near
and far things (the box's mapping to the sensor is the inverse of the recorded area's frame).

### Sound

With "sound" on, the microphone (AAudio, 48 kHz stereo on the Pixel, taken as float, written
24-bit (the default) or 16-bit: a choice of the panel; 24 keeps a quiet source's detail, 16 is what
every MLV reader takes) runs with the camera. A tap on the meter: the sound's panel. **Unprocessed** (the default:
the microphone as it is, no automatic gain or noise suppression; the Pixel doesn't say it has
such a source, yet opens it; where it fails, Android's) or **Google processed** (the camcorder
preset: automatic gain, noise suppression; not changed while recording), and a **gain**, -12 to
+24 dB (a tap on its value: 0 dB), applied to the float samples before they're 16-bit (a quiet
source kept fine; raised afterwards it would be coarse), over -1 dBFS a soft knee to full scale
instead of clipping; the meter shows it as recorded. (In a quiet room, Pixel 9 Pro XL: unprocessed
~-85 dBFS of noise, camcorder ~-90 (its suppression), the voice and generic presets ~-68.) Every recording has it on the video's
timeline (doc/MLV-PHONE.md: Sound): each 10 ms of it stamped with its capture time on the
camera's clock, from the first frame's timestamp to the last frame's end, sound lost in an
overrun silence in its place. On the Pixel a recording of 479 frames at 24 fps (19.96 s) had its
sound to the end (20.0 s: to the end of the last 100 ms block) with
nothing to correct; mlv_dump extracts it whole.

The camera's own sounds (`Beeps.kt`; the sound panel's **Camera sounds / Silent**, kept): Android's
camera sounds (MediaActionSound) for a still and a recording's start and stop, and two of ours made
in code: a focus found as a stills camera says it (two quick high pips, a piezo's 2.9 kHz softened
square, quieter than Android's record sounds: -39.5 dBFS while sounding, theirs -30 and -24), a low double tock for a focus not found. Manual WB's measure has no sound: its box
flashes green (measured) or red (not), fading back in 0.7 s. The focus's only for one asked for (a tap on the picture, AF-S chosen), once it has
settled; not AF-S's own focus as the camera starts. None with the phone on silent or vibrate (a
still's shutter where the law asks for it, Japan, Korea). Kept out of recordings: the start's
sound first and the recording 0.45 s after it (a stop meanwhile: none recorded), the stop's once
the recording has let the microphone go; while recording no focus or still sound (but the
law's shutter). Checked on the Pixel: a 2.5 s recording's sound had neither (its quietest the
start, -97 dBFS, the room ~-87).

### Playback

"files" lists the recordings and stills in DCIM/MLVCam on the phone, on drives mounted as a path
and on the USB drive granted through the document picker (read through its documents: the reader
opens the .MLV and its .M00, .M01... by name), newest first. A recording plays half size (each 2x2
cell one pixel: no demosaicing), as the camera saw it: black and white levels, each frame's lens
shading map and white balance (a frame without its own: the nearest frame's; recordings made before
9 December 2026 lost the last frame's), the camera's forward matrix to sRGB, upright as the phone was held
(`core/play/render.h`, tested on the desktop: a grey card comes out grey at its brightness,
clipped highlights white). Decoder threads (six on the Pixel) decode and render the frames just
ahead of the playhead, a presenter shows each at its time: play, pause, a frame back or on, seek.

With sound, the sound plays (AAudio, fed from the AUDF blocks by a thread of its own) and the
pictures follow its clock: each frame at its capture time against the sample being heard (the
stream's timestamps), one decoded too late skipped. Played back on the Pixel the pictures keep
within 8 ms of the sound (most within 0.3), through pauses. Without sound: at the recording's
rate, slower when decoding can't keep up, never out of order.

Paused, the frame is made again at full size (`renderFull`: each pixel's other colours from its
neighbours, bilinear, then as the half picture; four threads, ~60-80 ms a 4080 x 1706 frame) and
shown so. Pinch to zoom, drag to look around, a double tap for fit or 1:1 with the full size's
pixels, a tap shows or hides the controls (playing, they fade after 3 s untouched).

The player has the recorder's look, the whole screen, turning with the phone. Along the top the
file's balloons: its name, MLV version, size, rate, codec, sound, and last its state ("playing 24.0
fps", "paused · full size", with the zoom when zoomed: "· 1:1", "· 2.5×"). Along the bottom, over a shade rising from the edge: the
timecode (HH:MM:SS:FF), the frame of how many, the length; the timeline (ticks each second, or 5,
10... when they crowd; dragged anywhere along it, it scrubs, a bubble with the timecode over the
handle, and playing goes on from where it let go); the transport: loop, the clip before, to the
start, a frame back, play / pause (a white disc in a ring; at the end, it plays from the start), a
frame on, to the end, the clip after (the browser's order, among what it showed: with Videos chosen clips only, with Stills stills only, swipes too), ⓘ: the file's information as a modal
(a recording's: files, format, size, bits, codec, frames, rate, length, sound, the phone's camera
record, colour, the first frame's exposure and focus, the blocks; a still's: size, bits,
compression, camera, EXIF's exposure, colour; for both its size, date and place), then ✕ to close. Fitted (not zoomed), a swipe left
or right goes to the clip after or before, stills too: the picture follows the finger, and let go
past 15 % of the screen (120 dp at most), or flicked, it goes; else it springs back (held back where there's
none that way). Small and centred (no wider than 560
dp), as low as the screen allows.

On the Pixel a 4080 x 3070 LJ92 recording plays at its 30 fps, ~80 ms a frame a decoder (reading,
decoding, the picture). A frame of the phone's (4 bits a pixel) decodes in ~17 ms on the big core
(liblj92: ~40), unpacked at 10 bits in ~1.4 ms (was ~13), its picture made in 12-17 ms on the fast
cores (was 31-60: bands of rows, NEON, turned in 4 x 4 blocks; `doc/SPEED.md`). A 4080 x 1706
recording at 60 fps plays at its rate, ~36 ms a frame a decoder.

Stills: MLVCam's own DNGs are read back (`core/dng/dng_reader.h`: IFD0's tags, the lossless JPEG
or uncompressed strip, the GainMaps as the shading map) and made as a paused frame is, at full size
(a 4032 x 3024 still: ~90 ms read, ~150 ms made on the desktop; Android's DNG decoder took 1.2 s on
the Pixel). Any Bayer pattern is read: one other than RGGB (MLVCam 0.1.0's stills were GBRG) from
its first red, so RGGB, a row or column fewer each side (4080 x 2288 shown 4080 x 2286), its black
levels and maps' greens moved with it. Any other DNG (another compression, byte order...) goes to
Android's decoder.

### No HTJ2K

MLVCam wrote MLV-App's HTJ2K frames until 2026-12-08 (OpenJPH). Recording speed is what MLVCam is
for, and HTJ2K was ~10 times as slow as LJ92 on the phone (a 12.5 MP frame 142 ms on the big core
against LJ92's 14; OpenJPH's ARM code is its portable one, and its WASM SIMD code run through NEON
was slower still); on the phone's noisy frames it was hardly smaller. Lossy LJ92 (above) takes its
place. MLVCam's reader turns HTJ2K files away; MLV-App and MLVRaw Lab read them.

### USB drives

A USB drive (or a card) plugged in is where recordings and stills go, as a camera's card: in
`DCIM/MLVCam` on it, the status saying where, its free space and the minutes left in the mode.
Recordings on it are split under 4 GiB (.MLV, .M00, ...: a FAT32 drive takes no larger file, and
Android doesn't say which file system a drive has). Android shows apps a drive mounted as a path
(with "All files access", as the Pixel's exFAT SSD) or only through the document picker (then
asked for once; each file made as a document, its descriptor given to the native writer:
FileSink's `open`). A drive ejected while recording stops the recording, its files whole (the
emulator's card); one pulled out should fail it, the status saying so (not yet tried).

On the Pixel (USB 3, an exFAT SATA SSD in an ASMedia enclosure): 2032 x 1534 LJ92 at 60 fps for
62 s (5.3 GB, 86 MB/s) with no drop until the stop (one frame), split at 4.29 GB; full-sensor 30
fps (~150 MB/s) drops frames once the ring fills: the phone wrote at ~106 MB/s, the same drive
395 MB/s on a laptop. The phone's 900 mA port can be too little for a drive: this one dropped out
once (a USB-C hub with power passthrough fixes that); Android checks a drive at mounting, and
mounts one plugged in while the phone is locked only after unlocking.

Every choice is kept for the next start.

## Next

3. (Left of it: opening the phone's files in MLV-App and MLVRaw Lab.)
4. Left: a clap test of the sound's sync; lossy LJ92 in a lit scene; why the
   phone writes a USB SSD at a quarter of its speed.
