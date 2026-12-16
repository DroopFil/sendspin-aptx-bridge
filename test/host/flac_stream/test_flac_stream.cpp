/*
 * Tests of components/flac_stream, the streaming FLAC frame decoder, against
 * micro-flac's FLACDecoder (built for the host from the managed component)
 * and, through the commands that read a reference from stdin, against
 * ffmpeg. See the CMakeLists.txt of this directory.
 *
 *   crafted N SEED [DIR]   N generated streams covering every coding choice
 *                          (flac_craft.c), checked against their signal and
 *                          the library, at many window sizes; DIR: also
 *                          written there for the ffmpeg comparison
 *   encoder DIR            micro-flac's encoder at nine settings ("levels"
 *                          0-8), several formats; checked and written to DIR
 *   file PATH [crc]        a whole file, frame by frame, against the library
 *                          at several window sizes; STREAMINFO MD5 checked
 *   fmt PATH               the raw format ffmpeg is asked for (s8, s16le, ...)
 *   pipe PATH              the stream decoder's output against raw audio on
 *                          stdin (ffmpeg's decode of the same file)
 *   trunc PATH FRAMES      every truncation of the first FRAMES frames
 *   fuzz PATH ITERS SEED   corrupted frames: no crash (sanitizers), and a
 *                          frame the stream decoder accepts is one the
 *                          library accepts, with the same output
 *   fallback               streams of more than two channels go to the library
 *   libguard ITERS SEED    the guard of the library's restore assembly
 *                          (flac_stream_libguard.h): its choice by memory,
 *                          and its C forms against the library
 *   bench PATH             host timing of both decoders (informative)
 */

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "flac_craft.h"
#include "flac_stream.h"
#include "flac_stream_libguard.h"
#include "flac_stream_priv.h"
#include "lpc.h"
#include "md5.h"
#include "micro_flac/flac_decoder.h"
#include "micro_flac/flac_encoder.h"

using micro_flac::FLACDecoder;
using micro_flac::FLACDecoderResult;

static int g_fail;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            std::fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
            std::fprintf(stderr, __VA_ARGS__);            \
            std::fprintf(stderr, "\n");                   \
            g_fail++;                                     \
        }                                                 \
    } while (0)

static std::vector<uint8_t> read_file(const char *path)
{
    std::vector<uint8_t> v;
    FILE *f = std::fopen(path, "rb");
    if (f == nullptr) {
        std::fprintf(stderr, "cannot open %s\n", path);
        std::exit(2);
    }
    uint8_t buf[1 << 16];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        v.insert(v.end(), buf, buf + n);
    }
    std::fclose(f);
    return v;
}

static void write_file(const std::string &path, const uint8_t *p, size_t n)
{
    FILE *f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        std::exit(2);
    }
    std::fwrite(p, 1, n, f);
    std::fclose(f);
}

/* The library past the stream header; returns the offset of the first frame. */
static size_t open_lib(FLACDecoder &lib, const uint8_t *data, size_t len, bool crc)
{
    lib.set_crc_check_enabled(crc);
    size_t consumed = 0, samples = 0;
    FLACDecoderResult r = lib.decode(data, len, static_cast<uint8_t *>(nullptr), 0, consumed, samples);
    if (r != micro_flac::FLAC_DECODER_HEADER_READY) {
        std::fprintf(stderr, "library did not read the stream header: %d\n", static_cast<int>(r));
        std::exit(2);
    }
    return consumed;
}

static flac_stream_format_t format_of(const FLACDecoder &lib)
{
    const auto &si = lib.get_stream_info();
    flac_stream_format_t f;
    f.sample_rate = si.sample_rate();
    f.channels = si.num_channels();
    f.bits_per_sample = si.bits_per_sample();
    f.max_block_size = si.max_block_size();
    return f;
}

/*
 * The stream decoder in one of its configurations:
 *   0  window only (the first channel skimmed, then decoded)
 *   1  a first-channel store for any block
 *   2  a small store (300 values): larger blocks stored in part, the rest skimmed
 *   3  a store with room for one wide value: the store stops at the second one
 *   4  a store of one value
 */
constexpr int VARIANTS = 5;
struct StreamDec {
    flac_stream_t d{};
    std::vector<uint64_t> scratch;
    bool open(const flac_stream_format_t &f, uint32_t window, bool crc, int variant = 0)
    {
        static const uint32_t STORE[VARIANTS] = { 0, 65535, 300, 65535, 1 };
        flac_stream_config_t cfg = { window, f.channels == 2 ? STORE[variant % VARIANTS] : 0u };
        size_t n = flac_stream_scratch_bytes_cfg(&f, &cfg);
        scratch.assign(n / 8 + 1, 0);
        if (!flac_stream_open_cfg(&d, &f, &cfg, scratch.data(), n, crc)) {
            return false;
        }
        if (variant == 3) {
            d.store.esc_cap = 1;
        }
        return true;
    }
};

/*
 * flac_stream_decode() through the window-by-window calls: begin, each
 * window into its place in `out`, end. The same result contract.
 */
static flac_stream_result_t frame_api_decode(flac_stream_t *d, const uint8_t *in, size_t len, uint8_t *out,
                                             size_t *consumed, size_t *samples)
{
    *consumed = 0;
    *samples = 0;
    uint32_t frames = 0;
    flac_stream_result_t r = flac_stream_frame_begin(d, in, len, &frames);
    if (r != FLAC_STREAM_OK) {
        return r;
    }
    const size_t step = static_cast<size_t>(d->fmt.channels) * ((d->fmt.bits_per_sample + 7) / 8);
    uint32_t at = 0;
    for (;;) {
        uint32_t n = 0;
        r = flac_stream_frame_next(d, out + at * step, &n);
        if (r != FLAC_STREAM_OK) {
            return r;
        }
        if (n == 0) {
            break;
        }
        at += n;
    }
    if (at != frames) {
        return FLAC_STREAM_ERR_ARG;
    }
    size_t c = 0;
    r = flac_stream_frame_end(d, &c);
    if (r == FLAC_STREAM_OK) {
        *consumed = c;
        *samples = static_cast<size_t>(frames) * d->fmt.channels;
    }
    return r;
}

/* Packs right-justified samples the way both decoders write them. */
static void pack_expected(std::vector<uint8_t> &out, const int32_t *pcm, size_t n, unsigned bits)
{
    unsigned bytes = (bits + 7) / 8;
    unsigned sh = bits % 8 ? 8 - bits % 8 : 0;
    out.resize(n * bytes);
    for (size_t i = 0; i < n; i++) {
        uint32_t v = static_cast<uint32_t>(pcm[i]) << sh;
        for (unsigned b = 0; b < bytes; b++) {
            out[i * bytes + b] = static_cast<uint8_t>(v >> (8 * b));
        }
    }
}

struct CompareStats {
    size_t frames = 0;
    size_t bytes = 0;
    size_t samples = 0;
};

/*
 * Frame by frame: the library, then the stream decoder at each window; the
 * same result, length and output. `expect` (optional): the packed signal.
 */
