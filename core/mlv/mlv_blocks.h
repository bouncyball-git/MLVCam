/*
 * MLV v2.0 on-disk blocks, as Magic Lantern writes them.
 *
 * From Magic Lantern's modules/raw_video/mlv_rec/mlv.h and src/raw.h (struct raw_info), with the
 * layout of raw_vidx/mlv_3.c (2025), which is the same bytes. Changed for 64-bit hosts:
 * raw_info.buffer, a pointer on the camera, is a uint32_t here, so the struct has the camera's
 * size on arm64 and x86-64 too.
 *
 * Copyright (C) 2013 Magic Lantern Team, (C) 2026 the MLVCam authors.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef MLVCAM_MLV_BLOCKS_H
#define MLVCAM_MLV_BLOCKS_H

#include <stdint.h>

#ifdef __cplusplus
#define MLV_STATIC_ASSERT static_assert
#else
#define MLV_STATIC_ASSERT _Static_assert
#endif

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "MLV is little-endian and these structs are written as they are in memory"
#endif

#define MLV_VERSION_STRING "v2.0"
#define MLV_VERSION_STRING_PHONE "v2.1"   /* MLVCam's own blocks in it: PCAM and PFRM */

#define MLV_VIDEO_CLASS_RAW 0x01
#define MLV_VIDEO_CLASS_YUV 0x02
#define MLV_VIDEO_CLASS_JPEG 0x03
#define MLV_VIDEO_CLASS_H264 0x04
#define MLV_VIDEO_CLASS_FLAG_JPEG2000 0x10 /* MLV-App's HTJ2K frames */
#define MLV_VIDEO_CLASS_FLAG_LJ92 0x20
#define MLV_VIDEO_CLASS_FLAG_DELTA 0x40
#define MLV_VIDEO_CLASS_FLAG_LZMA 0x80

#define MLV_AUDIO_CLASS_WAV 0x01

#define MLV_FILE_FLAG_OUT_OF_ORDER 0x01
#define MLV_FILE_FLAG_DROPPED_FRAMES 0x02
#define MLV_FILE_FLAG_SINGLE_IMAGE 0x04
#define MLV_FILE_FLAG_STOPPED_BY_ERROR 0x08

/* raw_info.cfa_pattern: DNG's CFAPattern bytes (0 red, 1 green, 2 blue), first pixel lowest */
#define MLV_CFA_RGGB 0x02010100u
#define MLV_CFA_GRBG 0x01020001u
#define MLV_CFA_GBRG 0x01000201u
#define MLV_CFA_BGGR 0x00010102u

#pragma pack(push, 1)

typedef struct {
    uint8_t blockType[4];
    uint32_t blockSize; /* the whole block, this header included */
    uint64_t timestamp; /* microseconds from the start of the recording */
} mlv_hdr_t;

typedef struct {
    uint8_t fileMagic[4];     /* MLVI */
    uint32_t blockSize;
    uint8_t versionString[8]; /* "v2.0"; "v2.1": PCAM and PFRM blocks */
    uint64_t fileGuid;        /* the same in every file of a recording */
    uint16_t fileNum;         /* 0 .. fileCount - 1 */
    uint16_t fileCount;       /* 0: readers count the files themselves */
    uint32_t fileFlags;       /* MLV_FILE_FLAG_* */
    uint16_t videoClass;      /* MLV_VIDEO_CLASS_RAW | flags */
    uint16_t audioClass;      /* 0: none, 1: WAV */
    uint32_t videoFrameCount; /* in this file; 0 while recording */
    uint32_t audioFrameCount;
    uint32_t sourceFpsNom; /* fps x sourceFpsDenom */
    uint32_t sourceFpsDenom;
} mlv_file_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* VIDF */
    uint32_t blockSize;   /* header + frameSpace + frame data + any padding after it */
    uint64_t timestamp;
    uint32_t frameNumber;
    uint16_t cropPosX; /* where on the sensor the frame starts (8x2 blocks) */
    uint16_t cropPosY;
    uint16_t panPosX; /* the same, in pixels */
    uint16_t panPosY;
    uint32_t frameSpace; /* bytes between this header and the frame data */
} mlv_vidf_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* AUDF */
    uint32_t blockSize;
    uint64_t timestamp;
    uint32_t frameNumber;
    uint32_t frameSpace;
} mlv_audf_hdr_t;

/* struct raw_info of ML's src/raw.h as the camera stores it */
typedef struct {
    uint32_t api_version;
    uint32_t buffer; /* a pointer on the camera: 0 here */
    int32_t height, width, pitch;
    int32_t frame_size;
    int32_t bits_per_pixel;
    int32_t black_level;
    int32_t white_level;
    struct {
        int32_t x, y, width, height;
    } jpeg; /* DNG's crop: origin, size */
    struct {
        int32_t y1, x1, y2, x2;
    } active_area;
    int32_t exposure_bias[2];
    int32_t cfa_pattern; /* MLV_CFA_* (MLV-App ignores it: RGGB) */
    int32_t calibration_illuminant1;
    int32_t color_matrix1[18]; /* XYZ -> camera, 9 rationals (num, den) by rows */
    int32_t dynamic_range;     /* EV x 100 */
} mlv_raw_info_t;

