// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "mlv/mlv_file.h"

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/uio.h>
#include <unistd.h>

namespace mlvcam {
namespace {

std::string Errno(const std::string& what, const std::string& path) {
    return what + " " + path + ": " + std::strerror(errno);
}

// write() until all is written (it may write less)
bool WriteAll(int fd, const iovec* parts, int count, size_t bytes) {
    std::vector<iovec> v(parts, parts + count);
    iovec* p = v.data();
    int n = count;
    while (bytes) {
        ssize_t r = ::writev(fd, p, n > IOV_MAX ? IOV_MAX : n);
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (r == 0) {
            errno = ENOSPC;
            return false;
        }
        bytes -= size_t(r);
        size_t done = size_t(r);
        while (n && done >= p->iov_len) {
            done -= p->iov_len;
            ++p;
            --n;
        }
        if (n) {
            p->iov_base = static_cast<uint8_t*>(p->iov_base) + done;
            p->iov_len -= done;
        }
    }
    return true;
}

bool PwriteAll(int fd, const void* data, size_t bytes, off_t at) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    while (bytes) {
        ssize_t r = ::pwrite(fd, p, bytes, at);
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (r == 0) {
            errno = ENOSPC;
            return false;
        }
        p += r;
        at += r;
        bytes -= size_t(r);
    }
    return true;
}

}  // namespace

FileSink::~FileSink() {
    if (fd_ >= 0) ::close(fd_);
    for (int fd : kept_) ::close(fd);
}

std::string FileSink::chunkPath(const std::string& mlvPath, uint16_t fileNum) {
    if (fileNum == 0) return mlvPath;
    std::string p = mlvPath;
    const size_t dot = p.find_last_of('.');
    if (dot != std::string::npos && p.find('/', dot) == std::string::npos) p.resize(dot);
    char ext[8];
    std::snprintf(ext, sizeof ext, ".M%02u", unsigned(fileNum - 1));
    return p + ext;
}

bool FileSink::open(const std::string& path, const Writer& writer, const Options& options, std::string* error) {
    if (open_ || fd_ >= 0) {
        if (error) *error = "already open";
        return false;
    }
    writer_ = &writer;
    options_ = options;
    path_ = path;
    paths_.clear();
    files_.clear();
    for (int fd : kept_) ::close(fd);
    kept_.clear();
    if (!StartFile(0, error)) return false;
    open_ = true;
    if (options_.preallocate) {
        // Reserves the space so the file system doesn't look for it while recording (best effort)
#ifdef __linux__
        ::fallocate(fd_, FALLOC_FL_KEEP_SIZE, 0, off_t(options_.preallocate));
#endif
    }
    return true;
}

bool FileSink::StartFile(uint16_t fileNum, std::string* error) {
    const std::string p = chunkPath(path_, fileNum);
    if (options_.open) {
        const size_t slash = p.find_last_of('/');
        std::string e;
        fd_ = options_.open(slash == std::string::npos ? p : p.substr(slash + 1), &e);
        if (fd_ < 0) {
            if (error) *error = "can't create " + p + (e.empty() ? "" : ": " + e);
            return false;
        }
    } else {
        int flags = O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC;
#ifdef O_DIRECT
        if (options_.direct) flags |= O_DIRECT;
#endif
        fd_ = ::open(p.c_str(), flags, 0644);
        if (fd_ < 0) {
            if (error) *error = Errno("can't create", p);
            return false;
        }
    }
    paths_.push_back(p);
    files_.push_back({});
    writer_->fileHeaders(fileNum, headers_);
    // (O_DIRECT wants the memory aligned too)
    void* aligned = nullptr;
    if (::posix_memalign(&aligned, writer_->info().blockAlign, headers_.size()) != 0) {
        if (error) *error = "out of memory";
        return false;
    }
    std::memcpy(aligned, headers_.data(), headers_.size());
    iovec v{aligned, headers_.size()};
    const bool written = WriteAll(fd_, &v, 1, headers_.size());
    std::free(aligned);
    if (!written) {
        if (error) *error = Errno("can't write", p);
        return false;
    }
    fileBytes_ = headers_.size();
    sentTo_ = waitedTo_ = 0;
    return true;
}

