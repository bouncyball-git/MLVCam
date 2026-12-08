// stagebench [--size WxH] [--bits N] [--exposure E] [--cpus LIST] [--seconds S] [--threads-only] [--stages-only] [--only TEXT]
// Times each stage a frame goes through, recording and playing back, with the app's own code, on
// one core of each kind (pinned: a phone's little, middle and big cores differ by 2-4x), on
// photo-like frames (tools/bayer_synth.h):
//
//   recording  the staging copy (clipped), 2x2 binning, bit packing, LJ92 (the app's layout: two
//              components, one pass), HTJ2K (our part alone: the curve into OpenJPH's lines; and
//              whole), the encoded frame's copy into the write ring
//   playback   LJ92 and HTJ2K decoding, unpacking, the half-size picture (play/render)
//
// then the frames a second LJ92 and HTJ2K keep up with on each group of cores (one thread a core)
// and as the recorder runs them (6 threads, where the system puts them). Built for the desktop and
// for Android (tools/android-bench.sh --stagebench).
//
// SPDX-License-Identifier: GPL-2.0-or-later
#include "bayer_synth.h"
#include "lj92.h"
#include "htj2k/htj2k.h"
#include "lj92/lj92_curve.h"
#include "lj92/lj92_decoder.h"
#include "lj92/lj92_encoder.h"
#include "mlv/mlv_writer.h"
#include "play/render.h"
#include "rec/bayer.h"

#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace mlvcam;
using Clock = std::chrono::steady_clock;

namespace {

double Since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

bool Pin(const std::vector<int>& cpus) {
    if (cpus.empty()) return true;
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int c : cpus) CPU_SET(c, &set);
    return sched_setaffinity(0, sizeof set, &set) == 0;   // (this thread)
}

int KHz(int cpu, const char* what) {   // cpuinfo_max_freq: the core's top; scaling_max_freq: its cap now (heat)
    std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpufreq/" + what);
    int k = 0;
    f >> k;
    return k;
}
int MaxKHz(int cpu) { return KHz(cpu, "cpuinfo_max_freq"); }

// The cores by kind (their top clock): {kHz, cpus}, slowest first
std::vector<std::pair<int, std::vector<int>>> CoreKinds() {
    std::map<int, std::vector<int>> by;
    const int n = int(std::thread::hardware_concurrency());
    for (int c = 0; c < n; ++c) by[MaxKHz(c)].push_back(c);
    return {by.begin(), by.end()};
}

// Median seconds of `fn` over repeats (at least 3, about `seconds` in all), after a warm-up
double Time(const std::function<void()>& fn, double seconds) {
    fn();
    std::vector<double> t;
    const auto start = Clock::now();
    while (t.size() < 3 || (Since(start) < seconds && t.size() < 200)) {
        const auto a = Clock::now();
        fn();
        t.push_back(Since(a));
    }
    std::sort(t.begin(), t.end());
    return t[t.size() / 2];
}

// Frames a second `threads` threads keep up with, each `work`ing its own frames for `seconds`;
// pinned to `cpus` (one a thread, in turn) or not (empty)
double Throughput(int threads, const std::vector<int>& cpus, double seconds, const std::function<std::function<void()>()>& make) {
    std::atomic<int> done{0};
    std::atomic<bool> stop{false};
    std::vector<std::thread> ts;
    for (int i = 0; i < threads; ++i)
        ts.emplace_back([&, i] {
            if (!cpus.empty()) Pin({cpus[size_t(i) % cpus.size()]});
            auto work = make();
            work();   // (warm)
            while (!stop) {
                work();
                ++done;
            }
        });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const int d0 = done;
    const auto t0 = Clock::now();
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    const double fps = (done - d0) / Since(t0);
    stop = true;
    for (auto& t : ts) t.join();
    return fps;
}

