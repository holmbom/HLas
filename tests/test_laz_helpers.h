// Delade hjälpare för proven som läser LAS/LAZ-filer byte för byte och kodar
// lagerindelade chunkar.
//
// Postens baslängd per punktformat är bibliotekets las_record_len() och
// "är det här Extra Bytes-VLR:en" är dess is_extra_bytes_vlr(), båda ur
// full_source.h — proven använder dem direkt i stället för egna kopior.

#pragma once

#include "test_data.h"
#include "full_source.h"   // las_record_len, is_extra_bytes_vlr

#ifdef HLAS_HAVE_LAZ
#include "laz/chunk_layers.h"
#include "laz/item_context.h"
#include "laz/point14_item.h"
#endif

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace testdata {

// Läser ett fält ur bufferten med gränskontroll. Filen kommer utifrån, och en
// trunkerad eller elak fil ska ge ett testfel och inte odefinierat beteende.
template <typename T>
bool get_at(const std::vector<uint8_t>& b, uint64_t off, T& out) {
    if (off > b.size() || b.size() - off < sizeof(T)) return false;
    std::memcpy(&out, b.data() + off, sizeof(T));
    return true;
}

// Hela filen till `out`. False om den inte gick att öppna eller läsa; en tom fil
// ger true och en tom vektor.
inline bool read_file(const std::string& path, std::vector<uint8_t>& out) {
    out.clear();
    std::FILE* f = fopen_utf8(path, "rb");
    if (!f) return false;
    std::vector<uint8_t> blk(1u << 16);
    size_t got;
    while ((got = std::fread(blk.data(), 1, blk.size(), f)) > 0)
        out.insert(out.end(), blk.begin(), blk.begin() + static_cast<std::ptrdiff_t>(got));
    const bool ok = std::ferror(f) == 0;
    std::fclose(f);
    return ok;
}

// Den enda chunken i en LAZ-fil med chunk-tabell: från punktdatan + 8
// (chunk-tabellens position) fram till chunk-tabellen. False om filen inte
// har precis en chunk eller om tabellen inte går ihop med filen.
inline bool single_chunk(const std::vector<uint8_t>& file, size_t& at, size_t& len) {
    uint32_t offset_to_points = 0;
    int64_t  table_pos = 0;
    uint32_t version = 1, num_chunks = 0;
    if (!get_at(file, 96, offset_to_points)) return false;
    if (!get_at(file, offset_to_points, table_pos)) return false;
    const uint64_t start = uint64_t(offset_to_points) + 8;
    if (table_pos < 0 || uint64_t(table_pos) < start) return false;
    const uint64_t tpos = uint64_t(table_pos);
    if (!get_at(file, tpos, version) || !get_at(file, tpos + 4, num_chunks)) return false;
    if (version != 0 || num_chunks != 1) return false;
    at  = static_cast<size_t>(start);
    len = static_cast<size_t>(tpos - start);
    return true;
}

#ifdef HLAS_HAVE_LAZ

// Kodarna för en lagerindelad chunk. Samlade så att ett prov kan återanvända
// samma objekt över flera chunkar och jämföra med färska.
struct LayeredEncoders {
    HLas::detail::laz::Point14Encoder p14;
    HLas::detail::laz::RGB14Encoder   rgb;
    HLas::detail::laz::Nir14Encoder   nir;
    HLas::detail::laz::Byte14Encoder  bytes;
};

// Kodar `count` poster i punktformat 6, 7 eller 8 som EN lagerindelad chunk i
// den form en fil bär den: seed-posten rå, punktantalet och sedan lagren.
// Itemen följer av formatet — Point14 alltid, RGB i 7 och 8, NIR i 8 — och det
// som är kvar av posten efter formatets baslängd är extra byte (Byte14). Alla
// items kodas i itemversion `version`, och de övriga itemen får kontexten ur
// item_context(), precis som i läsaren.
//
// False om formatet inte är lagerindelat, posten är kortare än formatet eller
// en kodare felade. `out` bär då högst seed-posten och punktantalet:
// append_chunk_layers skriver ingenting när något item felat.
inline bool encode_layered_chunk(const uint8_t* records, uint32_t count,
                                 uint16_t record_length, uint8_t format,
                                 uint16_t version, std::vector<uint8_t>& out,
                                 LayeredEncoders& enc) {
    using namespace HLas::detail::laz;
    out.clear();
    if (!records || count == 0 || format < 6 || format > 8) return false;
    const uint16_t base = HLas::detail::las_record_len(format);
    if (record_length < base) return false;
    const bool has_rgb = format >= 7, has_nir = format == 8;
    const uint16_t extra = static_cast<uint16_t>(record_length - base);

    const uint8_t* seed = records;
    const uint32_t seed_ctx = get_scanner_channel(seed);
    enc.p14.start_chunk_item(seed);
    if (has_rgb) enc.rgb.start_chunk(seed + 30, seed_ctx, version);
    if (has_nir) enc.nir.start_chunk(seed + 36, seed_ctx, version);
    if (extra)   enc.bytes.start_chunk(seed + base, extra, seed_ctx, version);
    for (uint32_t i = 1; i < count; ++i) {
        const uint8_t* p = records + static_cast<size_t>(i) * record_length;
        const uint32_t ctx = item_context(get_scanner_channel(p - record_length),
                                          get_scanner_channel(p), version);
        enc.p14.encode_item(p);
        if (has_rgb) enc.rgb.encode(ctx, p + 30);
        if (has_nir) enc.nir.encode(ctx, p + 36);
        if (extra)   enc.bytes.encode(ctx, p + base);
    }

    out.assign(seed, seed + record_length);
    put_u32_le(out, count);
    return append_chunk_layers(out, enc.p14, has_rgb ? &enc.rgb : nullptr,
                               extra ? &enc.bytes : nullptr,
                               has_nir ? &enc.nir : nullptr);
}

// Samma sak med färska kodare. De ligger på heapen: Windows-stacken är 1 MB.
inline bool encode_layered_chunk(const uint8_t* records, uint32_t count,
                                 uint16_t record_length, uint8_t format,
                                 uint16_t version, std::vector<uint8_t>& out) {
    const auto enc = std::make_unique<LayeredEncoders>();
    return encode_layered_chunk(records, count, record_length, format, version, out, *enc);
}

#endif // HLAS_HAVE_LAZ

} // namespace testdata
