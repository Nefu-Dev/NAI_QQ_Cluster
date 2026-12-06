// ============================================================================
// cache.h — TokenCache (binary token-stream persistence)
// ----------------------------------------------------------------------------
// The packed two-line text (persona + summary + turns) is encoded into a
// compact local binary token stream for cheap storage and fast restore.
//
// Encoding format (little-endian):
//   magic "NAI2" | u32 entry_count
//   per entry: u8 kind | u8 marker_len | marker bytes | u32 content_len | content bytes
//   followed by u32 summary_len | summary bytes | u32 persona_len | persona bytes
//
// Rule: the cache stores the PACKED two-line text; before every API call the
// stored stream is DECODED back into two-line text (see SessionStore::to_two_line()).
// ============================================================================
#ifndef NAI_CACHE_H
#define NAI_CACHE_H

#include <cstdint>
#include <string>
#include <vector>

#include "format.h"

namespace nai {

struct SessionSnapshot {
    std::string persona;
    std::string summary;
    std::vector<TwoLineEntry> turns;

    // Encode the snapshot to the packed two-line text.
    std::string to_two_line() const;
    size_t token_cost() const;
};

class TokenCache {
public:
    // Binary encode a snapshot. Returns bytes.
    static std::vector<uint8_t> encode(const SessionSnapshot& snap);

    // Binary decode bytes into a snapshot. Returns false on malformed input.
    static bool decode(const std::vector<uint8_t>& bytes, SessionSnapshot& out);

    // Save / load snapshot to a local cache file.
    static bool save_file(const std::string& path, const SessionSnapshot& snap);
    static bool load_file(const std::string& path, SessionSnapshot& out);
};

} // namespace nai
#endif // NAI_CACHE_H
