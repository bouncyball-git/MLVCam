// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// Writes a recording's blocks to its files: NAME.MLV, then NAME.M00, NAME.M01... when a file would
// pass the split size (as Magic Lantern's mlv_lite: each file starts with its headers, the first
// with all of them). At the end every file's MLVI gets its counts and the number of files.
//
// One thread at a time (the recorder's writer thread). POSIX.
#pragma once

#include "mlv/mlv_writer.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct iovec;

namespace mlvcam {

class FileSink {
public:
    struct Options {
        uint64_t splitBytes = 0;  // 0: one file; FAT32: 4 GiB - 1 (kFat32Limit)
        bool direct = false;      // O_DIRECT (buffers and sizes aligned to the Writer's blockAlign)
        uint64_t preallocate = 0; // bytes to reserve for the first file (fallocate); trimmed at the end
        // Write-behind (Linux, without O_DIRECT): each window of this many bytes is sent to the
        // storage as soon as it is written, and once the next one is, waited for and dropped from
        // the page cache. The storage then writes all along (close has little left to flush, the
        // page cache doesn't fill with the recording), and a storage slower than the recording
        // holds the writer up: the recorder's ring shows it at once. 0: the kernel's own writeback.
        uint64_t writeBehind = 32u << 20;
        // Files opened by the caller (Android's Storage Access Framework: a USB drive's files exist
        // only as documents): given a file's name (NAME.MLV, NAME.M00...), returns a descriptor
        // open for reading and writing at its start, -1 if it can't (`error`). Kept open to the
        // end (the headers' counts written through it). Empty: open() by path.
        std::function<int(const std::string& name, std::string* error)> open;
    };
    static constexpr uint64_t kFat32Limit = 0xFFFFFFFFull;

    FileSink() = default;
    ~FileSink();
    FileSink(const FileSink&) = delete;
    FileSink& operator=(const FileSink&) = delete;

    // `path` ends in .MLV (the others are named from it).
    bool open(const std::string& path, const Writer& writer, const Options& options, std::string* error);

    // Writes whole blocks (`bytes` of them, holding `videoFrames` VIDF and `audioFrames` AUDF
    // blocks). A new file is started first if they would pass the split size.
    bool write(const void* data, size_t bytes, uint32_t videoFrames, uint32_t audioFrames, std::string* error);
    // The same for several buffers in one call (writev)
    bool write(const iovec* parts, int count, uint32_t videoFrames, uint32_t audioFrames, std::string* error);

    // Sets the counts and `fileFlags` (MLV_FILE_FLAG_*) in every file and closes them (those
    // written, also after a failed write).
    bool close(uint32_t fileFlags, std::string* error);

    const std::vector<std::string>& paths() const { return paths_; }

    static std::string chunkPath(const std::string& mlvPath, uint16_t fileNum);

private:
    struct FileInfo {
        uint32_t videoFrames = 0, audioFrames = 0;
    };
    bool StartFile(uint16_t fileNum, std::string* error);
    void WriteBehind();
    bool FinishFile(std::string* error);

    const Writer* writer_ = nullptr;
    Options options_;
    std::string path_;
    int fd_ = -1;
    bool open_ = false;   // (from open() to close(): the file being written may have failed)
    uint64_t fileBytes_ = 0;
    uint64_t sentTo_ = 0, waitedTo_ = 0;  // write-behind: the current file sent to the storage, and done, up to
    std::vector<std::string> paths_;
    std::vector<int> kept_;   // (Options::open) the finished files' descriptors
    std::vector<FileInfo> files_;
    std::vector<uint8_t> headers_;
};

}  // namespace mlvcam