static bool compare_stream(const uint8_t *data, size_t len, const std::vector<uint32_t> &windows, bool crc,
                           const std::vector<uint8_t> *expect, const char *name, CompareStats *st)
{
    FLACDecoder lib;
    size_t pos = open_lib(lib, data, len, crc);
    flac_stream_format_t f = format_of(lib);
    std::vector<StreamDec> sd(windows.size());
    for (size_t i = 0; i < windows.size(); i++) {
        if (!sd[i].open(f, windows[i], crc, static_cast<int>(i % VARIANTS))) {
            std::fprintf(stderr, "%s: stream decoder refused the format\n", name);
            g_fail++;
            return false;
        }
    }
    const size_t bytes = (f.bits_per_sample + 7) / 8;
    const size_t out_size = static_cast<size_t>(f.max_block_size) * f.channels * bytes;
    std::vector<uint8_t> o1(out_size + 16), o2(out_size + 16);
    size_t out_at = 0;
    bool ok = true;
    while (pos < len) {
        size_t c1 = 0, s1 = 0;
        FLACDecoderResult r1 = lib.decode(data + pos, len - pos, o1.data(), out_size, c1, s1);
        for (size_t i = 0; i < windows.size(); i++) {
            size_t c2 = 99, s2 = 99;
            /* unaligned output for one window, aligned for the others */
            uint8_t *dst = o2.data() + (i % 3 == 2 ? 1 : 0);
            /* every other window size through the window-by-window calls */
            flac_stream_result_t r2 = i % 2 ? frame_api_decode(&sd[i].d, data + pos, len - pos, dst, &c2, &s2)
                                            : flac_stream_decode(&sd[i].d, data + pos, len - pos, dst, out_size, &c2, &s2);
            if (r1 == micro_flac::FLAC_DECODER_SUCCESS) {
                bool same = r2 == FLAC_STREAM_OK && c2 == c1 && s2 == s1 &&
                            std::memcmp(o1.data(), dst, s1 * bytes) == 0;
                if (!same) {
                    size_t at = 0;
                    while (r2 == FLAC_STREAM_OK && at < s1 * bytes && o1[at] == dst[at]) {
                        at++;
                    }
                    std::fprintf(stderr,
                                 "%s: frame %zu at %zu, window %u: library %d/%zu/%zu, stream %d/%zu/%zu, first "
                                 "difference at byte %zu\n",
                                 name, st->frames, pos, windows[i], static_cast<int>(r1), c1, s1,
                                 static_cast<int>(r2), c2, s2, at);
                    g_fail++;
                    return false;
                }
            } else if (r2 == FLAC_STREAM_OK) {
                std::fprintf(stderr, "%s: frame %zu at %zu: library %d, stream decoder accepted it\n", name,
                             st->frames, pos, static_cast<int>(r1));
                g_fail++;
                return false;
            } else if (c2 != 0 || s2 != 0) {
                std::fprintf(stderr, "%s: stream decoder consumed %zu on failure\n", name, c2);
                g_fail++;
                return false;
            }
        }
        if (r1 != micro_flac::FLAC_DECODER_SUCCESS) {
            if (r1 != micro_flac::FLAC_DECODER_END_OF_STREAM) {
                std::fprintf(stderr, "%s: library stopped at %zu with %d\n", name, pos, static_cast<int>(r1));
                ok = false;
            }
            break;
        }
        if (expect != nullptr) {
            if (out_at + s1 * bytes > expect->size() ||
                std::memcmp(expect->data() + out_at, o1.data(), s1 * bytes) != 0) {
                std::fprintf(stderr, "%s: frame %zu differs from the signal\n", name, st->frames);
                g_fail++;
                return false;
            }
        }
        out_at += s1 * bytes;
        pos += c1;
        st->frames++;
        st->bytes += c1;
        st->samples += s1;
    }
    if (expect != nullptr && out_at != expect->size()) {
        std::fprintf(stderr, "%s: decoded %zu of %zu bytes of signal\n", name, out_at, expect->size());
        g_fail++;
        ok = false;
    }
    return ok;
}

static const std::vector<uint32_t> ALL_WINDOWS = { 1, 2, 3, 5, 16, 31, 32, 33, 64, 100, 255, 256, 257, 1000, 4096, 65535 };
static const std::vector<uint32_t> FEW_WINDOWS = { 0, 1, 37, 256, 4096 };

/* --- crafted ---------------------------------------------------------------------------- */

static int cmd_crafted(int n, uint64_t seed, const char *dir)
{
    static const unsigned BITS[] = { 8, 12, 16, 20, 24, 32, 10, 18, 28, 24, 16, 24, 32 };
    static const uint32_t RATES[] = { 8000, 11025, 12000, 22050, 32000, 37800, 44100, 48000, 88200, 96000, 176400,
                                      192000, 352800, 705600 };
    static const uint32_t BLOCKS[] = { 1, 2, 3, 15, 16, 17, 192, 576, 1152, 2304, 4608, 256, 512, 1000, 1024, 2048, 4095,
                                       4096, 8192, 16384, 32768, 65535, 0, 0, 0 };
    craft_out_t tot{};
    CompareStats st;
    uint64_t s = seed;
    for (int i = 0; i < n; i++) {
        s = s * 6364136223846793005ULL + 1442695040888963407ULL;
        craft_cfg_t cfg{};
        cfg.seed = s;
        cfg.bits = BITS[(s >> 33) % (sizeof(BITS) / sizeof(BITS[0]))];
        cfg.channels = ((s >> 20) & 3) == 0 ? 1 : 2;
        cfg.sample_rate = RATES[(s >> 40) % (sizeof(RATES) / sizeof(RATES[0]))];
        cfg.block_size = BLOCKS[(s >> 48) % (sizeof(BLOCKS) / sizeof(BLOCKS[0]))];
        cfg.max_block = 1 + static_cast<uint32_t>((s >> 8) % 9000);
        uint32_t per = cfg.block_size ? cfg.block_size : cfg.max_block / 2 + 1;
        cfg.frames = std::max<uint32_t>(1, std::min<uint32_t>(12, 120000 / per));
        cfg.bps_in_header = ((s >> 5) & 3) != 0;
        cfg.rate_in_header = ((s >> 7) & 3) != 0;
        craft_out_t out;
        if (craft_stream(&cfg, &out) != 0) {
            std::fprintf(stderr, "generator failed\n");
            return 1;
        }
        std::vector<uint8_t> expect;
        pack_expected(expect, out.pcm, out.samples * cfg.channels, cfg.bits);
        char name[200];
        std::snprintf(name, sizeof(name), "crafted_%04d_b%u_c%u_r%u_bs%u", i, cfg.bits, cfg.channels,
                      cfg.sample_rate, cfg.block_size);
        const std::vector<uint32_t> &w = out.samples <= 40000 ? ALL_WINDOWS : FEW_WINDOWS;
        compare_stream(out.data, out.len, w, (i % 4) == 0, &expect, name, &st);
        if (dir != nullptr) {
            write_file(std::string(dir) + "/" + name + ".flac", out.data, out.len);
        }
        tot.n_const += out.n_const;
        tot.n_verb += out.n_verb;
        tot.n_fixed += out.n_fixed;
        tot.n_lpc += out.n_lpc;
        tot.n_escape += out.n_escape;
        tot.n_escape0 += out.n_escape0;
        tot.n_wasted += out.n_wasted;
        tot.n_method1 += out.n_method1;
        tot.max_order = std::max(tot.max_order, out.max_order);
        for (int a = 0; a < 11; a++) {
            tot.n_assign[a] += out.n_assign[a];
        }
        craft_free(&out);
    }
    std::printf("crafted: %d streams, %zu frames, %zu bytes, %zu samples; subframes constant %u verbatim %u fixed %u "
                "lpc %u (max order %u); escape partitions %u (zero-width %u); wasted %u; method-1 residuals %u; "
                "assignments mono %u indep %u left/side %u right/side %u mid/side %u\n",
                n, st.frames, st.bytes, st.samples, tot.n_const, tot.n_verb, tot.n_fixed, tot.n_lpc, tot.max_order,
                tot.n_escape, tot.n_escape0, tot.n_wasted, tot.n_method1, tot.n_assign[0], tot.n_assign[1],
                tot.n_assign[8], tot.n_assign[9], tot.n_assign[10]);
    return g_fail ? 1 : 0;
}

