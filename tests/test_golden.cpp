// Gyllene vektorer: VÅR avkodare mot REFERENSENS kodare.
//
// Alla andra LAZ-test i sviten är rundgång — vi kodar, vi avkodar, vi jämför.
// Den formen kan inte upptäcka ett DELAT missförstånd, alltså när kodare och
// avkodare är eniga om något som ändå är fel. Precis den buggen fanns:
// readCorrector kortslöt på k >= bits_ i stället för k == 32, och vår egen
// rundgång var lycklig hela tiden.
//
// Bytena i golden_ref.h kommer ur referensen, som vi inte har skrivit. Klarar
// vår avkodare dem är enigheten inte längre intern.
//
// Fallen är kantfall som riktiga filer sällan har — extrema GPS-hopp,
// alla fyra scannerkanaler, klass över 31, retur 15 av 15, INT32_MIN i
// koordinaterna. Filen bevisar att vi klarar riktig data; de här bevisar att vi
// klarar det riktig data råkade sakna.

#include "golden_ref.h"
#include "golden_ref_eb.h"
#include "golden_ref_nir.h"
#include "golden_ref_v4.h"
#include "golden_ref_v1.h"

#ifdef HLAS_HAVE_LAZ
#include "laz/byte14.h"
#include "laz/byte14_encoder.h"
#include "laz/item_context.h"
#include "laz/nir14.h"
#include "laz/nir14_encoder.h"
#include "laz/point14.h"
#include "laz/point14_encoder.h"
#include "laz/rgb14.h"
#include "laz/rgb14_encoder.h"
#include "laz/chunk_layers.h"
#include "laz_reader.h"
#endif
#include "test_laz_helpers.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { printf("  FAIL: %s (line %d)\n", #expr, __LINE__); ++fails; } } while(0)

#ifdef HLAS_HAVE_LAZ
namespace {

using namespace HLas::detail::laz;

struct Case {
    const char*    name;
    const uint8_t* records;
    uint32_t       count;
    uint16_t       record_length;
    uint8_t        format;
    const uint8_t* chunk;
    size_t         chunk_len;
    // Itemversionen alla items i fallet är kodade i, 3 eller 4.
    uint16_t       version = kItemVersion3;

