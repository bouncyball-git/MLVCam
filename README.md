# MLVCam

A raw video and stills camera for Android. MLVCam records the camera's raw output: the sensor's
undeveloped Bayer data, without the phone's demosaicing, sharpening, noise reduction, tone curve or
colour. Video is written as **MLV** (Magic Lantern Video), which opens in MLV App and Magic
Lantern's tools, and stills as **DNG**, which open in any raw developer.

## Contents

- [Screenshots](#screenshots)
- [Features](#features)
  - [Recording](#recording)
  - [Stills](#stills)
  - [Control](#control)
  - [Assist](#assist)
  - [Sound](#sound)
  - [Files](#files)
- [User's guide](#users-guide)
- [Requirements](#requirements)
- [Installation](#installation)
- [Opening the files](#opening-the-files)
  - [MLV 2.0 and MLV 2.1](#mlv-20-and-mlv-21)
- [Building](#building)
- [Licence](#licence)

## Screenshots

| | |
|:---:|:---:|
| ![The camera: the settings along the top, the histogram, a thirds grid, AF-C's focus box, the status bar](doc/screenshots/camera.jpg) | ![Manual focus: the distance wheel round the record and still buttons, with focus marks](doc/screenshots/manual-focus.jpg) |
| The camera: histogram, thirds grid, AF-C | Manual focus: the distance wheel and focus marks |
| ![The files: recordings and stills, newest first, with their details](doc/screenshots/files.jpg) | ![The player: an MLV clip, paused at full size, with its timeline and controls](doc/screenshots/player.jpg) |
| The file browser | The player |

## Features

### Recording
- Raw video as MLV 2.0 or [2.1](#mlv-20-and-mlv-21), up to the full sensor (for example
  4080×3072 at 30 fps on a Pixel 9 Pro XL), with sound.
- Codecs: **LJ92 lossless** (the sensor's exact values, about half the size), **LJ92 fine /
  small** (lossy, rounded below the sensor's noise), or **uncompressed**.
- Formats: full sensor, its 16:9 and 2.39:1 crops, binned sizes, pixel-for-pixel crop windows
  (3840×2160, 1920×1080…) and a free crop you draw yourself.
- Frame rates of 24, 25, 30, 48, 50 and 60 fps, where the lens offers them.
- A memory buffer rides out slow moments of the storage. If it can't keep up, frames are dropped,
  never corrupted. The expected MB/s and the minutes left are shown before you start.
- The phone's metadata in every file: colour matrices, white balance per frame, black and white
  levels, noise profile and lens shading map.
- With MLV 2.1, the camera's tilt for every frame (roll and pitch from the gravity sensor), in
  Magic Lantern's standard ELVL block.

### Stills
- The whole sensor frame as DNG, losslessly compressed, with the camera's colour calibration,
  noise profile and lens shading. Also while recording.

### Control
- Every lens that gives raw output: ultrawide, main, telephoto, front, and full-resolution
  sensor crops (such as 2× 49mm).
- Exposure: auto, auto locked (AE·L) or manual. Shutter by speed or 180°; ISO in third stops,
  with the sensor's base and analog maximum marked.
- White balance: auto, presets, or manual by temperature and tint, or by tapping something grey.
- Focus: AF-C, AF-S or manual, with focus marks and smooth focus pulls between them.
- Optical stabilisation on or off.
- Rotation: the controls follow the phone, or lock to portrait or landscape.

### Assist
- Zebras and false colour, measured from the raw frames (what the file holds).
- Scopes from the raw frames: histogram, waveform, RGB parade and vectorscope, with the noise
  floor marked; they float, so you can drag them anywhere.
- Focus peaking in red, green, yellow or white, at three levels.
- A magnifier from the raw frame itself (demosaiced on the GPU and developed as the player does,
  in wide colour on a wide-colour screen), or Android's own zoom.
- Grids: thirds, golden, diagonal, safe areas, golden spiral.

### Sound
- The phone's microphone or an external one; unprocessed or with Google's processing; 16 or 24
  bits; gain from −12 to +24 dB with a soft limiter. Kept in sync by the frames' capture times.

### Files
- Saved to `DCIM/MLVCam`, or to a USB drive or card when one is plugged in (split under 4 GB for
  FAT32).
- A built-in file browser and player: playback with sound, frame by frame, full resolution when
  paused, pinch to zoom.
- The player and the browser's thumbnails show everything the recording holds, as well as your
  screen can: in HDR on an HDR screen, in wide colour on a wide-colour one, chosen by itself.
- A look over the picture: sliders for exposure, contrast, vibrance, saturation, blacks, whites,
  shadows and highlights, and colour wheels for lift, gamma, gain and offset; one for the clips and one for the stills, without
  touching the files. The scopes, on clips and stills alike, show either the
  raw data or the picture as you see it.
- A user's guide in the app (**Help**), offline.

## User's guide

How to use every part of the app: **[read the user's guide](https://htmlpreview.github.io/?https://github.com/bouncyball-git/MLVCam/blob/main/android/app/src/main/assets/help/index.html)**
(the file itself: [android/app/src/main/assets/help/index.html](android/app/src/main/assets/help/index.html)).

The same guide is in the app, offline: tap **Help** in the bar along the bottom.

## Requirements

- Android 10 or later, on a 64-bit ARM phone (arm64-v8a).
- A camera that gives raw (RAW_SENSOR) output to apps through Camera2. Most recent phones do on at
  least their main lens; some only on some lenses.
- Fast storage: full-sensor recording needs 150–250 MB/s. Smaller formats, crops and the lossy
  codecs need far less.

Developed and tested on a Google Pixel 9 Pro XL.

## Installation

1. Get `MLVCam-<version>.apk`: from a release, or [build it](#building).
2. Open it on the phone and allow installing from that source when Android asks.
3. Start MLVCam and allow:
   - **Camera**;
   - **All files access**: MLV isn't a file type Android knows, so writing it to `DCIM` needs it;
   - the **microphone**, the first time you turn sound on.

Or from a computer, with USB debugging on: `adb install -r MLVCam-<version>.apk`.

## Opening the files

Copy the whole `DCIM/MLVCam` folder, or a recording with all its `.M00`, `.M01`… parts.

- **MLV** opens in [MLV App](https://github.com/ilia3101/MLV-App) and Magic Lantern's
  `mlv_dump`. MLV App exports DNG sequences for DaVinci Resolve and other editors, and ProRes and
  more.
- **DNG** stills open in Lightroom, Camera Raw, darktable, RawTherapee and other raw developers.
- The lossy codecs (**LJ92 fine / small**) need a recent MLV App.

### MLV 2.0 and MLV 2.1

A phone's raw frames need more than MLV 2.0 can hold: two colour matrices and the forward
matrices, and for every frame its white balance, black and white levels, noise profile and lens
shading map. MLVCam stores them in two records of its own, **PCAM** (the camera, once per file) and
**PFRM** (each frame). You choose how they're written with the **MLV** balloon in the bottom bar:

| | MLV 2.0 (the default) | MLV 2.1 |
|---|---|---|
| The file says | `v2.0` | `v2.1` |
| The phone's records | inside `DEBG` blocks, which every MLV reader skips | as blocks of their own, `PCAM` and `PFRM` |
| The camera's tilt (`ELVL`, each frame) | not written | written |
| Opens in | every MLV reader: MLV App, `mlv_dump`, FFmpeg | only software that supports MLV 2.1 (none released yet); MLV App and FFmpeg don't read it |

The picture and sound are the same in both: only the phone's metadata differs. Use
**MLV 2.0**: MLV 2.1 is for software that supports it, and none is released yet. The records are defined in
[doc/MLV-PHONE.md](doc/MLV-PHONE.md).

## Building

You need:
- CMake (and Ninja, if you have it) and a C++17 compiler, for the desktop tools and tests;
- a JDK 17 or later (`JAVA_HOME`, or Android Studio's own);
- the Android SDK with NDK 28 (`ANDROID_HOME`, or `sdk.dir` in `android/local.properties`).

On Linux or macOS:

```sh
./build.sh                # the desktop tools and tests, and the app's debug APK
./build.sh --pkg          # ... and the release APK: build/MLVCam-<version>.apk
./build.sh --test         # ... and run the tests
./build.sh --install      # ... and install the APK with adb
./build.sh --no-tools     # the app alone
./build.sh --help         # all the options
```

On Windows, `.\build.ps1` builds the app (`--pkg` for the release APK, `--install` to install
it). The desktop tools and tests need a POSIX system: use WSL.

The version is set in one place: `mlvcamVersion` in `android/app/build.gradle.kts`.

Local builds sign the release APK with the debug key. To publish it, set up a signing key of your
own in `android/app/build.gradle.kts`.

More about the internals:
- [doc/MLV-PHONE.md](doc/MLV-PHONE.md): the phone metadata blocks;
- [doc/SPEED.md](doc/SPEED.md): where a frame's time goes.

## Licence

MLVCam is free software, released under the **GNU General Public License, version 2 or later**
(GPL-2.0-or-later): see [LICENSE](LICENSE). Its MLV writer comes from
[Magic Lantern](https://magiclantern.fm)'s (GPLv2 or later). Its LJ92 decoder library,
[liblj92](third_party/liblj92), is MIT licensed.

MLV is the Magic Lantern Video format. MLVCam is not affiliated with Magic Lantern, Google or any
phone maker.

<p align="center">Copyright © Bouncyball</p>
