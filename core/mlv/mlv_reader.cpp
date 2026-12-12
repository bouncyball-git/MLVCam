// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "mlv/mlv_reader.h"

#include "lj92.h"
#include "lj92/lj92_decoder.h"
#include "mlv/mlv_file.h"
#include "mlv/mlv_writer.h"

#include <algorithm>
#include <iterator>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace mlvcam {
namespace {

// The blocks MLV-App's parser knows (src/mlv/video_mlv.c); anything else sends it searching
const char* const kMlvAppKnown[] = {"MLVI", "VIDF", "AUDF", "RAWI", "RAWC", "WAVI", "EXPO", "LENS", "ELNS", "RTCI",
                                    "IDNT", "INFO", "DISO", "MARK", "STYL", "ELVL", "WBAL", "DEBG", "VERS", "DARK",
                                    "NULL", "BKUP", "CURV" /* (linearise_lut: lossy LJ92's, MLV-App's HTJ2K's) */};

bool Known(const char* t) {
    for (const char* k : kMlvAppKnown) {
        if (std::memcmp(t, k, 4) == 0) return true;
    }
    return false;
}

bool ReadAt(int fd, void* dst, size_t n, uint64_t at) {
    uint8_t* p = static_cast<uint8_t*>(dst);
    while (n) {
        ssize_t r = ::pread(fd, p, n, off_t(at));
        if (r <= 0) return false;
        p += r;
        at += uint64_t(r);
        n -= size_t(r);
    }
    return true;
}

template <typename T>
bool ReadBlock(int fd, uint64_t at, uint32_t size, T* out) {
    if (size < sizeof(T)) return false;
    return ReadAt(fd, out, sizeof(T), at);
}

}  // namespace

Reader::~Reader() {
    for (int fd : fds_) ::close(fd);
}

bool Reader::open(const std::string& mlvPath, std::string* error, bool mlvAppStrict) {
    return open(mlvPath, [](const std::string& p) { return ::open(p.c_str(), O_RDONLY | O_CLOEXEC); }, error, mlvAppStrict);
}

bool Reader::open(const std::string& mlvPath, const std::function<int(const std::string&)>& openFile, std::string* error,
                  bool mlvAppStrict) {
    path_ = mlvPath;
    strict_ = mlvAppStrict;
    for (uint16_t n = 0; n <= 100; ++n) {
        const std::string p = FileSink::chunkPath(mlvPath, n);
        const int fd = openFile(p);
        if (fd < 0) {
            if (n == 0) {
                if (error) *error = "can't open " + p;
                return false;
            }
            break;
        }
        fds_.push_back(fd);
    }
    for (uint16_t n = 0; n < fds_.size(); ++n) {
        if (!ScanFile(n, error)) return false;
    }
    if (!hasRawi_) {
        if (error) *error = "no RAWI block";
        return false;
    }
    // (a damaged RAWI: no frame of that size or depth to make)
    if (rawi_.xRes < 2 || rawi_.yRes < 2 || rawi_.xRes > 16384 || rawi_.yRes > 16384 || rawi_.raw_info.bits_per_pixel < 1 ||
        rawi_.raw_info.bits_per_pixel > 16) {
        if (error) *error = "RAWI: " + std::to_string(rawi_.xRes) + " x " + std::to_string(rawi_.yRes) + ", " +
                            std::to_string(rawi_.raw_info.bits_per_pixel) + " bits: not a frame read here";
        return false;
    }
    std::sort(frames_.begin(), frames_.end(), [](const Data& a, const Data& b) { return a.number < b.number; });
    for (size_t i = 0; i < frames_.size(); ++i) {
        if (frames_[i].number != frames_[0].number + i) {
            if (error) *error = "frame numbers not consecutive at " + std::to_string(frames_[i].number);
            return false;
        }
    }
    if (mlvi_.videoClass & MLV_VIDEO_CLASS_FLAG_JPEG2000) {
        if (error) *error = "HTJ2K frames (MLV-App's): not read by MLVCam";
        return false;
    }
    const bool lj92 = mlvi_.videoClass & MLV_VIDEO_CLASS_FLAG_LJ92;
    const size_t pixels = size_t(rawi_.xRes) * rawi_.yRes;
    const size_t need = packedBytes(pixels, rawi_.raw_info.bits_per_pixel);
    // MLV-App reads an LJ92 frame into width x height x bits_per_pixel / 8 + 4 bytes
    const size_t mlvAppBuffer = pixels * size_t(rawi_.raw_info.bits_per_pixel) / 8 + 4;
    for (const Data& d : frames_) {
        if (!lj92 && d.size < need) {
            if (error) *error = "frame " + std::to_string(d.number) + " is shorter than an uncompressed frame";
            return false;
        }
        if (lj92 && d.size > mlvAppBuffer) {
            if (error) *error = "compressed frame " + std::to_string(d.number) + " larger than MLV-App's buffer for it";
            return false;
        }
    }
    return true;
}