    // Itemen följer av punktformatet: Point14 alltid, RGB i format 7 och 8,
    // NIR i format 8, och det som är kvar av posten är extra byte (Byte14).
    bool     has_rgb() const { return format == 7 || format == 8; }
    bool     has_nir() const { return format == 8; }
    uint16_t base_length() const { return HLas::detail::las_record_len(format); }
    uint16_t extra() const { return static_cast<uint16_t>(record_length - base_length()); }
};

// Lagren i chunkens ordning: Point14:s nio, RGB, NIR, en per extra byte.
// För felutskrifterna — vilket LAGER som skiljer säger vad som är fel.
std::vector<std::string> layer_names(const Case& c) {
    std::vector<std::string> n = {"chan/ret/XY","Z","classification","flags",
                                  "intensity","scan_angle","user_data",
                                  "point_source","gps_time"};
    if (c.has_rgb()) n.push_back("RGB");
    if (c.has_nir()) n.push_back("NIR");
    for (uint16_t i = 0; i < c.extra(); ++i) n.push_back("extra byte " + std::to_string(i));
    return n;
}

// Packar upp en referenschunk med våra avkodare, i samma ordning som
// LazReader::decompress_chunk: alla lagerhuvuden först, sedan alla init_chunk,
// sedan punkterna. Ordningen är inte fri — lagren ligger efter varandra i
// strömmen och läses med en löpande pekare.
//
// `version` är den itemversion chunken avkodas som — normalt fallets egen.
bool decode_chunk(const Case& c, std::vector<uint8_t>& out, uint16_t version) {
    const bool has_rgb = c.has_rgb();
    const bool has_nir = c.has_nir();
    const uint16_t p14_size = 30;
    if (c.record_length < c.base_length()) return false;
    const uint16_t extra = c.extra();

    // Gränskontroller trots att indata är konstant och redan verifierad.
    // Avkodarnas read_chunk_sizes och init_chunk tar ingen slutpekare — de litar
    // på anroparen, precis som i LazReader::decompress_chunk. Skulle någon
    // redigera facit för hand ska det bli ett testfel, inte odefinierat beteende.
    const uint64_t hdr = uint64_t(c.record_length) + 4
                       + Point14Decoder::kChunkSizeHeaderBytes
                       + (has_rgb ? RGB14Decoder::kChunkSizeHeaderBytes : 0)
                       + (has_nir ? Nir14Decoder::kChunkSizeHeaderBytes : 0)
                       + byte14_size_header_bytes(extra);
    if (c.chunk_len < hdr) return false;

    // Seed-posten är punkt 0, rå och okodad.
    const uint8_t* seed = c.chunk;
    const uint8_t* ptr  = c.chunk + c.record_length;

    uint32_t n = 0;
    std::memcpy(&n, ptr, 4);
    ptr += 4;
    if (n != c.count) return false;

    Point14Decoder p14;
    p14.read_chunk_sizes(ptr);
    RGB14Decoder rgb;
    if (has_rgb) rgb.read_chunk_sizes(ptr);
    Nir14Decoder nir;
    if (has_nir) nir.read_chunk_sizes(ptr);
    Byte14Decoder bytes;
    if (extra) bytes.read_chunk_sizes(ptr, extra);

    // Lagerlängderna kommer också ur facit och måste rymmas i det som är kvar.
    const uint64_t payload = p14.declared_layer_bytes()
                           + (has_rgb ? rgb.declared_layer_bytes() : 0)
                           + (has_nir ? nir.declared_layer_bytes() : 0)
                           + (extra ? bytes.declared_layer_bytes() : 0);
    if (payload != c.chunk_len - hdr) return false;   // exakt, inte bara "ryms"

    const uint32_t ctx = (seed[15] >> 4) & 0x03;

    p14.init_chunk(ptr, seed);
    if (has_rgb) rgb.init_chunk(ptr, seed + p14_size, ctx, version);
    if (has_nir) nir.init_chunk(ptr, seed + p14_size + 6, ctx, version);
    if (extra)   bytes.init_chunk(ptr, seed + c.base_length(), ctx, version);

    // Kanalen följer Point14 från punkt till punkt; de övriga itemen får
    // item_context(), som i version 3 inte är kanalen rakt av.
    uint32_t channel = ctx;
    out.assign(static_cast<size_t>(n) * c.record_length, 0);
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t* dst = out.data() + static_cast<size_t>(i) * c.record_length;
        if (i == 0) { std::memcpy(dst, seed, c.record_length); continue; }
        const uint32_t prev = channel;
        p14.decompress(channel, dst);
        const uint32_t k = item_context(prev, channel, version);
        if (has_rgb) rgb.decompress(k, dst + p14_size);
        if (has_nir) nir.decompress(k, dst + p14_size + 6);
        if (extra)   bytes.decompress(k, dst + c.base_length());
    }
    return true;
}

// Alla fall, åt båda håll: avkodningen i test_golden och kodningen i
// test_golden_encode går över samma lista.
//
// Version 4-fallen är kodade av referensens version 4-kodare. `cross_differs`
// är satt för de fall där referensens version 3-läsare ger FEL poster ur
// samma chunk — där har skillnaden mellan versionerna tänder.
struct GoldenCase {
    Case c;
    bool cross_differs = false;
};

