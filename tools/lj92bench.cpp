// lj92bench [--size WxH] [--bits N] [--frames N] [--threads N] [--raw FILE] [--seconds S] [--htj2k]
// Times the LJ92 encoder (both layouts, one pass and two), bit packing and MLV-App's HTJ2K frames
// (each quality; --htj2k: only those) on photo-like frames
// (tools/bayer_synth.h) or a raw dump (--raw: W x H 16-bit little-endian values, row by row): one
// thread, then N threads each encoding their own frames, as the recorder will. Checks every
// layout's first frame with liblj92's decoder. Built for the desktop and for Android (adb shell).
//
// SPDX-License-Identifier: GPL-2.0-or-later
#include "bayer_synth.h"
#include "lj92.h"
#include "htj2k/htj2k.h"
#include "lj92/lj92_encoder.h"
#include "rec/bayer.h"
#include "mlv/mlv_writer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace mlvcam;
using Clock = std::chrono::steady_clock;

static double Since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

static bool Verify(const uint8_t* data, size_t n, const std::vector<uint16_t>& want) {
    std::vector<uint8_t> copy(data, data + n);
    ::lj92 dec = nullptr;
    int w, h, b, c;
    if (lj92_open(&dec, copy.data(), int(n), &w, &h, &b, &c) != LJ92_ERROR_NONE) return false;
    std::vector<uint16_t> out(size_t(w) * h * c);
    const bool ok = out.size() == want.size() && lj92_decode(dec, out.data(), int(out.size()), 0, nullptr, 0) == 0;
    lj92_close(dec);
    return ok && out == want;
}