/* --- micro-flac's encoder ------------------------------------------------------------------ */

struct Level {
    uint32_t block;
    bool lpc;
    uint8_t order;
    uint8_t parts;
    bool search;
};
/* nine settings from fastest to strongest, in the spirit of flac's -0 .. -8 */
static const Level LEVELS[9] = { { 1152, false, 0, 0, false }, { 1152, false, 0, 2, false },
                                 { 1152, false, 0, 3, false }, { 4096, true, 6, 3, false },
                                 { 4096, true, 8, 4, false },  { 4096, true, 8, 5, false },
                                 { 4096, true, 8, 6, false },  { 4096, true, 12, 6, false },
                                 { 4096, true, 12, 6, true } };

static void synth(std::vector<int32_t> &pcm, size_t frames, unsigned ch, unsigned bits, uint64_t seed)
{
    pcm.resize(frames * ch);
    double maxv = static_cast<double>((1LL << (bits - 1)) - 1);
    uint64_t s = seed | 1;
    for (size_t i = 0; i < frames; i++) {
        for (unsigned c = 0; c < ch; c++) {
            s ^= s << 13;
            s ^= s >> 7;
            s ^= s << 17;
            double noise = static_cast<double>(s % 20001) / 20000.0 - 0.5;
            double t = static_cast<double>(i);
            double v = 0.35 * std::sin(t * (0.013 + 0.004 * c)) + 0.2 * std::sin(t * 0.0717) * std::sin(t * 0.00031) +
                       0.05 * noise;
            if ((i / 3000) % 7 == 3) {
                v = 0; /* silence: constant subframes */
            }
            pcm[i * ch + c] = static_cast<int32_t>(v * maxv);
        }
    }
}

static std::vector<uint8_t> lib_encode(const std::vector<int32_t> &pcm, unsigned ch, unsigned bits, uint32_t rate,
                                       const Level &lv)
{
    micro_flac::PcmFormat pf(rate, ch, bits);
    micro_flac::FLACEncoderOptions o;
    o.block_size = lv.block;
    o.lpc = lv.lpc;
    if (lv.lpc) {
        o.max_lpc_order = lv.order;
    }
    o.lpc_stereo_search = lv.search;
    o.max_rice_partition_order = lv.parts;
    micro_flac::FLACEncoder enc(pf, o);
    std::vector<uint8_t> out(enc.get_max_output_bytes() + 64);
    std::vector<uint8_t> res;
    size_t w = 0;
    if (enc.write_header(out.data(), out.size(), w) != micro_flac::FLAC_ENCODER_SUCCESS) {
        return res;
    }
    res.insert(res.end(), out.begin(), out.begin() + static_cast<long>(w));
    std::vector<uint8_t> packed;
    unsigned bytes = (bits + 7) / 8;
    pack_expected(packed, pcm.data(), pcm.size(), bits);
    (void)bytes;
    size_t at = 0;
    const size_t blk = enc.get_input_block_bytes();
    while (packed.size() - at >= blk) {
        size_t c = 0;
        w = 0;
        if (enc.encode(packed.data() + at, packed.size() - at, out.data(), out.size(), c, w) !=
            micro_flac::FLAC_ENCODER_SUCCESS) {
            res.clear();
            return res;
        }
        at += c;
        res.insert(res.end(), out.begin(), out.begin() + static_cast<long>(w));
    }
    w = 0;
    if (enc.finish(packed.data() + at, packed.size() - at, out.data(), out.size(), w) !=
        micro_flac::FLAC_ENCODER_SUCCESS) {
        res.clear();
        return res;
    }
    res.insert(res.end(), out.begin(), out.begin() + static_cast<long>(w));
    return res;
}

static int cmd_encoder(const char *dir)
{
    struct Fmt {
        unsigned ch, bits;
        uint32_t rate;
    };
    static const Fmt FMTS[] = { { 2, 16, 44100 }, { 2, 24, 48000 }, { 1, 16, 48000 }, { 1, 24, 96000 },
                                { 2, 24, 96000 }, { 2, 8, 22050 },  { 2, 12, 32000 }, { 2, 20, 48000 } };
    CompareStats st;
    int files = 0;
    for (const Fmt &f : FMTS) {
        std::vector<int32_t> pcm;
        synth(pcm, 50000 + 777, f.ch, f.bits, f.rate + f.bits);
        std::vector<uint8_t> expect;
        pack_expected(expect, pcm.data(), pcm.size(), f.bits);
        for (int l = 0; l < 9; l++) {
            std::vector<uint8_t> s = lib_encode(pcm, f.ch, f.bits, f.rate, LEVELS[l]);
            char name[120];
            std::snprintf(name, sizeof(name), "enc_l%d_c%u_b%u_r%u", l, f.ch, f.bits, f.rate);
            if (s.empty()) {
                std::fprintf(stderr, "%s: encoder refused\n", name);
                g_fail++;
                continue;
            }
            compare_stream(s.data(), s.size(), FEW_WINDOWS, false, &expect, name, &st);
            if (dir != nullptr) {
                write_file(std::string(dir) + "/" + name + ".flac", s.data(), s.size());
            }
            files++;
        }
    }
    std::printf("encoder: %d streams, %zu frames, %zu bytes\n", files, st.frames, st.bytes);
    return g_fail ? 1 : 0;
}

/* --- files --------------------------------------------------------------------------------- */

/* The player's way: the stream decoder for whatever it accepts, the library for the rest. */
struct Dispatch {
    FLACDecoder lib;
    StreamDec sd;
    bool sd_open = false;
    bool lib_pending = false;
    size_t by_stream = 0, by_lib = 0;
    size_t begin(const uint8_t *data, size_t len, uint32_t window = 0)
    {
        size_t off = open_lib(lib, data, len, false);
        flac_stream_format_t f = format_of(lib);
        sd_open = flac_stream_format_supported(&f) && sd.open(f, window, false);
        return off;
    }
    FLACDecoderResult decode(const uint8_t *in, size_t n, uint8_t *out, size_t out_n, size_t &c, size_t &s)
    {
        if (sd_open && !lib_pending) {
            if (flac_stream_decode(&sd.d, in, n, out, out_n, &c, &s) == FLAC_STREAM_OK) {
                by_stream++;
                return micro_flac::FLAC_DECODER_SUCCESS;
            }
        }
        FLACDecoderResult r = lib.decode(in, n, out, out_n, c, s);
        lib_pending = r == micro_flac::FLAC_DECODER_NEED_MORE_DATA;
        by_lib++;
        return r;
    }
};

