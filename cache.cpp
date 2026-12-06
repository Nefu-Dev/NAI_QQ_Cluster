// ============================================================================
// cache.cpp — TokenCache binary (de)serialization
// ============================================================================
#include "cache.h"
#include "tokens.h"
#include "utils.h"

#include <cstring>
#include <fstream>

namespace nai {

static constexpr const char kMagic[5] = "NAI2";

static void put_u8(std::vector<uint8_t>& b, uint8_t v) { b.push_back(v); }
static void put_u32(std::vector<uint8_t>& b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
}
static void put_str(std::vector<uint8_t>& b, const std::string& s) {
    put_u32(b, static_cast<uint32_t>(s.size()));
    b.insert(b.end(), s.begin(), s.end());
}

struct Reader {
    const std::vector<uint8_t>& b;
    size_t pos = 0;
    explicit Reader(const std::vector<uint8_t>& bytes) : b(bytes) {}
    bool get_u8(uint8_t& v) {
        if (pos + 1 > b.size()) return false;
        v = b[pos++];
        return true;
    }
    bool get_u32(uint32_t& v) {
        if (pos + 4 > b.size()) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(b[pos++]) << (8 * i);
        return true;
    }
    bool get_str(std::string& s) {
        uint32_t len = 0;
        if (!get_u32(len)) return false;
        if (pos + len > b.size()) return false;
        s.assign(reinterpret_cast<const char*>(&b[pos]), len);
        pos += len;
        return true;
    }
};

std::string SessionSnapshot::to_two_line() const {
    return TwoLineFormatter::build_context(persona, summary, turns);
}

size_t SessionSnapshot::token_cost() const {
    return TokenEstimator::estimate(to_two_line());
}

std::vector<uint8_t> TokenCache::encode(const SessionSnapshot& snap) {
    std::vector<uint8_t> b;
    b.reserve(4096);
    b.insert(b.end(), kMagic, kMagic + 4);
    put_u32(b, static_cast<uint32_t>(snap.turns.size()));
    for (const auto& e : snap.turns) {
        put_u8(b, static_cast<uint8_t>(e.kind));
        // marker up to 255 bytes
        put_u8(b, static_cast<uint8_t>(e.marker.size()));
        b.insert(b.end(), e.marker.begin(), e.marker.end());
        put_str(b, e.content);
    }
    put_str(b, snap.summary);
    put_str(b, snap.persona);
    return b;
}

bool TokenCache::decode(const std::vector<uint8_t>& bytes, SessionSnapshot& out) {
    if (bytes.size() < 4 || std::memcmp(bytes.data(), kMagic, 4) != 0) return false;
    Reader r(bytes);
    r.pos = 4;
    uint32_t count = 0;
    if (!r.get_u32(count)) return false;
    out.turns.clear();
    out.turns.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t kind = 0, mlen = 0;
        if (!r.get_u8(kind) || !r.get_u8(mlen)) return false;
        if (r.pos + mlen > r.b.size()) return false;
        std::string marker(reinterpret_cast<const char*>(&r.b[r.pos]), mlen);
        r.pos += mlen;
        std::string content;
        if (!r.get_str(content)) return false;
        TwoLineEntry e;
        e.kind = static_cast<EntryKind>(kind);
        e.marker = marker;
        e.content = content;
        out.turns.push_back(std::move(e));
    }
    if (!r.get_str(out.summary)) return false;
    if (!r.get_str(out.persona)) return false;
    return true;
}

bool TokenCache::save_file(const std::string& path, const SessionSnapshot& snap) {
    std::vector<uint8_t> b = encode(snap);
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    return static_cast<bool>(ofs);
}

bool TokenCache::load_file(const std::string& path, SessionSnapshot& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return false;
    ifs.seekg(0, std::ios::end);
    std::streampos end = ifs.tellg();
    if (end <= 0) return false;
    std::vector<uint8_t> b(static_cast<size_t>(end));
    ifs.seekg(0, std::ios::beg);
    ifs.read(reinterpret_cast<char*>(b.data()), static_cast<std::streamsize>(b.size()));
    if (!ifs) return false;
    return decode(b, out);
}

} // namespace nai
