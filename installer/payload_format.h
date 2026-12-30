#pragma once

#include <cstddef>
#include <cstdint>

namespace obslite::pack {

inline constexpr char kMagic[8] = {'O', 'B', 'S', 'L', 'P', 'A', 'C', 'K'};
inline constexpr uint32_t kFormatVersion = 1;

#pragma pack(push, 1)
struct ArchiveHeader {
    char magic[8];
    uint32_t version;
    uint32_t fileCount;
};

struct FileEntryHeader {
    char name[64];
    uint32_t size;
    uint32_t crc32;
};
#pragma pack(pop)

inline uint32_t ComputeCrc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = static_cast<uint32_t>(-(static_cast<int32_t>(crc & 1u)));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

} // namespace obslite::pack
