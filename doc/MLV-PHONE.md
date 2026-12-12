# MLVCam's MLV files: phone metadata

MLVCam writes MLV v2.0 files: Magic Lantern's blocks, byte for byte (`core/mlv/mlv_blocks.h`),
`"v2.0"` in MLVI (or, as an option, MLV v2.1: below). A phone's raw frames need more than MLV v2.0 holds: two colour matrices, the
forward matrices, and for each frame its white balance, its black and white levels, its noise
profile and its lens shading map. MLVCam stores those in two records, **PCAM** (the camera, once)
and **PFRM** (a frame), defined here.

## Where the records go

MLV-App and MLVRaw Lab take a block type they don't know as damage (MLV-App then searches the next
128 MB byte by byte for a block it knows). They skip `NULL`, `BKUP` and `DEBG` blocks by their size
without reading them. So a record goes in one of two forms, the same bytes after the header:

- **DEBG form**, MLV v2.0 (the default; every MLV reader opens the file):

  | Bytes | |
  |---|---|
  | `mlv_debg_hdr_t` | `blockType` "DEBG", `type` = `0x4E4F4850` ("PHON" read as a little-endian u32), `length` = the record's bytes |
  | 4 | the record's tag: "PCAM" or "PFRM" |
  | 2 | the record's version (u16) |
  | 2 | 0 |
  | ... | the record's body |
  | 0..7 | zeros up to a multiple of 8 (outside `length`, inside `blockSize`) |

- **Native form**, MLV v2.1 (an option; only readers that know the records open the file well):

  | Bytes | |
  |---|---|
  | `mlv_hdr_t` | `blockType` "PCAM" or "PFRM" |
  | 2 | the record's version (u16) |
  | 2 | 0 |
  | ... | the record's body |
  | 0..7 | zeros up to a multiple of 8 |

A reader takes both forms. In the native form a record's length is `blockSize` - 16 - 4, padding
included; the bodies below say how long they are, so padding is never read as data. A reader
ignores a record of a version newer than it knows, and the bytes after the fields it knows in a
record of its own version. The header's timestamp is the recording's (microseconds from its start).

## MLV v2.0 (compatible) and MLV v2.1

**What MLV v2.0 says about blocks of one's own** (Magic Lantern's `mlv.h`, the only definition
there is): nothing. A fixed list of block types, no rule for new ones, no names set aside. DEBG is
"debug messages for development use, contains no production data", its `type` "for now 0 - text
log". What readers do with a block type they don't know: mlv_dump and FFmpeg skip it by its size;
MLV-App and MLVRaw Lab (before its v2.1 support) take it as damage and search for the next block
they know. Every reader skips DEBG by its size. FFmpeg's probe opens a file only if its MLVI says
"v2.0"; MLV-App doesn't look at the version (it prints it).

So the two forms above are two versions of the format, said in MLVI's `versionString`:

- **MLV v2.0, compatible** (the default): `"v2.0"`; the records in the DEBG form. Every MLV
  reader opens the file; those that know the records read them.
- **MLV v2.1**: `"v2.1"`; the records in the native form, PCAM and PFRM blocks of their own. The
  version says the file has the two block types, so a reader knows them from the header on. A
  reader of v2.0 only takes them as unknown blocks (MLV-App: damage, its search; FFmpeg won't
  probe the file). A writer says "v2.1" only when the file has the records: one without them
  stays "v2.0".