const std::vector<GoldenCase>& golden_cases() {
    using namespace testdata::golden;
#define CASE(N) GoldenCase{ Case{ #N, k##N##_Records, k##N##_Count, k##N##_RecordLength, \
                                  k##N##_Format, k##N##_Chunk, sizeof(k##N##_Chunk) } }
#define CASE4(N, D) GoldenCase{ Case{ #N, k##N##_Records, k##N##_Count, k##N##_RecordLength, \
                                      k##N##_Format, k##N##_Chunk, sizeof(k##N##_Chunk), \
                                      kItemVersion4 }, D }
    static const std::vector<GoldenCase> cases = {
        CASE(Synth_gps_jump),
        CASE(Synth_gps_repeat),
        CASE(Synth_channels),
        CASE(Synth_channels_seed),
        CASE(Synth_returns),
        CASE(Synth_highclass),
        CASE(Synth_flags),
        CASE(Synth_attrs),
        CASE(Synth_constant),
        CASE(Synth_extremes),
        CASE(Synth_rgb),
        CASE(Synth_rgb_channels),
        CASE(Synth_rgb_gray),
        CASE(Real),
        CASE(Eb18),
        CASE(Eb_const),
        CASE(Eb_partial),
        CASE(Eb_channels),
        CASE(Eb_channels_seed),
        CASE(Eb_rgb),
        CASE(Eb1),
        CASE(Eb_channel_returns),
        CASE(Nir),
        CASE(Nir_low),
        CASE(Nir_high),
        CASE(Nir_mixed),
        CASE(Nir_const),
        CASE(Nir_rgb_const),
        CASE(Nir_channels),
        CASE(Nir_channels_seed),
        CASE(Nir_eb),
        CASE4(V4_p14, false),
        CASE4(V4_eb, true),
        CASE4(V4_eb_seed, true),
        CASE4(V4_rgb, true),
        CASE4(V4_rgb_eb, true),
        CASE4(V4_rgb_const, true),
        CASE4(V4_nir, true),
        CASE4(V4_nir_eb, true),
        CASE4(V4_one_channel, false),
    };
#undef CASE4
#undef CASE
    return cases;
}

// Punktformat 0–3: en chunk i compressor 2:s form (seed-posten rå, sedan EN
// aritmetisk ström för alla items).
struct PointwiseCase {
    const char*    name;
    const uint8_t* records;
    uint32_t       count;
    uint16_t       record_length;
    uint8_t        format;
    const uint8_t* chunk;
    size_t         chunk_len;
};

// Packar upp chunken genom LazReader::init, med itemlistan för punktformatet
// och alla items i `version`. Chunken läggs fram som en hel fil med
// compressor 1 — en enda chunk utan chunk-tabell — så att LAZ-VLR:en,
// versionsvalet och item-dispatchen i läsaren prövas, inte bara avkodarna.
bool decode_pointwise(const PointwiseCase& c, uint16_t version, std::vector<uint8_t>& out) {
    using namespace HLas::detail;
    const bool has_gps = c.format == 1 || c.format == 3;
    const bool has_rgb = c.format == 2 || c.format == 3;
    const uint16_t base = las_record_len(c.format);
    if (c.record_length < base) return false;
    const uint16_t extra = static_cast<uint16_t>(c.record_length - base);

    std::vector<uint16_t> items = { 6, 20, version };
    if (has_gps) items.insert(items.end(), { 7, 8, version });
    if (has_rgb) items.insert(items.end(), { 8, 6, version });
    if (extra)   items.insert(items.end(), { 0, extra, version });
    std::vector<uint8_t> vlr_data(34 + items.size() * 2, 0);
    const uint16_t compressor = 1;
    const uint16_t n_items = static_cast<uint16_t>(items.size() / 3);
    std::memcpy(vlr_data.data(), &compressor, 2);
    std::memcpy(vlr_data.data() + 32, &n_items, 2);
    std::memcpy(vlr_data.data() + 34, items.data(), items.size() * 2);
    Vlr v{};
    std::memcpy(v.user_id, "laszip encoded", 15);
    v.record_id = 22204;
    v.data = vlr_data.data();
    v.data_size = vlr_data.size();

    ParsedHeader h{};
    h.point_format_id = c.format;
    h.point_record_length = c.record_length;
    h.point_count = c.count;
    h.offset_to_point_data = 0;
    LazReader rd;
    if (rd.init(h, c.chunk, c.chunk_len, { v }) != ErrorCode::Ok) return false;
    out.assign(static_cast<size_t>(c.count) * c.record_length, 0);
    return rd.read_raw(0, c.count, out.data()) == c.count;
}

} // namespace
#endif // HLAS_HAVE_LAZ