int main(int argc, char** argv) {
    BayerSynth p;
    int frames = 4, threads = int(std::thread::hardware_concurrency());
    double seconds = 2;
    std::string raw;
    bool onlyHtj2k = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--size" && more) std::sscanf(argv[++i], "%dx%d", &p.width, &p.height);
        else if (a == "--bits" && more) p.bits = std::atoi(argv[++i]);
        else if (a == "--frames" && more) frames = std::atoi(argv[++i]);
        else if (a == "--threads" && more) threads = std::atoi(argv[++i]);
        else if (a == "--seconds" && more) seconds = std::atof(argv[++i]);
        else if (a == "--raw" && more) raw = argv[++i];
        else if (a == "--htj2k") onlyHtj2k = true;
        else {
            std::fprintf(stderr, "usage: %s [--size WxH] [--bits N] [--frames N] [--threads N] [--raw FILE] [--seconds S]\n", argv[0]);
            return 2;
        }
    }
    p.black = 64 << (p.bits > 10 ? p.bits - 10 : 0);
    std::vector<std::vector<uint16_t>> input;
    if (!raw.empty()) {
        FILE* f = std::fopen(raw.c_str(), "rb");
        std::vector<uint16_t> v(size_t(p.width) * p.height);
        if (!f || std::fread(v.data(), 2, v.size(), f) != v.size()) {
            std::fprintf(stderr, "can't read %d x %d values from %s\n", p.width, p.height, raw.c_str());
            return 1;
        }
        std::fclose(f);
        input.push_back(std::move(v));
    } else {
        const auto t = Clock::now();
        for (int f = 0; f < frames; ++f) input.push_back(makeBayer(p, f));
        std::printf("made %d photo-like frames in %.1f s\n", frames, Since(t));
    }
    const size_t pixels = size_t(p.width) * p.height;
    const double mp = pixels / 1e6;
    std::printf("%d x %d (%.1f MP), %d bits; %u hardware threads\n\n", p.width, p.height, mp, p.bits,
                std::thread::hardware_concurrency());

    // MLV-App's HTJ2K frames: each quality's time, size and error (the values back through the
    // curve, against the frame's), one thread and N
    if (htj2k::available()) {
        const htj2k::Curve curve = htj2k::makeCurve(p.black, (1 << p.bits) - 1, p.bits);
        std::printf("%-16s %9s %10s %9s %9s | %9s %8s\n", "HTJ2K", "ms/frame", "MP/s", "bits/px", "max err", "fps", "x");
        const size_t cap = pixels * 2 + 4096;
        for (htj2k::Quality q : {htj2k::Quality::Low, htj2k::Quality::Medium, htj2k::Quality::High, htj2k::Quality::VeryHigh}) {
            htj2k::Encoder enc;
            std::vector<uint8_t> out(cap);
            std::string err;
            const size_t first = enc.encode(input[0].data(), size_t(p.width), p.width, p.height, curve, htj2k::step(q), out.data(), cap, &err);
            std::vector<uint16_t> codes;
            if (!first || !htj2k::decode(out.data(), first, p.width, p.height, codes, &err)) {
                std::printf("%-16s FAILED: %s\n", htj2k::name(q), err.c_str());
                return 1;
            }
            int maxErr = 0;
            for (size_t i = 0; i < pixels; ++i)
                maxErr = std::max(maxErr, std::abs(int(curve.decode[codes[i]]) - int(std::min<uint16_t>(input[0][i], uint16_t((1 << p.bits) - 1)))));
            size_t bytes = 0;
            int n = 0;
            const auto t = Clock::now();
            do {
                bytes += enc.encode(input[(n + 1) % input.size()].data(), size_t(p.width), p.width, p.height, curve, htj2k::step(q),
                                    out.data(), cap);
                ++n;
            } while (Since(t) < seconds);
            const double s = Since(t) / n;
            std::atomic<long> done{0};
            std::atomic<bool> stop{false};
            std::vector<std::thread> pool;
            const auto t2 = Clock::now();
            for (int k = 0; k < threads; ++k) {
                pool.emplace_back([&, k] {
                    htj2k::Encoder e;
                    std::vector<uint8_t> o(cap);
                    for (int f = k; !stop.load(std::memory_order_relaxed); f += threads) {
                        e.encode(input[size_t(f) % input.size()].data(), size_t(p.width), p.width, p.height, curve, htj2k::step(q), o.data(), cap);
                        done.fetch_add(1, std::memory_order_relaxed);
                    }
                });
            }
            while (Since(t2) < seconds) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            stop = true;
            for (auto& th : pool) th.join();
            const double fps = done.load() / Since(t2);
            std::printf("%-16s %9.2f %10.1f %9.2f %9d | %9.1f %8.2f  (%d threads)\n", htj2k::name(q), s * 1e3, mp / s,
                        8.0 * bytes / n / pixels, maxErr, fps, fps * s, threads);
        }
        std::printf("\n");
    }
    if (onlyHtj2k) return 0;

    // Bit packing (the uncompressed MLV frames)
    {
        std::vector<uint8_t> out(packedBytes(pixels, p.bits));
        int n = 0;
        const auto t = Clock::now();
        do {
            packBits(input[n % input.size()].data(), pixels, p.bits, out.data());
            ++n;
        } while (Since(t) < seconds / 2);
        const double s = Since(t) / n;
        std::printf("packBits %2d bits        1 thread : %6.2f ms/frame  %6.1f MP/s\n", p.bits, s * 1e3, mp / s);
    }
    // The recorder's staging copy on the camera's thread: clipped, or binned 2x2
    {
        std::vector<uint16_t> out(pixels);
        const uint16_t top = uint16_t((1u << p.bits) - 1);
        for (int bin : {1, 2}) {
            int n = 0;
            const auto t = Clock::now();
            do {
                const uint16_t* in = input[n % input.size()].data();
                if (bin == 1) copyClipped(in, size_t(p.width), p.width, p.height, top, out.data());
                else binBayer2x2(in, size_t(p.width), p.width / 4 * 2, p.height / 4 * 2, uint16_t(top * 4 + 3), out.data());
                ++n;
            } while (Since(t) < seconds / 4);
            const double s = Since(t) / n;
            std::printf("%-22s 1 thread : %6.2f ms/frame  %6.1f MP/s in\n", bin == 1 ? "staging copy" : "staging bin 2x2", s * 1e3, mp / s);
        }
        std::printf("\n");
    }

    std::printf("%-16s %9s %10s %9s | %9s %8s\n", "LJ92", "ms/frame", "MP/s", "bits/px", "fps", "x");
    struct Mode {
        const char* name;
        mlvcam::lj92::Layout layout;
        bool reuse;
    } modes[] = {{"mlvapp 2-pass", mlvcam::lj92::Layout::MlvApp, false},
                 {"mlvapp 1-pass", mlvcam::lj92::Layout::MlvApp, true},
                 {"camera 2-pass", mlvcam::lj92::Layout::Camera, false},
                 {"camera 1-pass", mlvcam::lj92::Layout::Camera, true}};
    const size_t cap = mlvcam::lj92::Encoder::worstCase(pixels);
    for (const Mode& m : modes) {
        mlvcam::lj92::Encoder::Options opt{m.layout, m.reuse};
        // one thread
        mlvcam::lj92::Encoder enc(opt);
        std::vector<uint8_t> out(cap);
        size_t bytes = 0;
        int n = 0;
        auto image = [&](int k) {
            return mlvcam::lj92::Image{input[k % input.size()].data(), p.width, p.height, size_t(p.width), p.bits};
        };
        const size_t first = enc.encode(image(0), out.data(), cap);  // (1-pass: the table's frame)
        if (!first || !Verify(out.data(), first, input[0])) {
            std::printf("%-16s FAILED to round-trip\n", m.name);
            return 1;
        }
        const auto t = Clock::now();
        do {
            bytes += enc.encode(image(n + 1), out.data(), cap);
            ++n;
        } while (Since(t) < seconds);
        const double s = Since(t) / n;

        // N threads, each with its encoder and its frames
        std::atomic<long> done{0};
        std::atomic<bool> stop{false};
        std::vector<std::thread> pool;
        const auto t2 = Clock::now();
        for (int k = 0; k < threads; ++k) {
            pool.emplace_back([&, k] {
                mlvcam::lj92::Encoder e(opt);
                std::vector<uint8_t> o(cap);
                for (int f = k; !stop.load(std::memory_order_relaxed); f += threads) {
                    e.encode(image(f), o.data(), cap);
                    done.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }
        while (Since(t2) < seconds) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        stop = true;
        for (auto& th : pool) th.join();
        const double fps = done.load() / Since(t2);
        std::printf("%-16s %9.2f %10.1f %9.2f | %9.1f %8.2f  (%d threads)\n", m.name, s * 1e3, mp / s,
                    8.0 * bytes / n / pixels, fps, fps * s, threads);
    }

    // liblj92's own encoder (the MLV-App layout, two passes), for comparison
    {
        int n = 0;
        size_t bytes = 0;
        const auto t = Clock::now();
        do {
            uint8_t* enc = nullptr;
            int len = 0;
            lj92_encode(input[n % input.size()].data(), p.width * 2, p.height / 2, p.bits, int(pixels), 0, nullptr, 0,
                        &enc, &len);
            bytes += size_t(len);
            std::free(enc);
            ++n;
        } while (Since(t) < seconds);
        const double s = Since(t) / n;
        std::printf("%-16s %9.2f %10.1f %9.2f |\n", "liblj92 (ref)", s * 1e3, mp / s, 8.0 * bytes / n / pixels);
    }
    return 0;
}
