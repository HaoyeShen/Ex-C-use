#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace wpin::inflate {

namespace detail {

struct BitReader {
    const uint8_t* data;
    size_t size;
    size_t pos = 0;
    uint32_t bits = 0;
    int count = 0;

    bool ensure(int n) {
        while (count < n) {
            if (pos >= size) return false;
            bits |= static_cast<uint32_t>(data[pos++]) << count;
            count += 8;
        }
        return true;
    }

    bool read(int n, uint32_t& out) {
        if (n == 0) { out = 0; return true; }
        if (!ensure(n)) return false;
        out = bits & ((1u << n) - 1u);
        bits >>= n;
        count -= n;
        return true;
    }

    void align_byte() {
        const int drop = count & 7;
        bits >>= drop;
        count -= drop;
    }
};

struct HuffTable {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> count{};
    std::vector<int> symbols;

    bool build(const int* lengths, int num_syms) {
        count.fill(0);
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] < 0 || lengths[i] > kMaxBits) return false;
            ++count[lengths[i]];
        }
        if (count[0] == num_syms) {
            symbols.clear();
            return true;
        }
        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false;
        }
        std::array<int, kMaxBits + 1> offsets{};
        for (int len = 1; len < kMaxBits; ++len) offsets[len + 1] = offsets[len] + count[len];
        symbols.assign(static_cast<size_t>(num_syms), 0);
        for (int sym = 0; sym < num_syms; ++sym) {
            if (lengths[sym] != 0) symbols[static_cast<size_t>(offsets[lengths[sym]]++)] = sym;
        }
        return true;
    }

    bool decode(BitReader& br, int& out) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            uint32_t bit = 0;
            if (!br.read(1, bit)) return false;
            code |= static_cast<int>(bit);
            const int c = count[len];
            if (code - c < first) {
                const size_t idx = static_cast<size_t>(index + (code - first));
                if (idx >= symbols.size()) return false;
                out = symbols[idx];
                return true;
            }
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        return false;
    }
};

inline bool inflate_codes(BitReader& br, const HuffTable& litlen, const HuffTable& dist,
                          std::vector<uint8_t>& out, size_t max_out) {
    static constexpr int kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static constexpr int kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static constexpr int kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static constexpr int kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    while (true) {
        int sym = 0;
        if (!litlen.decode(br, sym)) return false;
        if (sym < 256) {
            if (out.size() >= max_out) return false;
            out.push_back(static_cast<uint8_t>(sym));
        } else if (sym == 256) {
            return true;
        } else {
            const int lidx = sym - 257;
            if (lidx < 0 || lidx >= 29) return false;
            uint32_t extra = 0;
            if (!br.read(kLenExtra[lidx], extra)) return false;
            const size_t length = static_cast<size_t>(kLenBase[lidx] + static_cast<int>(extra));
            int dsym = 0;
            if (!dist.decode(br, dsym) || dsym < 0 || dsym >= 30) return false;
            uint32_t dextra = 0;
            if (!br.read(kDistExtra[dsym], dextra)) return false;
            const size_t distance = static_cast<size_t>(kDistBase[dsym] + static_cast<int>(dextra));
            if (distance == 0 || distance > out.size() || out.size() + length > max_out) return false;
            for (size_t i = 0; i < length; ++i) out.push_back(out[out.size() - distance]);
        }
    }
}

inline uint32_t adler32(const uint8_t* data, size_t size) {
    uint32_t a = 1, b = 0;
    constexpr uint32_t kMod = 65521u;
    for (size_t i = 0; i < size; ++i) {
        a = (a + data[i]) % kMod;
        b = (b + a) % kMod;
    }
    return (b << 16) | a;
}

}  // namespace detail

