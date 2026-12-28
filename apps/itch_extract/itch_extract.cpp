// Resumable extraction of per-symbol ITCH files from a full-day gzip file.
//
//   itch_extract DAY.NASDAQ_ITCH50.gz OUTDIR AAPL,MSFT,... [--budget-s 150]
//
// Runs for at most --budget-s seconds, then stops at the next deflate block boundary and writes a
// checkpoint (OUTDIR/.checkpoint): the compressed offset, the bit position inside that byte, the last
// 32 KB of decompressed output (the deflate dictionary), any partial ITCH message and the symbol map.
// Run the same command again to continue. Exit code 0 = finished, 2 = more to do, 1 = error.
// The checkpoint technique is zlib's own (examples/zran.c): raw inflate + inflatePrime + inflateSetDictionary.
#include <zlib.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kWindow = 32768;
constexpr std::size_t kInChunk = 1 << 20;
constexpr std::size_t kOutChunk = 1 << 20;
constexpr std::uint32_t kMagic = 0x51415845;  // "QAXE"

struct Checkpoint {
    std::int64_t in_offset{0};   // compressed bytes consumed, from the start of the file
    int bits{0};                 // unused bits in the byte before in_offset
    std::vector<std::uint8_t> window;  // last 32 KB of output
    std::vector<std::uint8_t> carry;   // partial ITCH message
    std::vector<std::uint16_t> locates;  // per requested symbol, 0 = not seen yet
    std::uint64_t messages{0};
    std::uint64_t routed{0};
};

bool save(const fs::path& p, const Checkpoint& c) {
    const fs::path tmp = p.string() + ".tmp";
    std::FILE* f = std::fopen(tmp.string().c_str(), "wb");
    if (!f) return false;
    auto w = [&](const void* d, std::size_t n) { std::fwrite(d, 1, n, f); };
    const std::uint32_t magic = kMagic;
    const std::uint64_t wn = c.window.size(), cn = c.carry.size(), ln = c.locates.size();
    w(&magic, 4); w(&c.in_offset, 8); w(&c.bits, 4); w(&c.messages, 8); w(&c.routed, 8);
    w(&wn, 8); w(c.window.data(), wn); w(&cn, 8); w(c.carry.data(), cn); w(&ln, 8); w(c.locates.data(), ln * 2);
    const bool ok = std::fclose(f) == 0;
    std::error_code ec;
    if (ok) fs::rename(tmp, p, ec);
    return ok && !ec;
}

bool load(const fs::path& p, Checkpoint& c) {
    std::FILE* f = std::fopen(p.string().c_str(), "rb");
    if (!f) return false;
    auto r = [&](void* d, std::size_t n) { return std::fread(d, 1, n, f) == n; };
    std::uint32_t magic = 0;
    std::uint64_t wn = 0, cn = 0, ln = 0;
    bool ok = r(&magic, 4) && magic == kMagic && r(&c.in_offset, 8) && r(&c.bits, 4) && r(&c.messages, 8) && r(&c.routed, 8) && r(&wn, 8);
    if (ok) { c.window.resize(wn); ok = r(c.window.data(), wn) && r(&cn, 8); }
    if (ok) { c.carry.resize(cn); ok = r(c.carry.data(), cn) && r(&ln, 8); }
    if (ok) { c.locates.resize(ln); ok = r(c.locates.data(), ln * 2); }
    std::fclose(f);
    return ok;
}

