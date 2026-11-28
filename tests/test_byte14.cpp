// Extra byte och NIR i filer skrivna av ANDRA verktyg än vårt.
//
// Två prov per fil:
//
// 1. Läsningen. Filen öppnas med Reader och alla poster jämförs, via en
//    FNV-1a-summa, mot vad referensimplementationen packar upp — summan är
//    alltså inte vår egen utdata. Det fångar en avkodare som läser lagren från
//    fel ställe, vilket inte bara ger fel extra byte utan fel i hela posten.
//
// 2. Omkodningen. Filens enda chunk packas upp med våra avkodare och kodas om
//    direkt med våra kodare (Point14, RGB14, NIR och Byte14 genom
//    append_chunk_layers), utan skrivaren emellan. Resultatet ska vara
//    BYTE-IDENTISKT med filens egen chunk: varje lagerbeslut, kontextval och
//    modelluppdatering i samma ordning som i den kodare som skrev filen.
//
// Samma två filer skrivs genom LazWriter i test_las_writer.cpp, som prövar
// skrivarens väg dit; läsningen mot facit prövas bara här.
//
// Sist ett prov på att ett orimligt punktantal i filhuvudet ger ett fel ur
// open() och inte ett undantag.

#include "HLas.h"
#include "test_data.h"
#include "test_laz_helpers.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { printf("  FAIL: %s (line %d)\n", #expr, __LINE__); ++fails; } } while(0)

#ifdef HLAS_HAVE_LAZ
namespace {

struct EbFile {
    const char* path;
    uint8_t     format;
    uint64_t    count;
    uint16_t    record_length;
    uint16_t    extra;
    uint64_t    fnv;
};

int check_file(const EbFile& f) {
    int fails = 0;
    SKIP_IF_MISSING(f.path);

    HLas::Reader r;
    CHECK(r.open(f.path, HLas::Cache::Off) == HLas::Status::Ok);
    if (!r.is_open()) return fails;

    const auto& h = r.header();
    CHECK(h.point_format == f.format);
    CHECK(h.point_count == f.count);
    CHECK(h.point_record_length == f.record_length);
    CHECK(r.points().extra_bytes() == f.extra);
    if (h.point_count != f.count || h.point_record_length != f.record_length) return fails;

    // Posterna på heapen: 37805 × 41 byte ryms inte på en Windows-stack.
    std::vector<uint8_t> recs(static_cast<size_t>(f.count) * f.record_length);
    CHECK(r.read_points(0, f.count, recs.data()) == f.count);
    const uint64_t fnv = testdata::fnv1a64(recs.data(), recs.size());
    if (fnv != f.fnv) {
        printf("  FAIL: %s: FNV %016llx, facit %016llx\n", f.path,
               (unsigned long long)fnv, (unsigned long long)f.fnv);
        ++fails;
    }

    // Omkodningen.
    std::vector<uint8_t> raw;
    size_t chunk_at = 0, chunk_len = 0;
    if (!testdata::read_file(f.path, raw) || !testdata::single_chunk(raw, chunk_at, chunk_len)) {
        printf("  FAIL: %s: chunken gick inte att hitta i filen\n", f.path);
        return fails + 1;
    }
    const uint8_t* chunk = raw.data() + chunk_at;

    std::vector<uint8_t> ours;
    const bool ok = testdata::encode_layered_chunk(recs.data(), static_cast<uint32_t>(f.count),
                                                   f.record_length, f.format,
                                                   HLas::detail::laz::kItemVersion3, ours);
    CHECK(ok);
    if (!ok) return fails;

    if (ours.size() != chunk_len || std::memcmp(ours.data(), chunk, chunk_len) != 0) {
        size_t d = 0;
        while (d < ours.size() && d < chunk_len && ours[d] == chunk[d]) ++d;
        printf("  FAIL: %s: omkodad chunk %zu byte, filens %zu, första skillnad vid byte %zu\n",
               f.path, ours.size(), chunk_len, d);
        ++fails;
    } else {
        printf("  %s: %llu poster lika med facit, chunken omkodad byte-identiskt (%zu byte)\n",
               f.path, (unsigned long long)f.count, chunk_len);
    }
    return fails;
}

// Ett punktantal i filhuvudet som filen inte kan bära. Bufferten för de
// uppackade posterna dimensioneras efter antalet, och utan kontroll hade
// open() försökt allokera petabyte och kastat std::bad_alloc ut ur
// biblioteket. Antalet ska prövas mot chunkarna innan något allokeras, och
// felet komma tillbaka som ett Status.
//
// Tre antal: 2^47 (produkten med postlängden ryms i uint64 men inte i
// minnet), 2^63 (produkten spiller över uint64) och ett för många (rimligt,
// men chunken bär färre).
int check_implausible_count() {
    int fails = 0;
    SKIP_IF_MISSING(testdata::kEbF6);

    std::vector<uint8_t> good;
    if (!testdata::read_file(testdata::kEbF6, good) || good.size() < 255) {
        printf("  FAIL: %s gick inte att läsa\n", testdata::kEbF6);
        return 1;
    }
    uint64_t stored = 0;
    CHECK(testdata::get_at(good, 247, stored) && stored == testdata::kEbF6Count);

    const std::string path = testdata::tmp_path("hlas_implausible_count.laz");
    const uint64_t counts[] = { uint64_t(1) << 47, uint64_t(1) << 63,
                                testdata::kEbF6Count + 1 };
    for (const uint64_t count : counts) {
        std::vector<uint8_t> bad = good;
        std::memcpy(bad.data() + 247, &count, sizeof count);
        std::FILE* fp = testdata::fopen_utf8(path, "wb");
        CHECK(fp != nullptr);
        if (!fp) break;
        const bool written = std::fwrite(bad.data(), 1, bad.size(), fp) == bad.size();
        CHECK(std::fclose(fp) == 0 && written);

        HLas::Status st = HLas::Status::Ok;
        bool threw = false;
        HLas::Reader r;
        try {
            st = r.open(path.c_str(), HLas::Cache::Off);
        } catch (...) {
            threw = true;
        }
        if (threw || st != HLas::Status::CorruptFile || r.is_open() || r.last_error().empty()) {
            printf("  FAIL: punktantal %llu: %s, status %d\n", (unsigned long long)count,
                   threw ? "open() kastade" : "fel svar", static_cast<int>(st));
            ++fails;
        }
        r.close();
    }
    testdata::remove_utf8(path);
    if (fails == 0)
        printf("  orimligt punktantal: 2^47, 2^63 och ett för många ger CorruptFile utan undantag\n");
    return fails;
}

} // namespace
#endif // HLAS_HAVE_LAZ

int test_byte14_files() {
    int fails = 0;
    printf("test_byte14_files:\n");

#ifndef HLAS_HAVE_LAZ
    printf("  SKIP — byggt utan LAZ\n");
    return 0;
#else
    const EbFile files[] = {
        { testdata::kEbF6, 6, testdata::kEbF6Count, testdata::kEbF6RecLen,
          testdata::kEbF6Extra, testdata::kEbF6RecordFnv },
        { testdata::kEbF8, 8, testdata::kEbF8Count, testdata::kEbF8RecLen,
          testdata::kEbF8Extra, testdata::kEbF8RecordFnv },
    };
    for (const EbFile& f : files)
        fails += check_file(f);
    fails += check_implausible_count();
    return fails;
#endif
}
