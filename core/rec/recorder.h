// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The recorder: raw frames from the camera to an MLV recording, on threads of its own.
//
//   camera thread  pushFrame: the frame copied into a staging buffer (none free: the frame is
//                  dropped), binned if asked, values above the bit depth clipped to it, queued in the order it came; the camera's buffer is free again as
//                  soon as it returns
//   result thread  pushMetadata: the frame's capture result (Android's comes apart from the image)
//   encoders       each frame with its result (or without: once a later frame's has come, the
//                  results coming in frame order, or after metaWait): its PFRM, its data
//                  (FrameEncoder: LJ92 or packed) and headers built in a scratch slot, then copied
//                  into the byte ring, as small as it came out; the ring's room taken in the
//                  frames' order (a FIFO: the writer never waits for a frame that can't get room)
//   writer         the ring's frames in order, a run of them a write (FileSink), each numbered as
//                  it goes (its VIDF's and PFRM's frame number); then their room free again; after
//                  each run the sound ready, in AUDF blocks
//   sound thread   pushSound: the sound (info.audioChannels > 0) with its capture time, put on the
//                  video's timeline by a SoundAligner (sample 0 at the first frame's timestamp, the
//                  end at the last frame's end)
//
// The ring absorbs storage stalls (the file system's pauses); when it is full the encoders wait,
// the staging buffers fill and frames are dropped (counted; MLVI's dropped-frames flag). A frame
// that can't be stored (LJ92 past MLV-App's buffer) is dropped too. Frame numbers count the frames
// recorded (consecutive); the timestamps are the sensor's, so a dropped frame shows as a gap in
// time.
#pragma once

#include "mlv/mlv_file.h"
#include "mlv/mlv_phone.h"
#include "mlv/mlv_writer.h"
#include "rec/sound.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mlvcam {

struct RecorderConfig {
    RecordingInfo info;  // the frames as stored (their size, bits, LJ92 or not...)
    // 2: the frames given are binned 2x2 (pushFrame's are twice the size each way; the stored
    // values sums of four: info's bits, levels and the PFRMs say so: the caller's)
    int bin = 1;
    bool hasCamera = false;
    PhoneCamera camera;  // PCAM
    int encoderThreads = 0;            // 0: the cores less two, 1 to 6
    int stagingFrames = 6;             // raw frames waiting for an encoder
    size_t ringBytes = 512u << 20;     // encoded frames waiting for the writer
    int64_t metaWaitNs = 300'000'000;  // how long a frame waits for its capture result
    size_t maxMetaBytes = 64 * 1024;   // a PFRM's room (a shading map of up to ~60 x 60), its ELVL's
    // The camera's tilt when a frame (its sensor timestamp) was taken, for its ELVL block: roll and
    // pitch in hundredths of a degree (mlv_elvl_hdr_t); false: none known (no ELVL). Called from
    // the encoder threads. None: no ELVL blocks.
    std::function<bool(int64_t sensorTimestampNs, int32_t& roll, int32_t& pitch)> level;
    size_t maxWriteBytes = 32u << 20;  // a write's bytes at most (a run of frames)
    FileSink::Options file;
    int testWriteDelayMs = 0;          // tests: a slow storage (the writer sleeps after each write)
    int64_t soundToleranceNs = 5'000'000;   // sound this far off its place is moved back to it
    // an AUDF's sound; every AUDF the same size (mlv_dump puts AUDF n at n times its size in the
    // .wav, as ML's recorders write them): the last one padded with silence past the video's end
    int soundBlockMs = 100;
};

struct RecorderStats {
    uint64_t captured = 0;     // frames given to pushFrame while recording
    uint64_t dropped = 0;      // of them, not recorded (no staging buffer free, or not storable)
    uint64_t written = 0;      // frames in the files
    uint64_t withoutMeta = 0;  // written without their capture result (it came too late)
    uint64_t bytes = 0;        // the files' bytes
    size_t ringUsed = 0, ringSize = 0;
    int stagingUsed = 0, stagingSize = 0;
    double encodeMs = 0;       // an encoder's time for a frame, on average
    // where the time goes (averages): the staging copy (on the caller's thread, pushFrame), the
    // encoded frame's copy into the ring, a write (several frames); the writes' speed
    double copyMs = 0, copyMaxMs = 0, ringCopyMs = 0, writeMs = 0, writeMBs = 0;
    uint64_t writes = 0;
    // frames encoded on each CPU, and their encoding's time there (where the system put the
    // encoders: a phone's cores differ by several times)
    static constexpr int kCpus = 16;
    uint64_t encodedOn[kCpus] = {};
    double encodeMsOn[kCpus] = {};
    int encoders = 0;          // encoder threads (encoders x 1000 / encodeMs: the frames a second they keep up with)
    uint64_t soundFrames = 0;  // sample frames in the files (with the last block's padding)
    uint64_t soundSilence = 0, soundSkipped = 0;  // put in for sound lost; left out as overlapping
    int soundCorrections = 0;
    bool failed = false;       // stopped by an error (errorText)
    std::string errorText;
};

// The stats' times as a line (for a log): where each frame's time went, and the encoders' cores
std::string stageSummary(const RecorderStats& s);