bool Reader::ScanFile(uint16_t fileNum, std::string* error) {
    const int fd = fds_[fileNum];
    const std::string name = FileSink::chunkPath(path_, fileNum);
    struct stat st;
    if (::fstat(fd, &st) != 0) {
        if (error) *error = "can't stat " + name;
        return false;
    }
    const uint64_t fileSize = uint64_t(st.st_size);
    uint64_t at = 0;
    uint32_t video = 0, audio = 0;
    mlv_file_hdr_t mlvi{};
    while (at < fileSize) {
        mlv_hdr_t h;
        auto fail = [&](const std::string& what) {
            if (error) *error = name + " at " + std::to_string(at) + ": " + what;
            return false;
        };
        if (fileSize - at < sizeof h || !ReadAt(fd, &h, sizeof h, at)) return fail("a block cut short");
        const char* type = reinterpret_cast<const char*>(h.blockType);
        const std::string t(type, 4);
        if (h.blockSize < sizeof h) return fail("block '" + t + "' of " + std::to_string(h.blockSize) + " bytes");
        if (at + h.blockSize > fileSize) return fail("block '" + t + "' runs past the file's end");
        if (at == 0 && t != "MLVI") return fail("the file doesn't start with MLVI");
        if (!Known(type) && (strict_ || (t != "PCAM" && t != "PFRM"))) {
            // (an MLV v2.1's own, by this file's MLVI, read first: said so)
            const bool v21 = (t == "PCAM" || t == "PFRM") &&
                             std::memcmp(mlvi.versionString, MLV_VERSION_STRING_PHONE, sizeof MLV_VERSION_STRING_PHONE) == 0;
            return fail("block '" + t + "'" + (v21 ? " (MLV v2.1)" : "") + " unknown to MLV-App");
        }
        auto c = std::find_if(counts_.begin(), counts_.end(), [&](const BlockCount& b) { return b.type == t; });
        if (c == counts_.end()) counts_.push_back({t, 1});
        else ++c->count;

        if (t == "MLVI") {
            if (at != 0) return fail("a second MLVI");
            if (!ReadBlock(fd, at, h.blockSize, &mlvi)) return fail("MLVI too short");
            if (fileNum == 0) mlvi_ = mlvi;
            else if (mlvi.fileGuid != mlvi_.fileGuid) return fail("another recording's GUID");
            if (mlvi.fileNum != fileNum) return fail("MLVI's fileNum " + std::to_string(mlvi.fileNum));
        } else if (t == "RAWI") {
            if (!ReadBlock(fd, at, h.blockSize, &rawi_)) return fail("RAWI too short");
            hasRawi_ = true;
        } else if (t == "RAWC") {
            mlv_rawc_hdr_t rawc;   // (checked only: nothing read from it)
            if (!ReadBlock(fd, at, h.blockSize, &rawc)) return fail("RAWC too short");
        } else if (t == "IDNT") {
            if (!ReadBlock(fd, at, h.blockSize, &idnt_)) return fail("IDNT too short");
        } else if (t == "CURV") {
            // (as MLV-App: the first one, its entries, codes past them 0)
            const size_t n = std::min<size_t>((h.blockSize - sizeof h) / 2, 65536);
            if (curve_.empty() && n) {
                curve_.assign(65536, 0);
                if (!ReadAt(fd, curve_.data(), n * 2, at + sizeof h)) return fail("CURV unreadable");
                curveEntries_ = n;
            }
        } else if (t == "ELVL") {
            if (!hasElvl_) {
                if (!ReadBlock(fd, at, h.blockSize, &elvl_)) return fail("ELVL too short");
                hasElvl_ = true;
            }
        } else if (t == "WAVI") {
            if (!ReadBlock(fd, at, h.blockSize, &wavi_)) return fail("WAVI too short");
            hasWavi_ = true;
        } else if (t == "VERS") {
            mlv_vers_hdr_t v;
            if (!ReadBlock(fd, at, h.blockSize, &v) || v.length > h.blockSize - sizeof v) return fail("VERS damaged");
            std::string s(v.length, '\0');
            if (!ReadAt(fd, s.data(), v.length, at + sizeof v)) return fail("VERS unreadable");
            vers_ = s;
        } else if (t == "VIDF" || t == "AUDF") {
            const bool vidf = t == "VIDF";
            const size_t hs = vidf ? sizeof(mlv_vidf_hdr_t) : sizeof(mlv_audf_hdr_t);
            if (h.blockSize < hs) return fail(t + " too short");
            uint8_t raw[sizeof(mlv_vidf_hdr_t)];
            if (!ReadAt(fd, raw, hs, at)) return fail(t + " unreadable");
            Data d{};
            d.file = fileNum;
            d.timestamp = h.timestamp;
            uint32_t space;
            if (vidf) {
                mlv_vidf_hdr_t v;
                std::memcpy(&v, raw, sizeof v);
                d.number = v.frameNumber;
                space = v.frameSpace;
            } else {
                mlv_audf_hdr_t a;
                std::memcpy(&a, raw, sizeof a);
                d.number = a.frameNumber;
                space = a.frameSpace;
            }
            if (space > h.blockSize - hs) return fail(t + "'s frameSpace past its end");
            d.offset = at + hs + space;
            d.size = uint32_t(h.blockSize - hs - space);
            (vidf ? frames_ : audio_).push_back(d);
            (vidf ? video : audio) += 1;
        } else if (t == "DEBG" || (t == "PCAM" || t == "PFRM")) {
            std::vector<uint8_t> b(h.blockSize);
            if (!ReadAt(fd, b.data(), b.size(), at)) return fail(t + " unreadable");
            RecordView r;
            if (recordInBlock(b.data(), b.size(), &r)) {
                (t == "DEBG" ? metaDebg_ : metaNative_) += 1;
                if (std::memcmp(r.tag, "PCAM", 4) == 0) {
                    if (r.version >= 1) {
                        if (!decodeBody(r.body, r.bodySize, &camera_)) return fail("PCAM damaged");
                        hasCamera_ = true;
                    }
                } else if (r.version >= 1) {
                    PhoneFrame f;
                    if (!decodeBody(r.body, r.bodySize, &f)) return fail("PFRM damaged");
                    if (f.flags & PhoneFrame::kShadingSameAsPrevious) {
                        f.mapWidth = lastMeta_.mapWidth;
                        f.mapHeight = lastMeta_.mapHeight;
                        f.shading = lastMeta_.shading;
                    }
                    lastMeta_ = f;
                    meta_[f.frameNumber] = std::move(f);
                }
            }
        }
        at += h.blockSize;
    }
    if (mlvi.videoFrameCount != video || mlvi.audioFrameCount != audio) {
        if (error)
            *error = name + ": MLVI counts " + std::to_string(mlvi.videoFrameCount) + " video, " +
                     std::to_string(mlvi.audioFrameCount) + " audio; the file has " + std::to_string(video) + ", " +
                     std::to_string(audio);
        return false;
    }
    if (mlvi.fileCount != 0 && mlvi.fileCount != fds_.size()) {
        if (error) *error = name + ": MLVI says " + std::to_string(mlvi.fileCount) + " files";
        return false;
    }
    return true;
}