std::uint16_t be16(const std::uint8_t* p) { return static_cast<std::uint16_t>((p[0] << 8) | p[1]); }

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: itch_extract DAY.gz OUTDIR SYM1,SYM2,... [--budget-s 150]\n");
        return 1;
    }
    const std::string in_path = argv[1];
    const fs::path out_dir = argv[2];
    std::vector<std::string> syms;
    { std::stringstream ss(argv[3]); for (std::string t; std::getline(ss, t, ',');) if (!t.empty()) syms.push_back(t); }
    double budget_s = 150;
    for (int i = 4; i + 1 < argc; i += 2) if (std::string(argv[i]) == "--budget-s") budget_s = std::stod(argv[i + 1]);

    fs::create_directories(out_dir);
    const fs::path ckpt_path = out_dir / ".checkpoint";
    Checkpoint ck;
    const bool resuming = load(ckpt_path, ck);
    if (!resuming) ck.locates.assign(syms.size(), 0);
    if (ck.locates.size() != syms.size()) { std::fprintf(stderr, "checkpoint was made for a different symbol list\n"); return 1; }

    std::vector<std::string> padded(syms.size());
    std::vector<std::FILE*> outs(syms.size());
    std::vector<std::int16_t> by_locate(65536, -1);
    for (std::size_t i = 0; i < syms.size(); ++i) {
        padded[i] = syms[i];
        padded[i].resize(8, ' ');
        outs[i] = std::fopen((out_dir / (syms[i] + "_ITCH50.bin")).string().c_str(), resuming ? "ab" : "wb");
        if (!outs[i]) { std::fprintf(stderr, "cannot open output for %s\n", syms[i].c_str()); return 1; }
        if (ck.locates[i] != 0) by_locate[ck.locates[i]] = static_cast<std::int16_t>(i);
    }

    std::FILE* in = std::fopen(in_path.c_str(), "rb");
    if (!in) { std::fprintf(stderr, "cannot open %s\n", in_path.c_str()); return 1; }

    z_stream strm{};
    if (!resuming) {
        if (inflateInit2(&strm, 15 + 32) != Z_OK) return 1;  // gzip header handled by zlib
    } else {
        if (inflateInit2(&strm, -15) != Z_OK) return 1;      // raw deflate from the checkpoint
        // 64-bit seek: full-day files are larger than 2 GB.
#if defined(_WIN32)
        const int sk = _fseeki64(in, ck.in_offset - (ck.bits ? 1 : 0), SEEK_SET);
#else
        const int sk = fseeko(in, static_cast<off_t>(ck.in_offset - (ck.bits ? 1 : 0)), SEEK_SET);
#endif
        if (sk != 0) { std::fprintf(stderr, "seek failed\n"); return 1; }
        if (ck.bits) {
            const int c = std::getc(in);
            inflatePrime(&strm, ck.bits, c >> (8 - ck.bits));
        }
        inflateSetDictionary(&strm, ck.window.data(), static_cast<uInt>(ck.window.size()));
    }

    std::vector<std::uint8_t> inbuf(kInChunk), outbuf(kOutChunk);
    std::vector<std::uint8_t> window(ck.window);   // last 32 KB of output, maintained continuously
    std::vector<std::uint8_t> work(ck.carry);      // carry + new output, parsed into messages
    std::int64_t file_pos = ck.in_offset;          // absolute offset just after the compressed bytes read so far

    const auto t0 = std::chrono::steady_clock::now();
    auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };

    auto process = [&](const std::uint8_t* data, std::size_t n) {
        // sliding dictionary window
        if (n >= kWindow) window.assign(data + n - kWindow, data + n);
        else {
            window.insert(window.end(), data, data + n);
            if (window.size() > kWindow) window.erase(window.begin(), window.end() - static_cast<std::ptrdiff_t>(kWindow));
        }
        work.insert(work.end(), data, data + n);
        std::size_t off = 0;
        while (off + 2 <= work.size()) {
            const std::size_t len = be16(work.data() + off);
            if (off + 2 + len > work.size()) break;
            const std::uint8_t* m = work.data() + off + 2;
            ++ck.messages;
            if (len >= 11) {
                const std::uint16_t loc = be16(m + 1);
                if (m[0] == 'R' && len >= 39) {
                    for (std::size_t i = 0; i < syms.size(); ++i)
                        if (std::memcmp(m + 11, padded[i].data(), 8) == 0) { ck.locates[i] = loc; by_locate[loc] = static_cast<std::int16_t>(i); }
                }
                const std::int16_t idx = loc == 0 ? -1 : by_locate[loc];
                if (idx >= 0) { std::fwrite(work.data() + off, 1, 2 + len, outs[static_cast<std::size_t>(idx)]); ++ck.routed; }
            }
            off += 2 + len;
        }
        work.erase(work.begin(), work.begin() + static_cast<std::ptrdiff_t>(off));
    };

    int status = 2;
    bool done = false;
    while (!done) {
        const std::size_t got = std::fread(inbuf.data(), 1, kInChunk, in);
        if (got == 0) { status = 0; break; }
        file_pos += static_cast<std::int64_t>(got);
        strm.next_in = inbuf.data();
        strm.avail_in = static_cast<uInt>(got);
        while (strm.avail_in > 0) {
            strm.next_out = outbuf.data();
            strm.avail_out = static_cast<uInt>(kOutChunk);
            const int ret = inflate(&strm, Z_BLOCK);
            if (ret != Z_OK && ret != Z_STREAM_END && ret != Z_BUF_ERROR) {
                std::fprintf(stderr, "inflate error %d at compressed offset ~%lld\n", ret, (long long)(file_pos - strm.avail_in));
                return 1;
            }
            process(outbuf.data(), kOutChunk - strm.avail_out);
            if (ret == Z_STREAM_END) { status = 0; done = true; break; }
            // At a block boundary (not after the last block) and out of time: checkpoint and stop.
            if ((strm.data_type & 128) && !(strm.data_type & 64) && window.size() == kWindow && elapsed() > budget_s) {
                ck.in_offset = file_pos - static_cast<std::int64_t>(strm.avail_in);
                ck.bits = strm.data_type & 7;
                ck.window = window;
                ck.carry = work;
                for (auto* f : outs) std::fflush(f);
                if (!save(ckpt_path, ck)) { std::fprintf(stderr, "cannot write checkpoint\n"); return 1; }
                status = 2;
                done = true;
                break;
            }
            if (ret == Z_BUF_ERROR && strm.avail_out != 0) break;  // needs more input
        }
    }
    inflateEnd(&strm);
    std::fclose(in);
    for (auto* f : outs) std::fclose(f);
    if (status == 0) {
        std::error_code ec;
        fs::remove(ckpt_path, ec);
    }
    std::fprintf(stderr, "%s: %llu messages so far, %llu routed, %.0fs this run\n", status == 0 ? "finished" : "paused",
                 (unsigned long long)ck.messages, (unsigned long long)ck.routed, elapsed());
    for (std::size_t i = 0; i < syms.size(); ++i)
        if (status == 0 && ck.locates[i] == 0) std::fprintf(stderr, "warning: %s not in the stock directory\n", syms[i].c_str());
    return status;
}