class Recorder {
public:
    Recorder();
    ~Recorder();
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    bool start(const std::string& path, const RecorderConfig& config, std::string* error);

    // A frame (the recording's width x height, times `bin` each way; `stride` values a row) and
    // its sensor timestamp (ns). Copies it; false if it was dropped (or the recorder isn't recording).
    bool pushFrame(const uint16_t* data, size_t stride, int64_t sensorTimestampNs);
    // A frame's capture result, matched to its frame by `meta.sensorTimestamp`. Before or after
    // the frame.
    void pushMetadata(const PhoneFrame& meta);
    // Sound: `frames` sample frames (24-bit values, -2^23 .. 2^23 - 1, in 32 bits; info.audioChannels
    // interleaved, at info.audioRate), the first captured at `timeNs` on the frames' clock. Copied;
    // written as info.audioBits says: 24 as they are, 16 rounded.
    void pushSound(const int32_t* pcm, size_t frames, int64_t timeNs);

    // Takes no more frames, waits for those taken to be written, closes the files. False if the
    // recording failed (`error`: why).
    bool stop(std::string* error);

    bool recording() const { return running_.load(); }
    RecorderStats stats() const;
    const std::vector<std::string>& paths() const { return sink_.paths(); }

private:
    struct Staged {
        uint64_t seq;        // the order it came in
        int64_t timestamp;   // the sensor's
        int64_t arrivedNs;   // (steady clock) when it came
        uint64_t timeUs;     // from the recording's first frame
        int buffer;          // its staging buffer
    };
    struct Encoded {
        bool ok = false;     // false: not stored (dropped)
        size_t at = 0, bytes = 0;            // in the ring
        size_t vidfAt = 0;                   // its VIDF, from `at`
        size_t pfrmNumberAt = SIZE_MAX;      // its PFRM's frame number, from `at` (none: SIZE_MAX)
    };

    void EncoderLoop();
    void WriterLoop();
    void WriteSound(bool all);   // (writer thread) the sound ready: whole blocks, or all of it
    void Fail(const std::string& what);

    RecorderConfig config_;
    std::unique_ptr<Writer> writer_;
    FileSink sink_;
    std::atomic<bool> running_{false};
    bool stopping_ = false;  // (under mutex_)

    // staging, the frames waiting, the capture results waiting
    std::vector<std::vector<uint16_t>> staging_;
    std::vector<int> freeStaging_;
    std::deque<Staged> ready_;
    uint64_t accepted_ = 0;               // frames taken (the next one's seq)
    int64_t firstTimestamp_ = -1;
    std::map<int64_t, PhoneFrame> meta_;  // by sensor timestamp
    mutable std::mutex mutex_;
    std::condition_variable readyCv_;     // ready_ or meta_ changed, or stopping

    // the ring (a FIFO in seq order) and the frames encoded, by seq
    std::unique_ptr<uint8_t, void (*)(void*)> ring_{nullptr, nullptr};
    size_t ringSize_ = 0, ringHead_ = 0, ringUsed_ = 0;
    std::deque<std::pair<size_t, size_t>> ringBlocks_;  // (at, bytes) of the frames in it, oldest first
    size_t RingTake(size_t bytes);                       // (under ringMutex_) where, or SIZE_MAX: no room now
    void RingGive();                                     // (under ringMutex_) the oldest frame's room back
    uint64_t allocTurn_ = 0;              // the seq whose turn it is to take room
    std::map<uint64_t, Encoded> encoded_;
    bool writerStop_ = false;             // no more frames than writerTotal_ will come
    uint64_t writerTotal_ = 0;
    mutable std::mutex ringMutex_;
    std::condition_variable ringCv_;      // room freed, or a turn passed
    std::condition_variable encodedCv_;   // a frame encoded

    // sound
    SoundAligner sound_;
    bool soundDone_ = false;              // finished: no more pushed (under soundMutex_)
    int64_t lastTimestamp_ = -1;          // the last frame taken's (under mutex_)
    std::unique_ptr<uint8_t, void (*)(void*)> soundSlot_{nullptr, nullptr};
    size_t soundBlockFrames_ = 0;
    uint32_t soundNumber_ = 0;
    std::atomic<uint64_t> soundWritten_{0};
    mutable std::mutex soundMutex_;
    std::vector<int32_t> soundScratch_;

    std::vector<std::thread> encoders_;
    std::atomic<int> encoderCount_{0};
    std::thread writerThread_;

    std::atomic<uint64_t> captured_{0}, dropped_{0}, written_{0}, withoutMeta_{0}, bytes_{0}, encodeNs_{0}, encodedN_{0};
    std::atomic<uint64_t> copyNs_{0}, copyMaxNs_{0}, copyN_{0}, ringCopyNs_{0}, writeNs_{0}, writes_{0}, writeBytes_{0};
    std::atomic<uint64_t> encodedOn_[RecorderStats::kCpus] = {}, encodeNsOn_[RecorderStats::kCpus] = {};
    std::atomic<bool> failed_{false};
    std::string errorText_;  // (under mutex_)
};

}  // namespace mlvcam