int test_golden() {
    int fails = 0;
    printf("test_golden:\n");

#ifndef HLAS_HAVE_LAZ
    printf("  SKIP — byggt utan LAZ\n");
    return 0;
#else
    const std::vector<GoldenCase>& cases = golden_cases();
    int v4_cases = 0, cross_checked = 0;
    for (const GoldenCase& gc : cases) {
        const Case& c = gc.c;
        if (c.version == kItemVersion4) ++v4_cases;

        // Tänderna: samma chunk avkodad som version 3 ska ge FEL poster där
        // referensens version 3-läsare gör det. Annars bevisar fallet inte att
        // versionen spelar roll.
        if (gc.cross_differs) {
            std::vector<uint8_t> as_v3;
            const bool ok = decode_chunk(c, as_v3, kItemVersion3) &&
                            as_v3.size() == static_cast<size_t>(c.count) * c.record_length;
            if (ok && std::memcmp(as_v3.data(), c.records, as_v3.size()) == 0) {
                printf("  FAIL: %s: avkodat som version 3 gav ändå rätt poster\n", c.name);
                ++fails;
            }
            ++cross_checked;
        }

        std::vector<uint8_t> got;
        if (!decode_chunk(c, got, c.version)) {
            printf("  FAIL: %s: chunken kunde inte packas upp\n", c.name);
            ++fails;
            continue;
        }
        const size_t want_bytes = static_cast<size_t>(c.count) * c.record_length;
        if (got.size() != want_bytes) {
            printf("  FAIL: %s: %zu byte ut, väntade %zu\n", c.name, got.size(), want_bytes);
            ++fails;
            continue;
        }
        if (std::memcmp(got.data(), c.records, want_bytes) != 0) {
            // Peka ut FÖRSTA avvikande punkten och byten i den. Ett "de skiljer
            // sig" utan position är oanvändbart när felet ligger i ett av nio
            // lager.
            uint32_t bad_pt = 0; uint16_t bad_off = 0;
            for (uint32_t i = 0; i < c.count && !bad_off; ++i) {
                const uint8_t* g = got.data() + static_cast<size_t>(i) * c.record_length;
                const uint8_t* w = c.records  + static_cast<size_t>(i) * c.record_length;
                for (uint16_t b = 0; b < c.record_length; ++b)
                    if (g[b] != w[b]) { bad_pt = i; bad_off = static_cast<uint16_t>(b + 1); break; }
            }
            const uint16_t off = static_cast<uint16_t>(bad_off - 1);
            printf("  FAIL: %s: punkt %u byte %u — vi 0x%02X, referensen 0x%02X\n",
                   c.name, bad_pt, off,
                   got[static_cast<size_t>(bad_pt) * c.record_length + off],
                   c.records[static_cast<size_t>(bad_pt) * c.record_length + off]);
            ++fails;
            continue;
        }
    }

    printf("  %zu fall ur referensen avkodade korrekt (%d fel), varav %d i version 4\n",
           cases.size(), fails, v4_cases);
    printf("  %d version 4-fall ger fel poster avkodade som version 3\n", cross_checked);

    // Itemversion 1 för punktformat 0–3, genom läsarens hela väg. Varje fall
    // avkodas också som version 2 och ska då INTE ge rätt poster — annars
    // bevisar det inte att versionen läses.
    {
        using namespace testdata::golden;
#define V1CASE(N) PointwiseCase{ #N, k##N##_Records, k##N##_Count, k##N##_RecordLength, \
                                 k##N##_Format, k##N##_Chunk, sizeof(k##N##_Chunk) }
        const PointwiseCase v1_cases[] = {
            V1CASE(V1_p10), V1CASE(V1_p10_attrs), V1CASE(V1_gps), V1CASE(V1_rgb),
            V1CASE(V1_rgb_gray), V1CASE(V1_full), V1CASE(V1_eb), V1CASE(V1_full_eb),
        };
#undef V1CASE
        int v1_fails = 0;
        for (const PointwiseCase& c : v1_cases) {
            const size_t want = static_cast<size_t>(c.count) * c.record_length;
            std::vector<uint8_t> got;
            if (!decode_pointwise(c, 1, got)) {
                printf("  FAIL: %s: läsaren avvisade version 1\n", c.name);
                ++v1_fails;
                continue;
            }
            if (got.size() != want || std::memcmp(got.data(), c.records, want) != 0) {
                size_t d = 0;
                while (d < got.size() && d < want && got[d] == c.records[d]) ++d;
                printf("  FAIL: %s: punkt %zu byte %zu avviker\n",
                       c.name, d / c.record_length, d % c.record_length);
                ++v1_fails;
            }
            std::vector<uint8_t> as_v2;
            if (decode_pointwise(c, 2, as_v2) && as_v2.size() == want &&
                std::memcmp(as_v2.data(), c.records, want) == 0) {
                printf("  FAIL: %s: avkodat som version 2 gav ändå rätt poster\n", c.name);
                ++v1_fails;
            }
        }
        fails += v1_fails;
        printf("  %zu fall i itemversion 1 (punktformat 0–3) avkodade genom läsaren "
               "(%d fel), alla fel som version 2\n",
               sizeof v1_cases / sizeof v1_cases[0], v1_fails);
    }
    return fails;
#endif
}