static int cmd_file(const char *path, bool crc)
{
    std::vector<uint8_t> data = read_file(path);
    CompareStats st;
    {
        FLACDecoder probe;
        open_lib(probe, data.data(), data.size(), false);
        flac_stream_format_t f = format_of(probe);
        if (flac_stream_format_supported(&f)) {
            compare_stream(data.data(), data.size(), FEW_WINDOWS, crc, nullptr, path, &st);
        } else {
            std::printf("file %s: out of the stream decoder's scope (%u channels, %u bits): library only\n", path,
                        f.channels, f.bits_per_sample);
        }
    }
    /* STREAMINFO MD5 of the stream decoder's output */
    Dispatch d;
    size_t pos = d.begin(data.data(), data.size());
    const auto &si = d.lib.get_stream_info();
    const uint8_t *sig = si.md5_signature();
    bool has_sig = false;
    for (int i = 0; i < 16; i++) {
        has_sig |= sig[i] != 0;
    }
    if (has_sig && si.bits_per_sample() % 8 == 0) {
        md5_t m;
        md5_init(&m);
        size_t out_n = static_cast<size_t>(si.max_block_size()) * si.num_channels() * si.bytes_per_sample();
        std::vector<uint8_t> o(out_n);
        while (pos < data.size()) {
            size_t c = 0, s = 0;
            if (d.decode(data.data() + pos, data.size() - pos, o.data(), out_n, c, s) != micro_flac::FLAC_DECODER_SUCCESS) {
                break;
            }
            md5_update(&m, o.data(), s * si.bytes_per_sample());
            pos += c;
        }
        uint8_t h[16];
        md5_final(&m, h);
        CHECK(std::memcmp(h, sig, 16) == 0, "%s: MD5 of the decoded audio differs from STREAMINFO's", path);
    }
    std::printf("file %s: %zu frames, %zu bytes, %zu samples, %u Hz %u ch %u bits, max block %u, md5 %s\n", path,
                st.frames, st.bytes, st.samples, si.sample_rate(), si.num_channels(), si.bits_per_sample(),
                si.max_block_size(), has_sig && si.bits_per_sample() % 8 == 0 ? "checked" : "not checked");
    return g_fail ? 1 : 0;
}

static int cmd_fmt(const char *path)
{
    std::vector<uint8_t> data = read_file(path);
    FLACDecoder lib;
    open_lib(lib, data.data(), data.size(), false);
    static const char *const F[] = { "", "s8", "s16le", "s24le", "s32le" };
    std::printf("%s %u\n", F[lib.get_stream_info().bytes_per_sample()], lib.get_stream_info().max_block_size());
    return 0;
}

static int cmd_pipe(const char *path)
{
    std::vector<uint8_t> data = read_file(path);
    Dispatch d;
    size_t pos = d.begin(data.data(), data.size());
    const auto &si = d.lib.get_stream_info();
    size_t out_n = static_cast<size_t>(si.max_block_size()) * si.num_channels() * si.bytes_per_sample();
    std::vector<uint8_t> o(out_n), ref(out_n);
    size_t total = 0;
    while (pos < data.size()) {
        size_t c = 0, s = 0;
        if (d.decode(data.data() + pos, data.size() - pos, o.data(), out_n, c, s) != micro_flac::FLAC_DECODER_SUCCESS) {
            break;
        }
        size_t nb = s * si.bytes_per_sample();
        if (std::fread(ref.data(), 1, nb, stdin) != nb) {
            std::fprintf(stderr, "%s: reference ends at byte %zu\n", path, total);
            return total == 0 ? 3 : 1;
        }
        if (std::memcmp(ref.data(), o.data(), nb) != 0) {
            size_t at = 0;
            while (ref[at] == o[at]) {
                at++;
            }
            std::fprintf(stderr, "%s: differs from the reference at byte %zu\n", path, total + at);
            return 1;
        }
        total += nb;
        pos += c;
    }
    uint8_t extra;
    if (std::fread(&extra, 1, 1, stdin) == 1) {
        std::fprintf(stderr, "%s: reference has more audio than the decoders (%zu bytes decoded)\n", path, total);
        return 1;
    }
    std::printf("pipe %s: %zu bytes identical (%zu frames by the stream decoder, %zu by the library)\n", path, total,
                d.by_stream, d.by_lib);
    /* a stream in the decoder's scope is decoded by it alone */
    return !d.sd_open || d.by_lib == 0 ? 0 : 1;
}

/* --- truncation and corruption ----------------------------------------------------------------- */

static std::vector<uint8_t> load_source(const char *path);

static int cmd_trunc(const char *path, int frames)
{
    std::vector<uint8_t> data = load_source(path);
    FLACDecoder lib;
    size_t pos = open_lib(lib, data.data(), data.size(), false);
    flac_stream_format_t f = format_of(lib);
    StreamDec sd;
    sd.open(f, 0, false, 2);
    size_t out_n = static_cast<size_t>(f.max_block_size) * f.channels * ((f.bits_per_sample + 7) / 8);
    std::vector<uint8_t> o(out_n);
    size_t cuts = 0, need = 0;
    for (int fr = 0; fr < frames && pos < data.size(); fr++) {
        size_t c = 0, s = 0;
        if (flac_stream_decode(&sd.d, data.data() + pos, data.size() - pos, o.data(), out_n, &c, &s) != FLAC_STREAM_OK) {
            break;
        }
        const size_t flen = c;
        for (size_t cut = 0; cut < flen; cut++) {
            /* a copy of exactly `cut` bytes, so that reading past it is caught */
            std::vector<uint8_t> part(data.begin() + static_cast<long>(pos), data.begin() + static_cast<long>(pos + cut));
            size_t c2 = 7, s2 = 7;
            flac_stream_result_t r = flac_stream_decode(&sd.d, part.empty() ? o.data() : part.data(), cut, o.data(),
                                                        out_n, &c2, &s2);
            CHECK(r != FLAC_STREAM_OK && c2 == 0 && s2 == 0, "%s: frame %d cut at %zu: %d consumed %zu", path, fr, cut,
                  static_cast<int>(r), c2);
            need += r == FLAC_STREAM_NEED_MORE_DATA;
            cuts++;
        }
        /* the player's dispatch on the cut frame then the rest: the library resumes */
        Dispatch d;
        size_t p2 = d.begin(data.data(), data.size());
        (void)p2;
        size_t half = flen / 2, c3 = 0, s3 = 0;
        FLACDecoderResult r3 = d.decode(data.data() + pos, half, o.data(), out_n, c3, s3);
        CHECK(r3 == micro_flac::FLAC_DECODER_NEED_MORE_DATA, "%s: dispatch on half a frame: %d", path, static_cast<int>(r3));
        r3 = d.decode(data.data() + pos + half, data.size() - pos - half, o.data(), out_n, c3, s3);
        CHECK(r3 == micro_flac::FLAC_DECODER_SUCCESS && half + c3 == flen,
              "%s: dispatch after half a frame: %d, %zu of %zu", path, static_cast<int>(r3), half + c3, flen);
        pos += flen;
    }
    std::printf("trunc %s: %zu cuts, %zu reported as needing more data, none accepted\n", path, cuts, need);
    return g_fail ? 1 : 0;
}

