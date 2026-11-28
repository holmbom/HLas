// Byggstenar för syntetiska COPC-filer i minnet: LAS 1.4-headern, copc
// info-VLR:n och hierarkiposterna. Varje prov lägger själv ut filen —
// var VLR:erna, noderna och hierarkin ligger och vad chunkarna bär — eftersom
// det är just det proven skiljer sig i.

#pragma once

#include "test_data.h"

#include <cstdint>
#include <cstring>
#include <vector>

namespace testdata {

// Skriver `v` vid `at`. Bufferten måste redan rymma det.
template <typename T>
void put_at(std::vector<uint8_t>& b, uint64_t at, T v) {
    std::memcpy(b.data() + at, &v, sizeof(T));
}

// Fälten i en syntetisk COPC-fils header. Punktformatet är alltid 6 med
// LAZ-biten satt.
struct CopcHeaderFields {
    uint32_t offset_to_points = 0;
    uint32_t num_vlrs         = 0;
    uint16_t record_length    = 30;
    double   scale            = 0.01;   // samma på alla tre axlar
    double   min_x = 0, max_x = 0;
    double   min_y = 0, max_y = 0;
    double   min_z = 0, max_z = 0;
    uint64_t point_count      = 0;
};

// LAS 1.4-headern, 375 byte från början av bufferten. Offset är noll.
inline void put_copc_header(std::vector<uint8_t>& b, const CopcHeaderFields& h) {
    std::memcpy(b.data(), "LASF", 4);
    b[24] = 1; b[25] = 4;
    put_at<uint16_t>(b, 94, 375);
    put_at<uint32_t>(b, 96, h.offset_to_points);
    put_at<uint32_t>(b, 100, h.num_vlrs);
    b[104] = 6 | 0x80;
    put_at<uint16_t>(b, 105, h.record_length);
    for (int a = 0; a < 3; ++a) put_at<double>(b, 131 + 8 * a, h.scale);
    put_at<double>(b, 179, h.max_x); put_at<double>(b, 187, h.min_x);
    put_at<double>(b, 195, h.max_y); put_at<double>(b, 203, h.min_y);
    put_at<double>(b, 211, h.max_z); put_at<double>(b, 219, h.min_z);
    put_at<uint64_t>(b, 247, h.point_count);
}

// copc info-VLR:n vid `at`: 54 byte huvud följt av 160 byte innehåll.
inline void put_copc_info(std::vector<uint8_t>& b, uint64_t at,
                          double center_x, double center_y, double center_z,
                          double halfsize, double spacing,
                          uint64_t hier_at, uint64_t hier_size) {
    std::memcpy(b.data() + at + 2, "copc", 4);
    put_at<uint16_t>(b, at + 18, kCopcInfoRecordId);
    put_at<uint16_t>(b, at + 20, kCopcInfoSize);
    const uint64_t info = at + 54;
    put_at<double>(b, info + 0,  center_x);
    put_at<double>(b, info + 8,  center_y);
    put_at<double>(b, info + 16, center_z);
    put_at<double>(b, info + 24, halfsize);
    put_at<double>(b, info + 32, spacing);
    put_at<uint64_t>(b, info + 40, hier_at);
    put_at<uint64_t>(b, info + 48, hier_size);
}

// En hierarkipost om 32 byte vid `at`: nodens nyckel, chunkens position och
// längd, och nodens punktantal.
inline void put_copc_entry(std::vector<uint8_t>& b, uint64_t at,
                           int32_t level, int32_t x, int32_t y, int32_t z,
                           uint64_t offset, int32_t byte_size, int32_t point_count) {
    put_at<int32_t>(b, at + 0,  level);
    put_at<int32_t>(b, at + 4,  x);
    put_at<int32_t>(b, at + 8,  y);
    put_at<int32_t>(b, at + 12, z);
    put_at<uint64_t>(b, at + 16, offset);
    put_at<int32_t>(b, at + 24, byte_size);
    put_at<int32_t>(b, at + 28, point_count);
}

} // namespace testdata