typedef struct {
    uint8_t blockType[4]; /* RAWI */
    uint32_t blockSize;
    uint64_t timestamp;
    uint16_t xRes; /* the recorded frame's size */
    uint16_t yRes;
    mlv_raw_info_t raw_info;
} mlv_rawi_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* RAWC */
    uint32_t blockSize;
    uint64_t timestamp;
    uint16_t sensor_res_x;
    uint16_t sensor_res_y;
    uint16_t sensor_crop; /* crop factor x 100 */
    uint16_t reserved;
    uint8_t binning_x;
    uint8_t skipping_x;
    uint8_t binning_y;
    uint8_t skipping_y;
    int16_t offset_x; /* top-left of the recorded area on the full sensor (SHRT_MIN: unknown) */
    int16_t offset_y;
} mlv_rawc_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* WAVI */
    uint32_t blockSize;
    uint64_t timestamp;
    uint16_t format; /* 1: integer PCM */
    uint16_t channels;
    uint32_t samplingRate;
    uint32_t bytesPerSecond;
    uint16_t blockAlign;
    uint16_t bitsPerSample;
} mlv_wavi_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* EXPO */
    uint32_t blockSize;
    uint64_t timestamp;
    uint32_t isoMode; /* 0: manual, 1: auto */
    uint32_t isoValue;
    uint32_t isoAnalog;
    uint32_t digitalGain;  /* 1024 = 1 EV */
    uint64_t shutterValue; /* microseconds */
} mlv_expo_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* LENS */
    uint32_t blockSize;
    uint64_t timestamp;
    uint16_t focalLength; /* mm */
    uint16_t focalDist;   /* mm, 65535: infinity */
    uint16_t aperture;    /* f-number x 100 */
    uint8_t stabilizerMode;
    uint8_t autofocusMode;
    uint32_t flags;
    uint32_t lensID;
    uint8_t lensName[32];
    uint8_t lensSerial[32];
} mlv_lens_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* RTCI */
    uint32_t blockSize;
    uint64_t timestamp;
    uint16_t tm_sec;
    uint16_t tm_min;
    uint16_t tm_hour;
    uint16_t tm_mday;
    uint16_t tm_mon;
    uint16_t tm_year;
    uint16_t tm_wday;
    uint16_t tm_yday;
    uint16_t tm_isdst;
    uint16_t tm_gmtoff;
    uint8_t tm_zone[8];
} mlv_rtci_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* IDNT */
    uint32_t blockSize;
    uint64_t timestamp;
    uint8_t cameraName[32];
    uint32_t cameraModel; /* Canon's model ID; 0: not a Canon (readers use RAWI's matrix) */
    uint8_t cameraSerial[32];
} mlv_idnt_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* WBAL */
    uint32_t blockSize;
    uint64_t timestamp;
    uint32_t wb_mode; /* 6: custom (the gains), 9: kelvin */
    uint32_t kelvin;
    uint32_t wbgain_r; /* 1024 = 1.0 */
    uint32_t wbgain_g;
    uint32_t wbgain_b;
    uint32_t wbs_gm;
    uint32_t wbs_ba;
} mlv_wbal_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* ELVL: the electronic level (the camera's tilt) */
    uint32_t blockSize;
    uint64_t timestamp;
    uint32_t roll;  /* hundredths of a degree, 0..35999: the camera turned clockwise (seen from behind) */
    uint32_t pitch; /* hundredths of a degree, 0..35999: the lens tilted up (down: 36000 less) */
} mlv_elvl_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* DEBG */
    uint32_t blockSize;
    uint64_t timestamp;
    uint32_t type;   /* 0: text log; MLVCAM_DEBG_TYPE_PHONE: MLVCam's metadata */
    uint32_t length; /* bytes of data that follow (the block is padded after them) */
} mlv_debg_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* VERS */
    uint32_t blockSize;
    uint64_t timestamp;
    uint32_t length; /* bytes of the string that follows */
} mlv_vers_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* MARK */
    uint32_t blockSize;
    uint64_t timestamp;
    uint32_t type;
} mlv_mark_hdr_t;

typedef struct {
    uint8_t blockType[4]; /* INFO */
    uint32_t blockSize;
    uint64_t timestamp;
} mlv_info_hdr_t;

#pragma pack(pop)

MLV_STATIC_ASSERT(sizeof(mlv_hdr_t) == 0x10, "mlv_hdr_t");
MLV_STATIC_ASSERT(sizeof(mlv_file_hdr_t) == 0x34, "MLVI");
MLV_STATIC_ASSERT(sizeof(mlv_vidf_hdr_t) == 0x20, "VIDF");
MLV_STATIC_ASSERT(sizeof(mlv_audf_hdr_t) == 0x18, "AUDF");
MLV_STATIC_ASSERT(sizeof(mlv_raw_info_t) == 0xa0, "raw_info");
MLV_STATIC_ASSERT(sizeof(mlv_rawi_hdr_t) == 0xb4, "RAWI");
MLV_STATIC_ASSERT(sizeof(mlv_rawc_hdr_t) == 0x20, "RAWC");
MLV_STATIC_ASSERT(sizeof(mlv_wavi_hdr_t) == 0x20, "WAVI");
MLV_STATIC_ASSERT(sizeof(mlv_expo_hdr_t) == 0x28, "EXPO");
MLV_STATIC_ASSERT(sizeof(mlv_lens_hdr_t) == 0x60, "LENS");
MLV_STATIC_ASSERT(sizeof(mlv_rtci_hdr_t) == 0x2c, "RTCI");
MLV_STATIC_ASSERT(sizeof(mlv_idnt_hdr_t) == 0x54, "IDNT");
MLV_STATIC_ASSERT(sizeof(mlv_wbal_hdr_t) == 0x2c, "WBAL");
MLV_STATIC_ASSERT(sizeof(mlv_elvl_hdr_t) == 0x18, "ELVL");
MLV_STATIC_ASSERT(sizeof(mlv_debg_hdr_t) == 0x18, "DEBG");
MLV_STATIC_ASSERT(sizeof(mlv_vers_hdr_t) == 0x14, "VERS");

#endif