/* A file, or "crafted:SEED:BITS:CHANNELS:BLOCK" for a generated stream. */
static std::vector<uint8_t> load_source(const char *path)
{
    unsigned long long seed = 0;
    unsigned bits = 0, ch = 0, block = 0;
    if (std::sscanf(path, "crafted:%llu:%u:%u:%u", &seed, &bits, &ch, &block) == 4) {
        craft_cfg_t cfg{};
        cfg.seed = seed;
        cfg.bits = bits;
        cfg.channels = ch;
        cfg.sample_rate = 48000;
        cfg.block_size = block;
        cfg.max_block = 4000;
        cfg.frames = 24;
        cfg.bps_in_header = 1;
        cfg.rate_in_header = 1;
        craft_out_t out;
        craft_stream(&cfg, &out);
        std::vector<uint8_t> v(out.data, out.data + out.len);
        craft_free(&out);
        return v;
    }
    return read_file(path);
}

static int cmd_fuzz(const char *path, long iters, uint64_t seed)
{
    std::vector<uint8_t> data = load_source(path);
    FLACDecoder hdr;
    size_t start = open_lib(hdr, data.data(), data.size(), false);
    flac_stream_format_t f = format_of(hdr);
    /* frame boundaries */
    std::vector<size_t> frames;
    {
        StreamDec sd;
        sd.open(f, 0, false);
        size_t out_n = static_cast<size_t>(f.max_block_size) * f.channels * 4;
        std::vector<uint8_t> o(out_n);
        size_t pos = start;
        while (pos < data.size() && frames.size() < 64) {
            size_t c = 0, s = 0;
            if (flac_stream_decode(&sd.d, data.data() + pos, data.size() - pos, o.data(), out_n, &c, &s) != FLAC_STREAM_OK) {
                break;
            }
            frames.push_back(pos);
            pos += c;
        }
    }
    if (frames.empty()) {
        std::fprintf(stderr, "%s: no frames\n", path);
        return 1;
    }
    const uint32_t wins[] = { 0, 1, 7, 64 };
    StreamDec sd[4];
    for (int i = 0; i < 4; i++) {
        sd[i].open(f, wins[i], false, i);
    }
    const size_t out_n = static_cast<size_t>(f.max_block_size) * f.channels * ((f.bits_per_sample + 7) / 8);
    std::vector<uint8_t> o1(out_n), o2(out_n);
    uint64_t s = seed * 2862933555777941757ULL + 3037000493ULL;
    auto rnd = [&s](uint64_t n) {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return n ? s % n : 0;
    };
    long stream_ok = 0, both_ok = 0, lib_only = 0, stream_only_bad = 0;
    for (long it = 0; it < iters; it++) {
        size_t fi = rnd(frames.size());
        size_t pos = frames[fi];
        size_t flen = (fi + 1 < frames.size() ? frames[fi + 1] : data.size()) - pos;
        std::vector<uint8_t> buf(data.begin() + static_cast<long>(pos), data.begin() + static_cast<long>(pos + flen));
        int mode = static_cast<int>(rnd(6));
        if (mode == 0) { /* flip a few bits */
            for (uint64_t k = 1 + rnd(8); k > 0; k--) {
                size_t b = rnd(buf.size() * 8);
                buf[b / 8] ^= static_cast<uint8_t>(0x80u >> (b % 8));
            }
        } else if (mode == 1) { /* random bytes over a stretch */
            size_t at = rnd(buf.size()), n = 1 + rnd(32);
            for (size_t k = 0; k < n && at + k < buf.size(); k++) {
                buf[at + k] = static_cast<uint8_t>(rnd(256));
            }
        } else if (mode == 2) { /* a valid header, random body */
            for (size_t k = 8 + rnd(8); k < buf.size(); k++) {
                buf[k] = static_cast<uint8_t>(rnd(256));
            }
        } else if (mode == 3) { /* cut and random tail */
            buf.resize(rnd(buf.size()) + 1);
            for (uint64_t k = rnd(64); k > 0; k--) {
                buf.push_back(static_cast<uint8_t>(rnd(256)));
            }
        } else if (mode == 4) { /* zeros or ones over a stretch */
            size_t at = rnd(buf.size()), n = 1 + rnd(256);
            uint8_t v = rnd(2) ? 0xFF : 0x00;
            for (size_t k = 0; k < n && at + k < buf.size(); k++) {
                buf[at + k] = v;
            }
        } else { /* the header's fields */
            for (uint64_t k = 1 + rnd(3); k > 0; k--) {
                buf[rnd(std::min<size_t>(buf.size(), 16))] = static_cast<uint8_t>(rnd(256));
            }
        }
        /* an exact-size copy so that any read past the end is caught */
        std::vector<uint8_t> in(buf);
        FLACDecoder lib;
        open_lib(lib, data.data(), start, false);
        size_t c1 = 0, s1 = 0;
        FLACDecoderResult r1 = lib.decode(in.data(), in.size(), o1.data(), out_n, c1, s1);
        StreamDec &d = sd[it % 4];
        size_t c2 = 0, s2 = 0;
        flac_stream_result_t r2 = (it / 4) % 2 ? frame_api_decode(&d.d, in.data(), in.size(), o2.data(), &c2, &s2)
                                               : flac_stream_decode(&d.d, in.data(), in.size(), o2.data(), out_n, &c2, &s2);
        if (r2 == FLAC_STREAM_OK) {
            stream_ok++;
            if (r1 != micro_flac::FLAC_DECODER_SUCCESS || c1 != c2 || s1 != s2 ||
                std::memcmp(o1.data(), o2.data(), s1 * ((f.bits_per_sample + 7) / 8)) != 0) {
                stream_only_bad++;
                std::fprintf(stderr, "fuzz %ld (mode %d): stream decoder accepted, library %d/%zu/%zu vs %zu/%zu\n", it,
                             mode, static_cast<int>(r1), c1, s1, c2, s2);
            } else {
                both_ok++;
            }
        } else {
            CHECK(c2 == 0 && s2 == 0, "fuzz %ld: consumed %zu on failure", it, c2);
            if (r1 == micro_flac::FLAC_DECODER_SUCCESS) {
                lib_only++;
            }
        }
    }
    std::printf("fuzz %s: %ld iterations, stream decoder accepted %ld (library agrees on %ld), library alone "
                "accepted %ld, disagreements %ld\n",
                path, iters, stream_ok, both_ok, lib_only, stream_only_bad);
    CHECK(stream_only_bad == 0, "the stream decoder accepted frames the library decodes differently");
    return g_fail ? 1 : 0;
}

/* --- the prediction restore's split form ------------------------------------------------- */

/* The library's arithmetic, written out: a 64-bit sum, shifted, truncated, added. */
static void restore_ref(int32_t *buf, size_t n, const int16_t *c, uint32_t order, int32_t shift)
{
    for (size_t i = 0; i + order < n; i++) {
        int64_t sum = 0;
        for (uint32_t j = 0; j < order; j++) {
            sum += static_cast<int64_t>(c[j]) * buf[i + j];
        }
        buf[i + order] = static_cast<int32_t>(static_cast<uint32_t>(buf[i + order]) +
                                              static_cast<uint32_t>(static_cast<int32_t>(sum >> shift)));
    }
}