// Andra riktningen: VÅR kodare mot referensens byte.
//
// Det här är det hårda provet. Avkodningen ovan visar att vi TOLKAR referensens
// ström rätt; det här visar att vi PRODUCERAR samma ström. Skillnaden är
// avgörande, för byte-identitet kräver att varje lagerbeslut, varje kontextval
// och varje modelluppdatering sker i samma ordning — inte bara att resultatet
// går att packa upp igen.
//
// Listan är densamma som avkodningens, version 4-fallen inräknade: varje fall
// prövas åt båda håll.
int test_golden_encode() {
    int fails = 0;
    printf("test_golden_encode:\n");

#ifndef HLAS_HAVE_LAZ
    printf("  SKIP — byggt utan LAZ\n");
    return 0;
#else
    const std::vector<GoldenCase>& cases = golden_cases();
    int identical = 0;
    for (const GoldenCase& gc : cases) {
        const Case& c = gc.c;
        // Lagerhuvudet och nyttolasten i facit ligger efter seed-posten och
        // punktantalet.
        const size_t prefix = static_cast<size_t>(c.record_length) + 4;

        // append_chunk_layers sköter ordningen mellan items lagerlängder och
        // lagerdata, och är allt-eller-inget: felar något item skrivs
        // ingenting efter seed-posten och punktantalet.
        std::vector<uint8_t> chunk;
        if (!testdata::encode_layered_chunk(c.records, c.count, c.record_length, c.format,
                                            c.version, chunk)) {
            printf("  FAIL: %s: kodaren felade\n", c.name);
            CHECK(chunk.empty() || chunk.size() == prefix);
            ++fails;
            continue;
        }
        // Det som jämförs är lagerhuvudet och nyttolasten.
        const std::vector<uint8_t> out(chunk.begin() + static_cast<std::ptrdiff_t>(prefix),
                                       chunk.end());
        const std::vector<std::string> names = layer_names(c);
        const size_t nlayers = names.size();
        const size_t hdr_len = 4 * nlayers;
        if (out.size() != c.chunk_len - prefix) {
            printf("  FAIL: %s: %zu byte ut, facit har %zu\n",
                   c.name, out.size(), c.chunk_len - prefix);
            // Vilket LAGER som skiljer säger vad som är fel; totalen säger inget.
            if (out.size() >= hdr_len && c.chunk_len - prefix >= hdr_len) {
                for (size_t i = 0; i < nlayers; ++i) {
                    uint32_t a = 0, b = 0;
                    std::memcpy(&a, out.data() + i * 4, 4);
                    std::memcpy(&b, c.chunk + prefix + i * 4, 4);
                    if (a != b)
                        printf("      %-16s vi %u, referensen %u\n", names[i].c_str(), a, b);
                }
            }
            ++fails;
            continue;
        }
        if (std::memcmp(out.data(), c.chunk + prefix, out.size()) != 0) {
            // Peka ut vilket LAGER som skiljer, inte bara vilken byte. Längderna
            // ligger först, så en avvikelse där betyder fel lagerpolicy medan en
            // avvikelse senare betyder fel kodning.
            size_t d = 0;
            while (d < out.size() && out[d] == c.chunk[prefix + d]) ++d;
            if (d < hdr_len) {
                printf("  FAIL: %s: LAGERLÄNGD för %s skiljer (byte %zu)\n",
                       c.name, names[d / 4].c_str(), d);
            } else {
                size_t off = d - hdr_len, layer = 0, acc = 0;
                for (; layer < nlayers; ++layer) {
                    uint32_t sz = 0;
                    std::memcpy(&sz, c.chunk + prefix + layer * 4, 4);
                    if (off < acc + sz) break;
                    acc += sz;
                }
                printf("  FAIL: %s: lagret %s skiljer vid byte %zu i lagret "
                       "(vi 0x%02X, referensen 0x%02X)\n",
                       c.name, layer < nlayers ? names[layer].c_str() : "?", off - acc,
                       out[d], c.chunk[prefix + d]);
            }
            ++fails;
            continue;
        }
        ++identical;
    }

    printf("  %d av %zu fall BYTE-IDENTISKA med referensen\n",
           identical, cases.size());
    printf("  varav %s ur den riktiga tredjepartsfilen\n",
           "Real (32 punkter, punktformat 7)");
    return fails;
#endif
}