const PhoneFrame* Reader::frameMeta(uint32_t number) const {
    auto it = meta_.find(number);
    return it == meta_.end() ? nullptr : &it->second;
}

const PhoneFrame* Reader::frameMetaNearest(uint32_t number) const {
    if (meta_.empty()) return nullptr;
    auto it = meta_.upper_bound(number);   // (the first after it)
    if (it != meta_.begin()) return &std::prev(it)->second;
    return &it->second;
}

bool Reader::readData(const Data& d, std::vector<uint8_t>& out, std::string* error) const {
    out.resize(d.size);
    if (!ReadAt(fds_[d.file], out.data(), d.size, d.offset)) {
        if (error) *error = "can't read frame " + std::to_string(d.number);
        return false;
    }
    return true;
}

bool Reader::readFrame(size_t index, std::vector<uint16_t>& out, std::string* error) const {
    const bool lj92 = mlvi_.videoClass & MLV_VIDEO_CLASS_FLAG_LJ92;
    if (mlvi_.videoClass & ~(MLV_VIDEO_CLASS_RAW | MLV_VIDEO_CLASS_FLAG_LJ92)) {
        if (error) *error = "frames compressed in a way not read here";
        return false;
    }
    std::vector<uint8_t> data;
    if (!readData(frames_.at(index), data, error)) return false;
    const size_t n = size_t(rawi_.xRes) * rawi_.yRes;
    out.resize(n);
    // through the CURV block, if there is one (as MLV-App and MLVRaw Lab: lossy LJ92)
    auto linearise = [&] {
        if (!curve_.empty())
            for (auto& v : out) v = curve_[v];
    };
    if (lj92) {
        // ours where it handles the stream (the same values, faster), else liblj92's
        if (mlvcam::lj92::decode(data.data(), data.size(), out.data(), n)) {
            linearise();
            return true;
        }
        ::lj92 dec = nullptr;
        int w = 0, h = 0, bits = 0, comps = 0;
        bool ok = lj92_open(&dec, data.data(), int(data.size()), &w, &h, &bits, &comps) == LJ92_ERROR_NONE;
        if (ok) {
            ok = size_t(w) * h * comps == n && lj92_decode(dec, out.data(), int(n), 0, nullptr, 0) == LJ92_ERROR_NONE;
            lj92_close(dec);
        }
        if (!ok && error) *error = "LJ92 frame " + std::to_string(frames_[index].number) + " doesn't decode";
        if (ok) linearise();
        return ok;
    }
    unpackBits(data.data(), n, rawi_.raw_info.bits_per_pixel, out.data());
    linearise();
    return true;
}

}  // namespace mlvcam