/*
 * The split form against the library (whole calls) and against the
 * arithmetic written out (the split form alone),
 * at the edges of its bounds: orders 1..32 (above 16 the library), every
 * shift 0..31 (above 15 the library), coefficients at every precision the
 * format allows and at the int16_t extremes, samples of 17 to 25 bits
 * (the side channel of 24-bit stereo) at full scale, wasted bits, and
 * residuals that carry restored samples outside [-2^30, 2^30) part way
 * (the library from there on).
 */
static int cmd_lpc(long iters, uint64_t seed)
{
    uint64_t st = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    auto rnd = [&st](uint64_t n) {
        st ^= st << 13;
        st ^= st >> 7;
        st ^= st << 17;
        return n ? st % n : 0;
    };
    long split_calls = 0, split_whole = 0, split_part = 0, lib_calls = 0;
    std::vector<int32_t> a, b, c3;
    std::vector<uint32_t> pk;
    for (long it = 0; it < iters; it++) {
        const uint32_t order = it < 32 * 16 ? 1 + static_cast<uint32_t>(it % 32) : 1 + static_cast<uint32_t>(rnd(32));
        const int32_t shift = it < 32 * 16 ? static_cast<int32_t>((it / 32) % 16) : static_cast<int32_t>(rnd(10) ? rnd(16) : rnd(32));
        const uint32_t bps = 17 + static_cast<uint32_t>(rnd(9));       // 17..25
        const uint32_t wasted = rnd(4) == 0 ? static_cast<uint32_t>(rnd(8)) : 0u;
        const uint32_t prec = 1 + static_cast<uint32_t>(rnd(15));       // 1..15
        int16_t cf[32];
        const int mode = static_cast<int>(rnd(8));
        for (uint32_t j = 0; j < order; j++) {
            const int32_t lo = -(1 << (prec - 1)), hi = (1 << (prec - 1)) - 1;
            int32_t v;
            switch (mode) {
            case 0: v = hi; break;
            case 1: v = lo; break;
            case 2: v = (j & 1) ? hi : lo; break;
            case 3: v = (j & 1) ? 32767 : -32768; break;     // beyond the format: int16_t extremes
            default: v = lo + static_cast<int32_t>(rnd(static_cast<uint64_t>(hi - lo + 1))); break;
            }
            cf[j] = static_cast<int16_t>(v);
        }
        const size_t n = order + 1 + rnd(300);
        a.resize(n);
        const int64_t full = int64_t{1} << (bps - 1);
        const int smode = static_cast<int>(rnd(6));
        for (size_t i = 0; i < n; i++) {
            int64_t v;
            if (i < order && smode == 0) {
                // history at the range edges: -2^30, 2^30 - 1, and just outside
                static const int64_t edge[] = { -(int64_t{1} << 30), (int64_t{1} << 30) - 1, int64_t{1} << 30,
                                                -(int64_t{1} << 30) - 1, full - 1, -full };
                v = edge[rnd(6)];
            } else if (i < order || smode == 1) {
                v = rnd(3) ? (rnd(2) ? full - 1 : -full) : static_cast<int64_t>(rnd(static_cast<uint64_t>(2 * full))) - full;
            } else if (smode == 2) {
                // residuals that throw the restored samples far out
                v = static_cast<int32_t>(static_cast<uint32_t>(rnd(1ull << 32)));
            } else {
                v = static_cast<int64_t>(rnd(static_cast<uint64_t>(full / 8 + 1))) - full / 16;
            }
            if (wasted && i < order) {
                v = (v >> wasted) * (int64_t{1} << wasted);
            }
            a[i] = static_cast<int32_t>(v);
        }
        b = a;
        c3 = a;
        pk.assign(n, 0xA5A5A5A5u);
        restore_ref(a.data(), n, cf, order, shift);
        flac_stream_restore32(b.data(), n, bps, cf, order, shift, nullptr);   // the library
        flac_stream_restore32(c3.data(), n, bps, cf, order, shift, pk.data()); // the split form where it applies
        // The library takes 32-bit arithmetic when the sample width allows it, which wraps
        // differently from the 64-bit sum on residuals that carry the samples beyond that width;
        // the split form is used only where the library takes the 64-bit sum, so the library's
        // result is the one to match.
        a = b;
        if (a != c3) {
            size_t at = 0;
            while (a[at] == c3[at]) {
                at++;
            }
            CHECK(false, "lpc %ld: order %u shift %d bps %u prec %u mode %d/%d: sample %zu of %zu: %d, expected %d", it,
                  order, shift, bps, prec, mode, smode, at, n, c3[at], a[at]);
            return 1;
        }
        if (order <= 16 && shift <= 15) {
            split_calls++;
        } else {
            lib_calls++;
        }
    }
    // the split form alone: how often it covered a whole call and how often it stopped part way
    for (long it = 0; it < iters / 4; it++) {
        const uint32_t order = 1 + static_cast<uint32_t>(rnd(16));
        const int32_t shift = static_cast<int32_t>(rnd(16));
        int16_t cf[16];
        for (uint32_t j = 0; j < order; j++) {
            cf[j] = static_cast<int16_t>(static_cast<int32_t>(rnd(32768)) - 16384);
        }
        const size_t n = order + 1 + rnd(200);
        a.resize(n);
        for (size_t i = 0; i < n; i++) {
            a[i] = i < order ? static_cast<int32_t>(rnd(1u << 25)) - (1 << 24)
                             : (rnd(50) ? static_cast<int32_t>(rnd(1u << 12)) - (1 << 11)
                                        : static_cast<int32_t>(static_cast<uint32_t>(rnd(1ull << 32))));
        }
        b = a;
        pk.assign(n, 0);
        restore_ref(a.data(), n, cf, order, shift);
        const size_t done = flac_stream_lpc_split(b.data(), n, cf, order, shift, pk.data());
        CHECK(done <= n - order, "lpc split: %zu restored of %zu", done, n - order);
        CHECK(std::equal(b.begin(), b.begin() + static_cast<long>(order + done), a.begin()),
              "lpc split %ld: the restored samples differ", it);
        if (done == n - order) {
            split_whole++;
        } else {
            split_part++;
        }
    }
    std::printf("lpc: %ld calls in the split form's bounds, %ld outside; split form alone %ld whole, %ld stopped "
                "at a sample outside the range\n",
                split_calls, lib_calls, split_whole, split_part);
    CHECK(split_whole > 0 && split_part > 0, "both outcomes of the split form must occur");
    return g_fail ? 1 : 0;
}

/* --- the guard of the library's restore assembly ----------------------------------------- */

/* A stand-in for external RAM: one range of addresses. */
static const void *g_ext_lo, *g_ext_hi;
static bool fake_ext(const void *p)
{
    return p >= g_ext_lo && p < g_ext_hi;
}
static int g_fast_calls, g_safe_calls;
static void fake_fast(int32_t *, size_t, const int16_t *, uint32_t, int32_t)
{
    g_fast_calls++;
}
static void fake_safe(int32_t *, size_t, const int16_t *, uint32_t, int32_t)
{
    g_safe_calls++;
}