// Kodarens tillstånd och lagerpolicy i gränsfall.
//
// Fas 4-versionen av det här testet krävde att kodaren VÄGRADE när GPS-tiden
// ändrades, eftersom lagret inte fanns än. Fas 5 gav den lagret, så kravet är
// borta — och det som står kvar är det som fortfarande gäller: att en chunk med
// bara seed-punkten ger rätt lagerlängder, att en felad kodare inte producerar
// något, och att kodaren går att återanvända.
int test_encoder_refusal() {
    int fails = 0;
    printf("test_encoder_state:\n");

#ifndef HLAS_HAVE_LAZ
    printf("  SKIP — byggt utan LAZ\n");
    return 0;
#else
    using namespace HLas::detail::laz;

    auto make = [](int32_t x, double gps, uint8_t rn = 1, uint8_t nr = 1) {
        std::vector<uint8_t> r(kPoint14Size, 0);
        set_X(r.data(), x);
        set_Y(r.data(), x * 2);
        set_Z(r.data(), x * 3);
        r[OFF_RETURN_INFO] = static_cast<uint8_t>((rn & 0x0F) | (nr << 4));
        r[OFF_CLASSIFICATION] = 2;
        set_gps_time(r.data(), gps);
        return r;
    };

    // 1. GPS-tiden får nu ändras — det var fas 5:s hela innehåll.
    {
        Point14Encoder enc;
        enc.start_chunk_item(make(100, 1000.0).data());
        enc.encode_item(make(200, 1000.0).data());
        enc.encode_item(make(300, 2000.0).data());       // ändrad tid
        enc.encode_item(make(400, 2000.0 + 1e-6).data());
        CHECK(!enc.failed());
        std::vector<uint8_t> out;
        enc.finish_chunk(out);
        CHECK(!enc.failed());
        CHECK(out.size() >= Point14Encoder::kChunkSizeHeaderBytes);
        if (out.size() >= Point14Encoder::kChunkSizeHeaderBytes) {
            uint32_t gps_len = 0;
            std::memcpy(&gps_len, out.data() + 8 * 4, 4);
            CHECK(gps_len > 0);                          // lagret skrevs
        }
    }

    // 2. En chunk med bara seed-punkten. Alla lager utom de två som ALLTID
    //    skrivs ska ha längd 0, och de två ska ha kodarens fyra svansbyte.
    {
        Point14Encoder enc;
        enc.start_chunk_item(make(7, 1.0).data());
        std::vector<uint8_t> out;
        enc.finish_chunk(out);
        CHECK(!enc.failed());
        CHECK(out.size() >= Point14Encoder::kChunkSizeHeaderBytes);
        if (out.size() >= Point14Encoder::kChunkSizeHeaderBytes) {
            uint32_t sizes[9];
            for (int i = 0; i < 9; ++i) std::memcpy(&sizes[i], out.data() + i * 4, 4);
            CHECK(sizes[0] == 4 && sizes[1] == 4);   // XY och Z: bara svansen
            for (int i = 2; i < 9; ++i) CHECK(sizes[i] == 0);
            CHECK(out.size() == 36u + sizes[0] + sizes[1]);
        }
    }

    // 3. En framkallad felväg: GPS-tid som byter tecken på NOLL.
    //
    // gps_time_change jämförs numeriskt, och +0.0 == -0.0, så kodaren ser ingen
    // ändring och hoppar över GPS-lagret. Posten hade då kommit ut med fel
    // tecken — vilket memcmp-kontrollen fångar. Det är den enda felvägen som går
    // att nå med giltig indata, och därför den enda som kan pröva att
    // finish_chunk lämnar anroparens buffert ORÖRD.
    {
        Point14Encoder enc;
        enc.start_chunk_item(make(1, +0.0).data());
        enc.encode_item(make(2, -0.0).data());
        CHECK(enc.failed());

        std::vector<uint8_t> out(7, 0xAB);
        enc.finish_chunk(out);
        if (out.size() == 7) {
            for (uint8_t v : out) CHECK(v == 0xAB);
        } else {
            printf("  FAIL: finish_chunk skrev %zu byte trots fel\n", out.size());
            ++fails;
        }

        // En NY chunk är en ny start, och då ska den fungera igen.
        enc.start_chunk_item(make(1, 5.0).data());
        CHECK(!enc.failed());
        enc.encode_item(make(2, 6.0).data());
        CHECK(!enc.failed());
        out.clear();
        enc.finish_chunk(out);
        CHECK(!enc.failed());
        CHECK(out.size() > Point14Encoder::kChunkSizeHeaderBytes);
    }

    // 4. Rundgång över en GPS-tung ström som är längre än de gyllene
    //    vektorerna: fyra sekvenser som växlar, plus upprepade tider.
    {
        std::vector<std::vector<uint8_t>> pts;
        double t[4] = { 1000.0, 5.0e8, -3.0e7, 2.5 };
        for (int i = 0; i < 400; ++i) {
            const int seq = (i / 3) % 4;
            t[seq] += (i % 5 == 0) ? 0.0 : 1e-6 * ((i % 7) + 1);
            pts.push_back(make(i * 13, t[seq], 1, 1));
        }

        Point14Encoder enc;
        enc.start_chunk_item(pts[0].data());
        for (size_t i = 1; i < pts.size(); ++i) enc.encode_item(pts[i].data());
        std::vector<uint8_t> chunk;
        enc.finish_chunk(chunk);
        CHECK(!enc.failed());

        const uint8_t* ptr = chunk.data();
        Point14Decoder dec;
        dec.read_chunk_sizes(ptr);
        dec.init_chunk(ptr, pts[0].data());
        uint32_t ctx = 0, diffs = 0;
        uint8_t got[kPoint14Size];
        for (size_t i = 1; i < pts.size(); ++i) {
            dec.decompress(ctx, got);
            if (std::memcmp(got, pts[i].data(), kPoint14Size) != 0) ++diffs;
        }
        CHECK(diffs == 0);
        printf("  400 punkter över fyra GPS-sekvenser: %u avvikelser i rundgång\n", diffs);
    }

    printf("  GPS skrivs vid ändring, seed-only ger 4/4, minus noll avvisas utan\n"
           "    att bufferten rörs\n");
    return fails;
#endif
}