- **A reader takes both forms whatever the version says.** A DEBG block is a record only if its
  `type` is "PHON", its `length` at least 8 and within the block, and its first four bytes "PCAM"
  or "PFRM"; any other DEBG block (Magic Lantern's text logs: `type` 0) is skipped.

MLVRaw Lab reads both forms and writes either (its MLV export's "MLV 2.0 (compatible)" and "MLV
2.1").

### In MLVCam (built 9 December 2026)

- `MLV_VERSION_STRING_PHONE` "v2.1" (`core/mlv/mlv_blocks.h`); `Writer::fileHeaders` writes it in
  MLVI when `metaForm == Native` and the recording has its PCAM, else "v2.0".
- The app: a balloon after STBY, "MLV 2.0" or "MLV 2.1"; a tap chooses (2.0 by default; kept as
  "mlv21"; not while recording), the choice said until the next touch.
- The strict reader (as MLV-App takes it): PCAM / PFRM in a v2.1 file "block 'PCAM' (MLV v2.1)
  unknown to MLV-App"; `mlvcheck` reads a v2.1 file as with `--native`, its version printed, "MLV
  v2.1: PCAM and PFRM blocks, which MLV-App doesn't know yet".
- Tests: a native-form recording says "v2.1", the DEBG form "v2.0".

All numbers are little-endian. `srational` is an i32 numerator and an i32 denominator (Android's
`Rational`, DNG's SRATIONAL). Matrices are 3x3, by rows. Strings are a u16 byte count and that
many bytes of UTF-8, no terminator.

## PCAM, version 1: the camera

Once, in the first file, after the standard headers.

| Type | Field | |
|---|---|---|
| u32 | flags | 1: illuminant 2 and its matrices given; 2: forward matrices given; 4: calibration matrices given |
| u16 | illuminant1 | EXIF LightSource (17 Standard A, 21 D65, ...): Android's SENSOR_REFERENCE_ILLUMINANT1 |
| u16 | illuminant2 | SENSOR_REFERENCE_ILLUMINANT2 (0 if not given) |
| srational[9] | colorMatrix1 | XYZ -> camera (SENSOR_COLOR_TRANSFORM1) |
| srational[9] | colorMatrix2 | SENSOR_COLOR_TRANSFORM2 (zeros if not given) |
| srational[9] | calibration1 | SENSOR_CALIBRATION_TRANSFORM1 (identity if not given) |
| srational[9] | calibration2 | SENSOR_CALIBRATION_TRANSFORM2 |
| srational[9] | forward1 | white-balanced camera -> XYZ D50 (SENSOR_FORWARD_MATRIX1; zeros if not given) |
| srational[9] | forward2 | SENSOR_FORWARD_MATRIX2 |
| u32 | sensorCfa | the sensor's CFA (`MLV_CFA_*`, DNG's CFAPattern bytes) |
| u32 | storedCfa | the recorded frames' CFA (RAWI says the same) |
| i32[4] | activeArray | the sensor's active array: left, top, right, bottom, pixels |
| i32[4] | recordedArea | the area of the active array the frames show, the same way, in the active array's pixels (a smaller RAW16 output of the sensor's is taken as the active array's centre at the integer scale that fits) |
| u8 | binX | pixels of the active array in one recorded pixel, across: the sensor mode's scale times MLVCam's binning (1, 2, 4) |
| u8 | binY | down |
| u16 | sensorOrientation | degrees (SENSOR_ORIENTATION) |
| u8 | lensFacing | 0 back, 1 front, 2 external |
| u8 | 0 | |
| u16 | whiteLevel | the sensor's (SENSOR_INFO_WHITE_LEVEL) |
| f32 | focalLength | mm |
| f32 | aperture | f-number |
| f32[2] | sensorSize | the active array's physical size, mm |
| string | manufacturer | "Google" |
| string | model | "Pixel 9 Pro XL" |
| string | cameraId | the camera Android recorded with: the physical camera's ID if known, else the logical one |
| string | software | what wrote the file: "MLVCam 1.2.0" |

## PFRM, version 1: a frame

Before each VIDF, in the same file, with that frame's number.

| Type | Field | |
|---|---|---|
| u32 | frameNumber | the VIDF's |
| u32 | flags | 1: noise profile given; 2: lens shading map given; 4: the lens shading map is the previous PFRM's (none stored here); 8: the lens was moving (focusing: LENS_STATE) |
| i64 | sensorTimestamp | ns (SENSOR_TIMESTAMP; its time base: SENSOR_INFO_TIMESTAMP_SOURCE) |
| i64 | exposureTime | ns |
| i64 | frameDuration | ns |
| i32 | iso | SENSOR_SENSITIVITY |
| f32 | focusDistance | diopters (0: infinity) |
| f32 | focalLength | mm (a zooming camera's) |
| f32 | aperture | f-number |
| srational[3] | asShotNeutral | SENSOR_NEUTRAL_COLOR_POINT |
| f32[4] | black | SENSOR_DYNAMIC_BLACK_LEVEL, per CFA position of the **stored** frame, row by row, of the stored values (binned by mlvcam: four times the sensor's) |
| f32 | white | SENSOR_DYNAMIC_WHITE_LEVEL, of the stored values (binned: four times) |
| u16 | orientation | the device's rotation when the frame was captured, degrees |
| u16 | 0 | |
| f64[8] | noise | if flags & 1: S, O per stored CFA position (noise = sqrt(S x + O), x the stored signal 0..1 between black and white; binned: a quarter of the sensor's) |
| u16, u16 | mapWidth, mapHeight | if flags & 2 |
| f32[w x h x 4] | shading | if flags & 2: gains for R, the even rows' green, the odd rows' green, B (four planes, each row by row; the rows are the **stored** frame's: a frame started a row in has Android's two greens swapped), over the whole `activeArray`, its points from corner to corner (Android's LENS_SHADING_MAP, its planes in this order); the frame is `recordedArea` of it |

## The standard blocks, for readers that don't know PCAM

- IDNT: `cameraName` the phone's name, `cameraModel` 0 (no Canon ID: MLV-App then takes RAWI's
  matrix).
- RAWI: `raw_info.color_matrix1` = the PCAM matrix for D65 (MLV-App uses one matrix),
  `calibration_illuminant1` its illuminant, `cfa_pattern` the stored CFA, the levels of the first
  frame.
- WBAL: `wb_mode` 6 (custom), `wbgain_r/g/b` the first frame's as-shot neutral over its green, 1024 = 1
  (Magic Lantern's "1/canon_gain": the inverse of dcraw's multipliers; mlv_dump writes them as
  AsShotNeutral); `kelvin` the Manual white's colour temperature (0: the camera's auto or a preset), the
  gains still the white balance.
- RAWC: `sensor_res` the active array, `binning_x/y` as PCAM's, the offsets where `recordedArea` starts.
- MLV-App ignores `cfa_pattern` and takes every frame as RGGB. MLVCam starts a non-RGGB sensor's
  frames one row and/or column in, so they are RGGB (`storedCfa`), and PCAM's `recordedArea` says
  where they are.

## Recording modes

MLVCam records a RAW16 output of the camera (the full sensor, or a smaller mode of its own: a
crop, a binned readout), cropped (a centred window starting on an R) and optionally binned 2x2 by
mlvcam: each stored value the sum of the four values of its colour in a 4x4 block, so a 10-bit
sensor's binned frames are 12-bit, nothing rounded off. RAWI, PFRM and PCAM describe the stored
values and where they come from.

## File layout

Each file starts with MLVI; the first file then has RAWI, RAWC, IDNT, EXPO, LENS, RTCI, WBAL, WAVI
(if there is sound), VERS and PCAM; a NULL block pads the headers to the block alignment (4096
bytes by default). Then frames, each a PFRM, an ELVL (MLV v2.1 only: below), a VIDF and a NULL block up to the block alignment,
and AUDF blocks, each with its NULL block. A VIDF ends at its frame data rounded up to 4 bytes, an
AUDF exactly at its sound: readers take a block's bytes after `frameSpace` as the frame or the
sound (Magic Lantern's mlv_lite pads frames inside the VIDF; padding in an AUDF would be heard). Splitting
makes `.M00`, `.M01`... after the `.MLV`, each with its own MLVI (the same GUID), as Magic Lantern
does; `fileCount` is set in every file when the recording ends.

## The tilt: ELVL

In an MLV v2.1 only (an MLV v2.0 has none): Magic Lantern's electronic level block
(`mlv_elvl_hdr_t`, 24 bytes), one before each frame's VIDF, its timestamp the VIDF's: the phone's
gravity sensor (else its accelerometer) at 50 Hz, the sample nearest the frame's sensor timestamp. Left out for a frame with none within half a second (the
first frames, while the sensor starts) and on a phone with neither sensor.

| Type | Field | |
|---|---|---|
| u32 | roll | hundredths of a degree, 0..35999: the camera turned clockwise, seen from behind, from the **stored** frame's horizon level; the angle the stored frame is to be turned clockwise by for its horizon to be level (a phone held upright, a back camera's 90° sensor: about 9000) |
| u32 | pitch | hundredths of a degree, 0..35999: the lens tilted up from the horizon (down: 36000 less, so 10° down is 35000) |

Roll is undefined with the lens straight up or down (then 0).

## Lossy LJ92

LJ92 frames as above, of codes: the values through a curve (MLVCam's `lj92/lj92_curve.h`), the
stream's precision the codes' bits; a CURV block (16-byte header, then each code's value, 2 ^ bits
little-endian u16) takes them back. MLV-App (its master, `video_mlv.c`) and MLVRaw Lab read the
first CURV block and apply it to every frame after decoding, whatever the codec. RAWI as for LJ92:
14 bits, the real levels.

## Sound

PCM (WAVI), 16 or 24 bits a sample (WAVI's bitsPerSample, blockAlign = channels x bits / 8; 24-bit
little-endian in 3 bytes, as WAV has it; Magic Lantern itself writes 16 only, and readers made for
it may not take 24), on the video's timeline: the first sample is at the first VIDF's sensor
timestamp, sample n at n / rate after it (the frames' timestamps and the sound's capture times on
one clock: Android's CLOCK_BOOTTIME for a camera of REALTIME timestamps). Sound lost on the way (an
input overrun) is silence in its place; sound off its place by more than 5 ms (the two clocks'
drift) is moved back in one step. It ends at the last frame's end (its timestamp plus a frame at
RAWI's rate), the last AUDF padded with silence to the others' size: every AUDF has the same
number of samples (100 ms by default), as mlv_dump places AUDF n at n times that size in the .wav.
AUDF timestamps are their first sample's place on the timeline, in microseconds.