/* The library's choice of 32-bit arithmetic (micro-flac src/lpc.cpp, can_use_lpc_32bit), written out. */
static bool lib_takes_32bit(uint32_t bps, const int16_t *c, uint32_t order, int32_t shift)
{
    const uint64_t max_abs = uint64_t{1} << (bps - 1);
    uint64_t abs_sum = 0;
    for (uint32_t j = 0; j < order; j++) {
        abs_sum += static_cast<uint64_t>(std::abs(static_cast<int32_t>(c[j])));
    }
    const uint64_t before = max_abs * abs_sum;
    if (before > INT32_MAX) {
        return false;
    }
    const uint64_t after = static_cast<uint64_t>(-((-static_cast<int64_t>(before)) >> shift));
    return max_abs + after <= INT32_MAX;
}

/* The 32-bit restore with its wrap-around, written out. */
static void restore32_ref(int32_t *buf, size_t n, const int16_t *c, uint32_t order, int32_t shift)
{
    for (size_t i = 0; i + order < n; i++) {
        uint32_t sum = 0;
        for (uint32_t j = 0; j < order; j++) {
            sum += static_cast<uint32_t>(static_cast<int64_t>(buf[i + j]) * c[j]);
        }
        buf[i + order] = static_cast<int32_t>(static_cast<uint32_t>(buf[i + order]) +
                                              static_cast<uint32_t>(static_cast<int32_t>(sum) >> shift));
    }
}

/*
 * The guard's choice: the assembly only when no byte of the samples or the
 * coefficients it touches lies in external RAM (a stand-in range here),
 * whichever end of either array reaches into it; the C form otherwise.
 * Its C forms: each equals the library wherever the library takes that
 * arithmetic (residuals that carry the samples past their width included,
 * where the 32-bit sums wrap), and its arithmetic written out everywhere. Orders 0..32, shifts 0..31, sample
 * widths 4..32 at full scale and random, coefficients at every precision
 * and at the int16_t extremes.
 */
static int cmd_libguard(long iters, uint64_t seed)
{
    // the choice
    static int32_t mem[64];
    static int16_t cmem[64];
    struct Case {
        size_t buf_at, n, coef_at;
        uint32_t order;
        int ext_lo, ext_hi;  // the external range, as indices into mem (buf) or cmem + 1000 (coefs)
        bool fast;
    };
    const Case cases[] = {
        { 0, 32, 0, 8, 40, 64, true },           // both internal
        { 8, 32, 0, 8, 0, 64, false },           // samples external
        { 8, 32, 0, 8, 39, 64, false },          // the last sample external
        { 8, 32, 0, 8, 8, 9, false },            // the first sample external
        { 8, 32, 0, 8, 40, 64, true },           // the range starts just past the samples
        { 0, 32, 0, 8, 1000, 1064, false },      // coefficients external
        { 0, 32, 4, 8, 1011, 1012, false },      // the last coefficient external
        { 0, 32, 4, 8, 1012, 1064, true },       // the range starts just past the coefficients
        { 0, 0, 0, 0, 0, 64, true },             // nothing touched
        { 0, 0, 0, 8, 0, 64, true },             // no samples, coefficients internal
        { 0, 5, 0, 0, 1000, 1064, true },        // no coefficients read
    };
    for (const Case &k : cases) {
        auto addr = [](int i) -> const void * {
            return i >= 1000 ? static_cast<const void *>(cmem + (i - 1000)) : static_cast<const void *>(mem + i);
        };
        g_ext_lo = addr(k.ext_lo);
        g_ext_hi = addr(k.ext_hi);
        g_fast_calls = g_safe_calls = 0;
        const bool ran = fs_libguard_restore(mem + k.buf_at, k.n, cmem + k.coef_at, k.order, 3, fake_ext, fake_fast,
                                             fake_safe);
        CHECK(ran == k.fast && g_fast_calls == (k.fast ? 1 : 0) && g_safe_calls == (k.fast ? 0 : 1),
              "libguard choice: buf %zu+%zu coefs %zu+%u ext [%d,%d): %s, expected %s", k.buf_at, k.n, k.coef_at,
              k.order, k.ext_lo, k.ext_hi, ran ? "assembly" : "C", k.fast ? "assembly" : "C");
    }

    // the C forms
    uint64_t st = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    auto rnd = [&st](uint64_t n) {
        st ^= st << 13;
        st ^= st >> 7;
        st ^= st << 17;
        return n ? st % n : 0;
    };
    long took32 = 0, took64 = 0;
    std::vector<int32_t> lib, c32, c64, w32, w64;
    for (long it = 0; it < iters; it++) {
        const uint32_t order = static_cast<uint32_t>(rnd(33));
        const int32_t shift = static_cast<int32_t>(rnd(4) ? rnd(16) : rnd(32));
        const uint32_t bps = 4 + static_cast<uint32_t>(rnd(29));    // 4..32
        const uint32_t prec = 1 + static_cast<uint32_t>(rnd(15));
        const int mode = static_cast<int>(rnd(6));
        int16_t cf[32];
        for (uint32_t j = 0; j < order; j++) {
            const int32_t lo = -(1 << (prec - 1)), hi = (1 << (prec - 1)) - 1;
            int32_t v;
            switch (mode) {
            case 0: v = hi; break;
            case 1: v = lo; break;
            case 2: v = (j & 1) ? 32767 : -32768; break;
            default: v = lo + static_cast<int32_t>(rnd(static_cast<uint64_t>(hi - lo + 1))); break;
            }
            cf[j] = static_cast<int16_t>(v);
        }
        const size_t n = order + rnd(300);
        const int64_t full = int64_t{1} << (bps - 1);
        lib.resize(n);
        for (size_t i = 0; i < n; i++) {
            int64_t v;
            if (i < order || rnd(8) == 0) {
                v = rnd(3) ? (rnd(2) ? full - 1 : -full)
                           : static_cast<int64_t>(rnd(static_cast<uint64_t>(2 * full))) - full;
            } else if (rnd(40) == 0) {
                v = static_cast<int32_t>(static_cast<uint32_t>(rnd(1ull << 32)));
            } else {
                v = static_cast<int64_t>(rnd(static_cast<uint64_t>(full / 4 + 1))) - full / 8;
            }
            lib[i] = static_cast<int32_t>(v);
        }
        c32 = lib;
        c64 = lib;
        w32 = lib;
        w64 = lib;
        const bool is32 = lib_takes_32bit(bps, cf, order, shift);
        micro_flac::restore_lpc(lib.data(), n, bps, cf, order, shift);
        fs_libguard_restore32_c(c32.data(), n, cf, order, shift);
        fs_libguard_restore64_c(c64.data(), n, cf, order, shift);
        restore32_ref(w32.data(), n, cf, order, shift);
        restore_ref(w64.data(), n, cf, order, shift);
        CHECK(c32 == w32, "libguard %ld: 32-bit C form differs from the wrap-around (order %u shift %d bps %u)", it,
              order, shift, bps);
        CHECK(c64 == w64, "libguard %ld: 64-bit C form differs from the exact sum (order %u shift %d bps %u)", it,
              order, shift, bps);
        if (is32) {
            CHECK(c32 == lib, "libguard %ld: 32-bit C form differs from the library (order %u shift %d bps %u)", it,
                  order, shift, bps);
            took32++;
        } else {
            CHECK(c64 == lib, "libguard %ld: 64-bit C form differs from the library (order %u shift %d bps %u)", it,
                  order, shift, bps);
            took64++;
        }
        if (g_fail) {
            return 1;
        }
    }
    std::printf("libguard: %ld calls where the library takes 32-bit arithmetic, %ld where it takes 64-bit\n", took32,
                took64);
    CHECK(took32 > 0 && took64 > 0, "both of the library's paths must occur");
    return g_fail ? 1 : 0;
}

