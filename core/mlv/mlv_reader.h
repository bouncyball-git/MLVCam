// Reads an MLV recording (NAME.MLV and its NAME.M00...) strictly: anything MLV-App or MLVRaw Lab
// would take as damage is an error (a block type they don't know, a block past a file's end,
// counts that don't match), so files mlvrec writes can be checked. Also gives its frames, sound and
// mlvrec's phone metadata.
//
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "mlv/mlv_blocks.h"
#include "mlv/mlv_phone.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace mlvrec {

class Reader {
public:
    struct Data {
        uint16_t file;
        uint64_t offset;  // of the frame data in its file
        uint32_t size;    // of the frame data (the block's, after frameSpace: padding included)
        uint32_t number;
        uint64_t timestamp;
    };
    struct BlockCount {
        std::string type;
        uint32_t count = 0;
    };

    ~Reader();
    // `mlvAppStrict`: blocks MLV-App doesn't know are errors; else mlvrec's own (PCAM, PFRM) are read
    bool open(const std::string& mlvPath, std::string* error, bool mlvAppStrict = true);

    const mlv_file_hdr_t& mlvi() const { return mlvi_; }
    const mlv_rawi_hdr_t& rawi() const { return rawi_; }
    const mlv_rawc_hdr_t& rawc() const { return rawc_; }
    const mlv_idnt_hdr_t& idnt() const { return idnt_; }
    const mlv_wavi_hdr_t& wavi() const { return wavi_; }
    bool hasRawi() const { return hasRawi_; }
    bool hasWavi() const { return hasWavi_; }
    std::string vers() const { return vers_; }

    const std::vector<Data>& frames() const { return frames_; }  // by frame number
    const std::vector<Data>& audio() const { return audio_; }
    size_t fileCount() const { return fds_.size(); }

    bool hasCamera() const { return hasCamera_; }
    const PhoneCamera& camera() const { return camera_; }
    // The PFRM of frame `number` (null: none)
    const PhoneFrame* frameMeta(uint32_t number) const;
    int metaDebgBlocks() const { return metaDebg_; }
    int metaNativeBlocks() const { return metaNative_; }

    const std::vector<BlockCount>& blockCounts() const { return counts_; }

    // A frame's values (width x height): uncompressed, LJ92 (liblj92 decodes it) or HTJ2K (through
    // the CURV block); others: false
    bool readFrame(size_t index, std::vector<uint16_t>& out, std::string* error) const;
    const std::vector<uint16_t>& curve() const { return curve_; }   // CURV's 4096 entries (none: empty)
    bool readData(const Data& d, std::vector<uint8_t>& out, std::string* error) const;

private:
    bool ScanFile(uint16_t fileNum, std::string* error);

    std::string path_;
    bool strict_ = true;
    std::vector<int> fds_;
    mlv_file_hdr_t mlvi_{};
    mlv_rawi_hdr_t rawi_{};
    mlv_rawc_hdr_t rawc_{};
    mlv_idnt_hdr_t idnt_{};
    mlv_wavi_hdr_t wavi_{};
    bool hasRawi_ = false, hasWavi_ = false, hasCamera_ = false;
    std::string vers_;
    std::vector<uint16_t> curve_;   // CURV: 4096 codes' values
    std::vector<Data> frames_, audio_;
    PhoneCamera camera_;
    std::map<uint32_t, PhoneFrame> meta_;
    PhoneFrame lastMeta_;  // (for the shading map a PFRM leaves out)
    int metaDebg_ = 0, metaNative_ = 0;
    std::vector<BlockCount> counts_;
};

}  // namespace mlvrec