// A plain look: white balance, a matrix, a lens shading map, turned 90 degrees (as the app's)
play::Look PlainLook(int width, int height, int bits) {
    play::Look l;
    const float white = float((1 << bits) - 1);
    const float wb[4] = {1.9f, 1.f, 1.f, 1.5f};
    for (int i = 0; i < 4; ++i) l.black[i] = 64, l.scale[i] = wb[i] / (white - 64);
    const float m[9] = {1.6f, -0.4f, -0.2f, -0.3f, 1.5f, -0.2f, 0.f, -0.5f, 1.5f};
    std::copy_n(m, 9, l.matrix);
    l.mapWidth = 17, l.mapHeight = 13;
    l.shading.assign(size_t(l.mapWidth) * l.mapHeight * 4, 1.2f);
    l.mapX0 = 0, l.mapDx = double(l.mapWidth - 1) / (width / 2), l.mapY0 = 0, l.mapDy = double(l.mapHeight - 1) / (height / 2);
    l.rotation = 90;
    return l;
}

}  // namespace

int main(int argc, char** argv) {
    BayerSynth p;
    p.width = 4080, p.height = 3072;
    double seconds = 1;
    std::vector<int> only;
    bool stages = true, threads = true;
    std::string onlyStage;   // the stages whose names have it (a profile of one: simpleperf)
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--size" && more) std::sscanf(argv[++i], "%dx%d", &p.width, &p.height);
        else if (a == "--bits" && more) p.bits = std::atoi(argv[++i]);
        else if (a == "--exposure" && more) p.exposure = std::atof(argv[++i]);   // (lower: darker, fewer bits)
        else if (a == "--seconds" && more) seconds = std::atof(argv[++i]);
        else if (a == "--cpus" && more) {
            for (const char* s = argv[++i]; *s;) {
                only.push_back(std::atoi(s));
                while (*s && *s != ',') ++s;
                if (*s) ++s;
            }
        } else if (a == "--threads-only") stages = false;
        else if (a == "--stages-only") threads = false;
        else if (a == "--only" && more) onlyStage = argv[++i], threads = false;
        else {
            std::fprintf(stderr, "usage: %s [--size WxH] [--bits N] [--exposure E] [--cpus LIST] [--seconds S] [--threads-only] [--stages-only] [--only TEXT]\n", argv[0]);
            return 2;
        }
    }
    const int w = p.width, h = p.height, bits = p.bits;
    const size_t n = size_t(w) * h;
    const double mp = n / 1e6;
    const uint16_t top = uint16_t((1u << bits) - 1);
    auto kinds = CoreKinds();
    std::vector<int> cpus;   // one of each kind
    if (!only.empty()) cpus = only;
    else for (auto& k : kinds) cpus.push_back(k.second.front());

    std::printf("%d x %d (%.1f MP), %d bits; cores:", w, h, mp, bits);
    for (auto& k : kinds) {
        const int cap = KHz(k.second.front(), "scaling_max_freq");
        std::printf(" %zu x %.2f GHz (cpu %d-%d", k.second.size(), k.first / 1e6, k.second.front(), k.second.back());
        if (cap > 0 && cap < k.first) std::printf(", capped at %.2f now", cap / 1e6);
        std::printf(")");
    }
    std::printf("\n");

    // the frame: RGGB within the bit depth, in a camera buffer a little wider (its row stride)
    const std::vector<uint16_t> frame = makeBayer(p);
    const size_t stride = size_t(w) + 64;
    std::vector<uint16_t> camera(stride * h);
    for (int y = 0; y < h; ++y) std::memcpy(&camera[size_t(y) * stride], &frame[size_t(y) * w], size_t(w) * 2);

    // encoded once, for the decoders
    std::vector<uint8_t> lj(mlvcam::lj92::Encoder::worstCase(n));
    mlvcam::lj92::Encoder lje(mlvcam::lj92::Encoder::Options{mlvcam::lj92::Layout::Camera, true});
    const mlvcam::lj92::Image im{frame.data(), w, h, size_t(w), bits};
    lj.resize(lje.encode(im, lj.data(), lj.size()));
    std::vector<uint8_t> packed(packedBytes(n, bits));
    packBits(frame.data(), n, bits, packed.data());
    const htj2k::Curve curve = htj2k::makeCurve(64, top, bits);
    std::vector<uint8_t> hj(n * 4);
    htj2k::Encoder hje;
    std::string err;
    if (htj2k::available()) hj.resize(hje.encode(frame.data(), size_t(w), w, h, curve, htj2k::step(htj2k::Quality::Medium), hj.data(), hj.size(), &err));
    std::printf("encoded: LJ92 %.2f bits/px, HTJ2K medium %.2f bits/px\n\n", lj.size() * 8.0 / n, hj.size() * 8.0 / n);

    if (stages) {
        struct Stage {
            const char* name;
            double mbPerFrame;   // bytes moved (read + written) a frame, for the rate
            std::function<void()> fn;
        };
        std::vector<uint16_t> out(n), small(n / 4);
        std::vector<uint8_t> bytes(n * 4), ring(lj.size());
        std::vector<int32_t> line(size_t(w) / 2);
        std::vector<uint32_t> picture(n / 4);
        const play::Look look = PlainLook(w, h, bits);
        int pw = 0, ph = 0;
        play::pictureSize(look, w, h, &pw, &ph);
        mlvcam::lj92::Encoder enc(mlvcam::lj92::Encoder::Options{mlvcam::lj92::Layout::Camera, true});
        mlvcam::lj92::Encoder encScalar(
            mlvcam::lj92::Encoder::Options{mlvcam::lj92::Layout::Camera, true, mlvcam::lj92::Encoder::Options::Coder::Scalar});
        htj2k::Encoder henc;
        // lossy LJ92 ("small": steps of the noise; the synthetic frames' noise)
        const double noise[8] = {p.noiseS, p.noiseO, p.noiseS, p.noiseO, p.noiseS, p.noiseO, p.noiseS, p.noiseO};
        const mlvcam::lj92::Curve lossyCurve = mlvcam::lj92::noiseCurve(p.black, (1 << bits) - 1, bits, noise, 1.0);
        mlvcam::lj92::Image imSmall = im;
        imSmall.curve = lossyCurve.encode.data();
        imSmall.curveBits = lossyCurve.bits;
        mlvcam::lj92::Encoder encSmall(mlvcam::lj92::Encoder::Options{mlvcam::lj92::Layout::Camera, true});
        const double fb = n * 2 / 1e6;   // a frame's values, MB
        std::vector<Stage> list = {
            {"memcpy (a frame)", 2 * fb, [&] { std::memcpy(out.data(), frame.data(), n * 2); }},
            {"rec: staging copy", 2 * fb, [&] { copyClipped(camera.data(), stride, w, h, top, out.data()); }},
            {"rec: bin 2x2", fb * 1.25, [&] { binBayer2x2(camera.data(), stride, w / 2, h / 2, top, small.data()); }},
            {"rec: pack bits", fb * (1 + bits / 16.0), [&] { packBits(frame.data(), n, bits, bytes.data()); }},
            {"rec: LJ92 (the app's coder)", fb, [&] { enc.encode(im, bytes.data(), bytes.size()); }},
            {"rec: LJ92 scalar coder", fb, [&] { encScalar.encode(im, bytes.data(), bytes.size()); }},
            {"rec: LJ92 small (lossy)", fb, [&] { encSmall.encode(imSmall, bytes.data(), bytes.size()); }},
            {"rec: HTJ2K curve", fb * 3, [&] {   // (as htj2k.cpp gives OpenJPH its lines)
                 for (int c = 0; c < 4; ++c)
                     for (int y = 0; y < h / 2; ++y) {
                         const uint16_t* src = frame.data() + size_t(y * 2 + c / 2) * w + c % 2;
                         for (int x = 0; x < w / 2; ++x) line[size_t(x)] = curve.encode[src[x * 2]];
                         if (line[0] == 12345) std::abort();   // (kept)
                     }
             }},
            {"rec: HTJ2K medium", fb, [&] { henc.encode(frame.data(), size_t(w), w, h, curve, htj2k::step(htj2k::Quality::Medium), bytes.data(), bytes.size()); }},
            {"rec: ring copy (LJ92)", 2 * lj.size() / 1e6, [&] { std::memcpy(ring.data(), lj.data(), lj.size()); }},
            {"play: LJ92 decode (ours)", fb, [&] {
                 if (!mlvcam::lj92::decode(lj.data(), lj.size(), out.data(), n)) std::abort();
             }},
            {"play: LJ92 decode", fb, [&] {
                 ::lj92 d = nullptr;
                 int dw, dh, db, dc;
                 lj92_open(&d, lj.data(), int(lj.size()), &dw, &dh, &db, &dc);
                 lj92_decode(d, out.data(), int(n), 0, nullptr, 0);
                 lj92_close(d);
             }},
            {"play: HTJ2K decode", fb, [&] { htj2k::decode(hj.data(), hj.size(), w, h, out, nullptr); }},
            {"play: unpack bits", fb * (1 + bits / 16.0), [&] { unpackBits(packed.data(), n, bits, out.data()); }},
            {"play: picture (half)", fb * 1.5, [&] { play::renderHalf(frame.data(), w, h, look, picture.data(), pw); }},
        };
        if (!onlyStage.empty())
            list.erase(std::remove_if(list.begin(), list.end(), [&](const Stage& s) { return !std::strstr(s.name, onlyStage.c_str()); }), list.end());
        if (!htj2k::available()) list.erase(std::remove_if(list.begin(), list.end(), [](const Stage& s) { return std::strstr(s.name, "HTJ2K"); }), list.end());
        std::printf("%-24s", "ms a frame (GHz), cpu:");
        for (int c : cpus) std::printf(" %13d", c);
        std::printf("   (GB/s moved on the fastest)\n");
        for (auto& s : list) {
            std::printf("%-24s", s.name);
            double best = 1e9;
            for (int c : cpus) {
                double t = -1;
                std::atomic<bool> running{true};
                double khz = 0;
                int samples = 0;
                // the core's clock as it runs (the governor's, the heat's: it varies)
                std::thread clock([&] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    while (running) {
                        khz += KHz(c, "scaling_cur_freq"), ++samples;
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    }
                });
                std::thread th([&] {
                    if (Pin({c})) t = Time(s.fn, seconds);
                });
                th.join();
                running = false;
                clock.join();
                if (t < 0) std::printf(" %13s", "-");
                else std::printf(" %7.2f (%3.1f)", t * 1e3, samples ? khz / samples / 1e6 : 0.0);
                if (t > 0) best = std::min(best, t);
            }
            std::printf("   %5.1f\n", s.mbPerFrame / 1e3 / best);
            std::fflush(stdout);
        }
        std::printf("\n");
    }

    if (threads) {
        // a thread a core of each kind; all; and as the recorder: 6 where the system puts them
        std::vector<std::pair<std::string, std::vector<int>>> groups;
        std::vector<int> all;
        for (auto& k : kinds) {
            groups.push_back({std::to_string(k.second.size()) + " x " + std::to_string(k.first / 1000) + " MHz", k.second});
            all.insert(all.end(), k.second.begin(), k.second.end());
        }
        if (kinds.size() > 1) groups.push_back({"all " + std::to_string(all.size()), all});
        using Coder = mlvcam::lj92::Encoder::Options::Coder;
        auto ljWorkWith = [&](Coder c) {
            return [&, c] {
                return std::function<void()>([&, e = std::make_shared<mlvcam::lj92::Encoder>(mlvcam::lj92::Encoder::Options{mlvcam::lj92::Layout::Camera, true, c}),
                                              o = std::make_shared<std::vector<uint8_t>>(mlvcam::lj92::Encoder::worstCase(n))] {
                    e->encode(im, o->data(), o->size());
                });
            };
        };
        const auto ljWork = ljWorkWith(Coder::Auto), ljScalar = ljWorkWith(Coder::Scalar);
        auto hjWork = [&] {
            return std::function<void()>([&, e = std::make_shared<htj2k::Encoder>(), o = std::make_shared<std::vector<uint8_t>>(n * 4)] {
                e->encode(frame.data(), size_t(w), w, h, curve, htj2k::step(htj2k::Quality::Medium), o->data(), o->size());
            });
        };
        std::printf("%-26s %10s %10s %14s\n", "frames a second", "LJ92", "(scalar)", "HTJ2K medium");
        auto row = [&](const std::string& name, int t, const std::vector<int>& c) {
            std::printf("%-26s %10.1f", name.c_str(), Throughput(t, c, seconds * 2, ljWork));
            std::printf(" %10.1f", Throughput(t, c, seconds * 2, ljScalar));
            if (htj2k::available()) std::printf(" %14.1f", Throughput(t, c, seconds * 2, hjWork));
            std::printf("\n");
            std::fflush(stdout);
        };
        for (auto& g : groups) row(g.first, int(g.second.size()), g.second);
        row("6 threads, unpinned", 6, {});
    }
    return 0;
}