inline bool decompress_zlib(const uint8_t* src, size_t src_size, size_t expected_size,
                            std::vector<uint8_t>& out) {
    if (!src || src_size < 6 || expected_size > (256u << 20)) return false;
    const uint8_t cmf = src[0], flg = src[1];
    if ((cmf & 0x0Fu) != 8u || (cmf >> 4) > 7u || (((uint16_t(cmf) << 8) | flg) % 31u) != 0u || (flg & 0x20u))
        return false;

    detail::BitReader br{src + 2, src_size - 6};
    out.clear();
    out.reserve(expected_size);

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.read(1, bfinal) || !br.read(2, btype)) return false;
        if (btype == 0) {
            br.align_byte();
            if (br.pos + 4 > br.size) return false;
            const uint16_t len = static_cast<uint16_t>(br.data[br.pos]) |
                                 (static_cast<uint16_t>(br.data[br.pos + 1]) << 8);
            const uint16_t nlen = static_cast<uint16_t>(br.data[br.pos + 2]) |
                                  (static_cast<uint16_t>(br.data[br.pos + 3]) << 8);
            br.pos += 4;
            if (static_cast<uint16_t>(len ^ nlen) != 0xFFFFu || br.pos + len > br.size ||
                out.size() + len > expected_size) return false;
            out.insert(out.end(), br.data + br.pos, br.data + br.pos + len);
            br.pos += len;
        } else if (btype == 1) {
            int ll[288], dl[32];
            for (int i = 0; i <= 143; ++i) ll[i] = 8;
            for (int i = 144; i <= 255; ++i) ll[i] = 9;
            for (int i = 256; i <= 279; ++i) ll[i] = 7;
            for (int i = 280; i <= 287; ++i) ll[i] = 8;
            for (int i = 0; i < 32; ++i) dl[i] = 5;
            detail::HuffTable litlen, dist;
            if (!litlen.build(ll, 288) || !dist.build(dl, 32) ||
                !detail::inflate_codes(br, litlen, dist, out, expected_size)) return false;
        } else if (btype == 2) {
            static constexpr int kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            uint32_t hlit = 0, hdist = 0, hclen = 0;
            if (!br.read(5, hlit) || !br.read(5, hdist) || !br.read(4, hclen)) return false;
            const int nlen = static_cast<int>(hlit) + 257;
            const int ndist = static_cast<int>(hdist) + 1;
            const int ncode = static_cast<int>(hclen) + 4;
            if (nlen > 286 || ndist > 30) return false;
            int cl[19]{};
            for (int i = 0; i < ncode; ++i) {
                uint32_t v = 0;
                if (!br.read(3, v)) return false;
                cl[kOrder[i]] = static_cast<int>(v);
            }
            detail::HuffTable code_tbl;
            if (!code_tbl.build(cl, 19)) return false;
            int lengths[320]{};
            const int total = nlen + ndist;
            int idx = 0;
            while (idx < total) {
                int sym = 0;
                if (!code_tbl.decode(br, sym)) return false;
                if (sym < 16) {
                    lengths[idx++] = sym;
                } else {
                    int val = 0, rep = 0;
                    uint32_t extra = 0;
                    if (sym == 16) {
                        if (idx == 0 || !br.read(2, extra)) return false;
                        val = lengths[idx - 1];
                        rep = 3 + static_cast<int>(extra);
                    } else if (sym == 17) {
                        if (!br.read(3, extra)) return false;
                        rep = 3 + static_cast<int>(extra);
                    } else {
                        if (!br.read(7, extra)) return false;
                        rep = 11 + static_cast<int>(extra);
                    }
                    if (idx + rep > total) return false;
                    while (rep--) lengths[idx++] = val;
                }
            }
            detail::HuffTable litlen, dist;
            if (!litlen.build(lengths, nlen) || !dist.build(lengths + nlen, ndist) ||
                !detail::inflate_codes(br, litlen, dist, out, expected_size)) return false;
        } else {
            return false;
        }
    } while (!bfinal);

    if (out.size() != expected_size) return false;
    const uint8_t* tail = src + src_size - 4;
    const uint32_t expected_adler = (uint32_t(tail[0]) << 24) | (uint32_t(tail[1]) << 16) |
                                    (uint32_t(tail[2]) << 8) | uint32_t(tail[3]);
    return detail::adler32(out.data(), out.size()) == expected_adler;
}

}  // namespace wpin::inflate