bool FileSink::write(const void* data, size_t bytes, uint32_t videoFrames, uint32_t audioFrames,
                     std::string* error) {
    iovec v{const_cast<void*>(data), bytes};
    return write(&v, 1, videoFrames, audioFrames, error);
}

bool FileSink::write(const iovec* parts, int count, uint32_t videoFrames, uint32_t audioFrames,
                     std::string* error) {
    if (fd_ < 0) {
        if (error) *error = "not open";
        return false;
    }
    size_t bytes = 0;
    for (int i = 0; i < count; ++i) bytes += parts[i].iov_len;
    if (options_.splitBytes && fileBytes_ + bytes > options_.splitBytes && files_.back().videoFrames + files_.back().audioFrames) {
        if (files_.size() >= 101) {  // .MLV and .M00 .. .M99
            if (error) *error = "too many files (.M99 reached)";
            return false;
        }
        if (!FinishFile(error)) return false;
        if (!StartFile(uint16_t(files_.size()), error)) return false;
    }
    if (!WriteAll(fd_, parts, count, bytes)) {
        if (error) *error = Errno("can't write", paths_.back());
        return false;
    }
    fileBytes_ += bytes;
    files_.back().videoFrames += videoFrames;
    files_.back().audioFrames += audioFrames;
    WriteBehind();
    return true;
}

void FileSink::WriteBehind() {
#ifdef __linux__
    const uint64_t window = options_.writeBehind;
    if (!window || options_.direct || fileBytes_ - sentTo_ < window) return;
    // the window just written: to the storage, not waited for
    ::sync_file_range(fd_, off64_t(sentTo_), off64_t(fileBytes_ - sentTo_), SYNC_FILE_RANGE_WRITE);
    // the one before it: waited for (the storage's pace), then out of the page cache
    if (sentTo_ > waitedTo_) {
        ::sync_file_range(fd_, off64_t(waitedTo_), off64_t(sentTo_ - waitedTo_),
                          SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
        ::posix_fadvise(fd_, off_t(waitedTo_), off_t(sentTo_ - waitedTo_), POSIX_FADV_DONTNEED);
        waitedTo_ = sentTo_;
    }
    sentTo_ = fileBytes_;
#endif
}

bool FileSink::FinishFile(std::string* error) {
    // the space reserved past the data goes back (the size was kept by FALLOC_FL_KEEP_SIZE)
    if (::ftruncate(fd_, off_t(fileBytes_)) != 0) {
        if (error) *error = Errno("can't close", paths_.back());
        ::close(fd_);
        fd_ = -1;
        return false;
    }
    if (options_.open) {   // (its headers' counts written through it at the end)
        kept_.push_back(fd_);
        fd_ = -1;
        return true;
    }
    if (::close(fd_) != 0) {
        if (error) *error = Errno("can't close", paths_.back());
        fd_ = -1;
        return false;
    }
    fd_ = -1;
    return true;
}

bool FileSink::close(uint32_t fileFlags, std::string* error) {
    if (!open_) {
        if (error) *error = "not open";
        return false;
    }
    open_ = false;
    // (none open: a part's start or finish failed; the others finished all the same)
    bool ok = fd_ < 0 || FinishFile(error);
    // Every file's MLVI: its counts, the number of files (opened again: O_DIRECT would want an
    // aligned write of the header block)
    for (size_t i = 0; i < paths_.size(); ++i) {
        const int fd = options_.open ? (i < kept_.size() ? kept_[i] : -1) : ::open(paths_[i].c_str(), O_RDWR | O_CLOEXEC);
        mlv_file_hdr_t h;
        if (fd < 0 || ::pread(fd, &h, sizeof h, 0) != ssize_t(sizeof h)) {
            if (ok && error) *error = Errno("can't finish", paths_[i]);
            ok = false;
            if (fd >= 0) ::close(fd);
            continue;
        }
        Writer::finishFileHeader(reinterpret_cast<uint8_t*>(&h), uint16_t(paths_.size()), files_[i].videoFrames,
                                 files_[i].audioFrames, fileFlags);
        if (!PwriteAll(fd, &h, sizeof h, 0) || ::fsync(fd) != 0) {
            if (ok && error) *error = Errno("can't finish", paths_[i]);
            ok = false;
        }
        ::close(fd);
    }
    kept_.clear();   // (closed above)
    return ok;
}

}  // namespace mlvcam