static int cmd_fallback()
{
    int n = 0;
    for (unsigned ch : { 3u, 4u, 6u, 8u }) {
        std::vector<int32_t> pcm;
        synth(pcm, 20000, ch, 16, ch);
        std::vector<uint8_t> s = lib_encode(pcm, ch, 16, 48000, LEVELS[2]);
        CHECK(!s.empty(), "encoder refused %u channels", ch);
        if (s.empty()) {
            continue;
        }
        std::vector<uint8_t> expect;
        pack_expected(expect, pcm.data(), pcm.size(), 16);
        Dispatch d;
        size_t pos = d.begin(s.data(), s.size());
        CHECK(!d.sd_open, "stream decoder opened for %u channels", ch);
        const auto &si = d.lib.get_stream_info();
        size_t out_n = static_cast<size_t>(si.max_block_size()) * ch * 2;
        std::vector<uint8_t> o(out_n), all;
        while (pos < s.size()) {
            size_t c = 0, k = 0;
            if (d.decode(s.data() + pos, s.size() - pos, o.data(), out_n, c, k) != micro_flac::FLAC_DECODER_SUCCESS) {
                break;
            }
            all.insert(all.end(), o.begin(), o.begin() + static_cast<long>(k * 2));
            pos += c;
        }
        CHECK(all == expect, "%u channels: the library's output differs from the signal", ch);
        CHECK(d.by_stream == 0 && d.by_lib > 0, "%u channels: %zu frames by the stream decoder", ch, d.by_stream);
        n++;
    }
    /* a stream outside the format range the stream decoder accepts */
    flac_stream_format_t f = { 48000, 2, 4, 4096 };
    CHECK(!flac_stream_format_supported(&f), "4-bit stream accepted");
    std::printf("fallback: %d multichannel streams decoded by the library\n", n);
    return g_fail ? 1 : 0;
}

/* --- host timing ------------------------------------------------------------------------------ */

/* How much of the first channel's residuals a store of `values` holds (counts of the profile build). */
static int cmd_storefit(const char *path, uint32_t values)
{
    std::vector<uint8_t> data = read_file(path);
    FLACDecoder lib;
    size_t pos = open_lib(lib, data.data(), data.size(), false);
    flac_stream_format_t f = format_of(lib);
    flac_stream_config_t cfg = { 256, values };
    std::vector<uint64_t> scratch(flac_stream_scratch_bytes_cfg(&f, &cfg) / 8 + 1);
    flac_stream_t d;
    if (!flac_stream_open_cfg(&d, &f, &cfg, scratch.data(), scratch.size() * 8, false)) {
        return 1;
    }
    std::vector<uint8_t> o(static_cast<size_t>(f.max_block_size) * f.channels * 4);
    std::memset(&flac_stream_prof, 0, sizeof(flac_stream_prof));
    uint64_t stored = 0, esc = 0;
    while (pos < data.size()) {
        size_t c = 0, s = 0;
        if (flac_stream_decode(&d, data.data() + pos, data.size() - pos, o.data(), o.size(), &c, &s) != FLAC_STREAM_OK) {
            break;
        }
        stored += d.store.n;
        esc += d.store.n_esc;
        pos += c;
    }
    const flac_stream_prof_t &p = flac_stream_prof;
    std::printf("storefit %s store=%u: frames %u, with store %u, not whole %u, first-channel residuals %llu, "
                "stored %llu (%.1f%%), wide %llu (%.2f%% of stored)\n",
                path, values, p.frames, p.stored_frames, p.store_full, (unsigned long long)p.skim_codes,
                (unsigned long long)stored, p.skim_codes ? 100.0 * stored / p.skim_codes : 0.0,
                (unsigned long long)esc, stored ? 100.0 * esc / stored : 0.0);
    return 0;
}

static int cmd_bench(const char *path)
{
    std::vector<uint8_t> data = read_file(path);
    for (uint32_t w : { 64u, 256u, 1024u }) {
        for (int which = 0; which < 3; which++) {
            if (which == 0 && w != 64) {
                continue;
            }
            FLACDecoder lib;
            size_t start = open_lib(lib, data.data(), data.size(), false);
            flac_stream_format_t f = format_of(lib);
            StreamDec sd;
            sd.open(f, w, false, which == 2 ? 1 : 0);
            size_t out_n = static_cast<size_t>(f.max_block_size) * f.channels * ((f.bits_per_sample + 7) / 8);
            std::vector<uint8_t> o(out_n);
            auto t0 = std::chrono::steady_clock::now();
            size_t pos = start;
            while (pos < data.size()) {
                size_t c = 0, s = 0;
                if (which == 0) {
                    if (lib.decode(data.data() + pos, data.size() - pos, o.data(), out_n, c, s) !=
                        micro_flac::FLAC_DECODER_SUCCESS) {
                        break;
                    }
                } else if (flac_stream_decode(&sd.d, data.data() + pos, data.size() - pos, o.data(), out_n, &c, &s) !=
                           FLAC_STREAM_OK) {
                    break;
                }
                pos += c;
            }
            double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            std::printf("bench %s %s window %u: %.1f MB/s of input\n", path,
                        which == 0 ? "library" : (which == 1 ? "stream" : "stream+store"),
                        which ? w : 0, static_cast<double>(pos - start) / sec / 1e6);
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: see the head of test_flac_stream.cpp\n");
        return 2;
    }
    std::string c = argv[1];
    if (c == "crafted" && argc >= 4) {
        return cmd_crafted(std::atoi(argv[2]), std::strtoull(argv[3], nullptr, 0), argc > 4 ? argv[4] : nullptr);
    }
    if (c == "encoder") {
        return cmd_encoder(argc > 2 ? argv[2] : nullptr);
    }
    if (c == "file" && argc >= 3) {
        return cmd_file(argv[2], argc > 3 && std::string(argv[3]) == "crc");
    }
    if (c == "fmt" && argc >= 3) {
        return cmd_fmt(argv[2]);
    }
    if (c == "pipe" && argc >= 3) {
        return cmd_pipe(argv[2]);
    }
    if (c == "trunc" && argc >= 4) {
        return cmd_trunc(argv[2], std::atoi(argv[3]));
    }
    if (c == "fuzz" && argc >= 5) {
        return cmd_fuzz(argv[2], std::atol(argv[3]), std::strtoull(argv[4], nullptr, 0));
    }
    if (c == "fallback") {
        return cmd_fallback();
    }
    if (c == "lpc" && argc >= 4) {
        return cmd_lpc(std::atol(argv[2]), std::strtoull(argv[3], nullptr, 0));
    }
    if (c == "libguard" && argc >= 4) {
        return cmd_libguard(std::atol(argv[2]), std::strtoull(argv[3], nullptr, 0));
    }
    if (c == "storefit" && argc >= 4) {
        return cmd_storefit(argv[2], static_cast<uint32_t>(std::atoi(argv[3])));
    }
    if (c == "bench" && argc >= 3) {
        return cmd_bench(argv[2]);
    }
    std::fprintf(stderr, "unknown command\n");
    return 2;
}
