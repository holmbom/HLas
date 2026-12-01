// Omklassning i cachen genom det PUBLIKA API:t: id ur get_xyzc_polygon och
// Reader::set_classification.
//
// Testet bygger sin egen .las med LasWriter och sin egen cache med
// BuildSidecar, så det kräver ingen testdata. Punktformat 6, så klassbyten är
// hel och klass 14 inte krockar med några flaggbitar.
//
// Det som måste hålla:
//   * ett id är en position i läsaren — get_xyz(id) och get_classification(id)
//     ger samma punkt som frågan gav, också med start/count, accepted och
//     stride, och out_id skrivs aldrig förbi taket
//   * en skrivning syns direkt i ALLA öppna läsare, utan att de öppnas om, och
//     i en läsare som öppnas efteråt
//   * cachen hör fortfarande till källan, och källan är orörd
//   * fel ger InvalidArgument och ingenting skrivet

#include "HLas.h"
#include "test_data.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <utility>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { printf("  FAIL: %s (line %d)\n", #expr, __LINE__); ++fails; } } while(0)

namespace {

const std::string& unique_suffix() {
    static const std::string s = "." + std::to_string(
        (long long)std::chrono::steady_clock::now().time_since_epoch().count());
    return s;
}

// Stämpeln FÖRE ändelsen — SidecarPathFor() kräver .las.
std::string tmp_las(const char* stem) {
    return testdata::tmp_path(std::string(stem) + unique_suffix() + ".las");
}

constexpr double kX0 = 500000.0, kY0 = 6500000.0, kSide = 300.0;
constexpr uint64_t kPoints = 60000;
constexpr uint8_t kNewClass = 14;

// Punkter över en kvadrat om 300 m, på centimeter, med klasser som inte
// innehåller 14. Fröet gör två anrop identiska.
bool write_las(const std::string& path, uint32_t seed) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> uxy(0, int(kSide * 100.0));
    std::uniform_int_distribution<int> uz(0, 3000);
    const uint8_t classes[5] = { 1, 2, 3, 5, 6 };
    std::uniform_int_distribution<int> uc(0, 4);

    std::vector<double> x(kPoints), y(kPoints), z(kPoints);
    std::vector<uint8_t> c(kPoints);
    for (uint64_t i = 0; i < kPoints; ++i) {
        x[i] = kX0 + uxy(rng) * 0.01;
        y[i] = kY0 + uxy(rng) * 0.01;
        z[i] = 100.0 + uz(rng) * 0.01;
        c[i] = classes[uc(rng)];
    }
    HLas::LasWriter w;
    if (w.create(path.c_str()) != HLas::Status::Ok) return false;
    if (w.write(x.data(), y.data(), z.data(), c.data(), kPoints) != HLas::Status::Ok) {
        w.close();
        return false;
    }
    return w.close() == HLas::Status::Ok;
}

// En sned fyrhörning mitt i kvadraten, så att polygonsållningen kastar celler.
struct Poly { double x[4], y[4]; };
Poly diamond() {
    const double cx = kX0 + kSide * 0.5, cy = kY0 + kSide * 0.5, r = kSide * 0.3;
    return { { cx - r, cx, cx + r, cx }, { cy, cy - r, cy, cy + r } };
}

// Hela utbredningen, med marginal.
Poly everything() {
    const double a = -1.0, b = kSide + 1.0;
    return { { kX0 + a, kX0 + b, kX0 + b, kX0 + a }, { kY0 + a, kY0 + a, kY0 + b, kY0 + b } };
}

struct Hits {
    std::vector<double> x, y, z;
    std::vector<uint8_t> c;
    std::vector<uint64_t> id;
    uint64_t n = 0;
};

Hits query(const HLas::Reader& r, const Poly& p, uint64_t start, uint64_t count,
           const bool* accepted = nullptr, const uint8_t* stride = nullptr) {
    Hits h;
    const size_t cap = size_t(std::min<uint64_t>(count, kPoints));
    h.x.resize(cap); h.y.resize(cap); h.z.resize(cap); h.c.resize(cap); h.id.resize(cap);
    h.n = r.get_xyzc_polygon(start, count, p.x, p.y, 4, h.x.data(), h.y.data(),
                             h.z.data(), h.c.data(), -1, accepted, stride, h.id.data());
    return h;
}

// Varje träff måste vara samma punkt som get_xyz(id) och get_classification(id).
uint64_t id_mismatches(const HLas::Reader& r, const Hits& h) {
    uint64_t bad = 0;
    for (uint64_t k = 0; k < h.n; ++k) {
        double x, y, z;
        r.get_xyz(h.id[k], x, y, z);
        if (x != h.x[k] || y != h.y[k] || z != h.z[k]) ++bad;
        if (r.get_classification(h.id[k]) != h.c[k]) ++bad;
    }
    return bad;
}

} // namespace

int test_reclassify() {
    int fails = 0;
    printf("test_reclassify:\n");

    const std::string src = tmp_las("hlas_reclassify");
    const std::string other = tmp_las("hlas_reclassify_other");
    const std::string cache = HLas::SidecarPathFor(src.c_str());
    const std::string other_cache = HLas::SidecarPathFor(other.c_str());
    CHECK(!cache.empty() && !other_cache.empty());

    if (!write_las(src, 4711) || !write_las(other, 815)) {
        printf("  FAIL: kunde inte skriva testfilerna\n");
        testdata::remove_utf8(src);
        testdata::remove_utf8(other);
        return fails + 1;
    }
    const std::vector<uint8_t> src_bytes = testdata::read_file(src);
    CHECK(!src_bytes.empty());

    // --- 1. uses_sidecar() ---
    {
        HLas::Reader none;
        CHECK(!none.uses_sidecar());                     // aldrig öppnad

        HLas::Reader r;
        CHECK(r.open(src.c_str(), HLas::Cache::Fast) == HLas::Status::Ok);
        CHECK(!r.uses_sidecar());                        // ingen cache byggd än

        CHECK(HLas::BuildSidecar(src.c_str()) == HLas::Status::Ok);
        CHECK(HLas::BuildSidecar(other.c_str()) == HLas::Status::Ok);

        CHECK(r.open(src.c_str(), HLas::Cache::Fast) == HLas::Status::Ok);
        CHECK(r.uses_sidecar());
        CHECK(r.open(src.c_str(), HLas::Cache::Smart) == HLas::Status::Ok);
        CHECK(r.uses_sidecar());                         // inte COPC
        CHECK(r.open(src.c_str(), HLas::Cache::Off) == HLas::Status::Ok);
        CHECK(!r.uses_sidecar());

        CHECK(r.open(src.c_str(), HLas::Cache::Fast) == HLas::Status::Ok);
        HLas::Reader moved(std::move(r));
        CHECK(moved.uses_sidecar());
        CHECK(!r.uses_sidecar());                        // flyttad-från
        moved.close();
        CHECK(!moved.uses_sidecar());                    // stängd

        // En cache som hör till en ANNAN fil: `other`s cache läggs på en
        // tredje källas plats. Den tredje källan har samma generator och ett
        // annat frö, alltså samma antal, storlek, skala och offset men andra
        // punkter — det är fingeravtrycket som avvisar.
        const std::string third = tmp_las("hlas_reclassify_third");
        const std::string third_cache = HLas::SidecarPathFor(third.c_str());
        {
            CHECK(write_las(third, 1234));
            const std::vector<uint8_t> oc = testdata::read_file(other_cache);
            CHECK(!oc.empty());
            std::FILE* f = testdata::fopen_utf8(third_cache, "wb");
            CHECK(f != nullptr);
            if (f) {
                CHECK(std::fwrite(oc.data(), 1, oc.size(), f) == oc.size());
                std::fclose(f);
            }
        }
        HLas::Reader t;
        CHECK(t.open(third.c_str(), HLas::Cache::Fast) == HLas::Status::Ok);
        CHECK(!t.uses_sidecar());                        // tyst återfall till källan
        t.close();
        testdata::remove_utf8(third_cache);
        testdata::remove_utf8(third);
    }

    // --- 2. out_id är läsarens index ---
    {
        HLas::Reader a, off;
        CHECK(a.open(src.c_str(), HLas::Cache::Fast) == HLas::Status::Ok);
        CHECK(off.open(src.c_str(), HLas::Cache::Off) == HLas::Status::Ok);
        CHECK(a.uses_sidecar());

        for (HLas::Reader* r : { &a, &off }) {
            const Hits all = query(*r, diamond(), 0, kPoints);
            CHECK(all.n > 1000 && all.n < kPoints);
            CHECK(id_mismatches(*r, all) == 0);

            // I omgångar: samma id-mängd som i ett svep.
            std::vector<uint64_t> one(all.id.begin(), all.id.begin() + long(all.n));
            std::vector<uint64_t> many;
            const uint64_t step = kPoints / 5 + 1;
            for (uint64_t s = 0; s < kPoints; s += step) {
                const Hits h = query(*r, diamond(), s, step);
                CHECK(id_mismatches(*r, h) == 0);
                for (uint64_t k = 0; k < h.n; ++k) {
                    CHECK(h.id[k] >= s && h.id[k] < s + step);
                    many.push_back(h.id[k]);
                }
            }
            std::sort(one.begin(), one.end());
            std::sort(many.begin(), many.end());
            CHECK(one == many);

            // Med accepted och med stride.
            bool acc[256] = {};
            acc[2] = true;
            const Hits ground = query(*r, diamond(), 0, kPoints, acc);
            CHECK(ground.n > 0);
            CHECK(id_mismatches(*r, ground) == 0);
            for (uint64_t k = 0; k < ground.n; ++k) CHECK(ground.c[k] == 2);

            uint8_t st[256];
            std::fill(std::begin(st), std::end(st), uint8_t(4));
            const Hits thin = query(*r, diamond(), 0, kPoints, nullptr, st);
            CHECK(thin.n > 0 && thin.n < all.n);
            CHECK(id_mismatches(*r, thin) == 0);

            // Taket: out_id skrivs aldrig förbi `count`.
            constexpr uint64_t kCap = 100;
            std::vector<double> x(kCap + 8), y(kCap + 8), z(kCap + 8);
            std::vector<uint8_t> c(kCap + 8);
            std::vector<uint64_t> id(kCap + 8, ~0ull);
            const Poly e = everything();
            const uint64_t got = r->get_xyzc_polygon(0, kCap, e.x, e.y, 4, x.data(),
                                                     y.data(), z.data(), c.data(),
                                                     -1, nullptr, nullptr, id.data());
            CHECK(got <= kCap);
            for (size_t k = size_t(kCap); k < id.size(); ++k) CHECK(id[k] == ~0ull);
        }
        printf("  out_id = get_xyz(id) och get_classification(id), i omgångar, "
               "med accepted, stride och tak\n");
    }

    // --- 3. A skriver, A och B ser det direkt, och en ny läsare likaså ---
    {
        HLas::Reader a, b;
        CHECK(a.open(src.c_str(), HLas::Cache::Fast) == HLas::Status::Ok);
        CHECK(b.open(src.c_str(), HLas::Cache::Fast) == HLas::Status::Ok);
        CHECK(a.uses_sidecar() && b.uses_sidecar());

        uint64_t hist0[256] = {};
        CHECK(a.get_classification_histogram(hist0) == HLas::Status::Ok);
        CHECK(hist0[kNewClass] == 0);

        // Urvalet: punkterna i romben med z i den övre halvan.
        const Hits h = query(a, diamond(), 0, kPoints);
        std::vector<uint64_t> sel;
        uint64_t moved_from[256] = {};
        for (uint64_t k = 0; k < h.n; ++k) {
            if (h.z[k] < 115.0) continue;
            sel.push_back(h.id[k]);
            ++moved_from[h.c[k]];
        }
        CHECK(sel.size() > 100);
        std::vector<uint8_t> cls(sel.size(), kNewClass);
        CHECK(a.set_classification(sel.data(), cls.data(), sel.size()) == HLas::Status::Ok);
        CHECK(a.last_error().empty());

        std::vector<uint64_t> sorted_sel = sel;
        std::sort(sorted_sel.begin(), sorted_sel.end());

        auto sees_it = [&](HLas::Reader& r) {
            // Histogrammet: klass 14 har urvalet, de gamla klasserna har det
            // mindre, och summan är oförändrad.
            uint64_t hist[256] = {};
            CHECK(r.get_classification_histogram(hist) == HLas::Status::Ok);
            CHECK(hist[kNewClass] == sel.size());
            uint64_t sum = 0;
            for (int c = 0; c < 256; ++c) {
                sum += hist[c];
                if (c != kNewClass) CHECK(hist[c] == hist0[c] - moved_from[c]);
            }
            CHECK(sum == kPoints);

            // accepted[14] ger exakt urvalet.
            bool acc[256] = {};
            acc[kNewClass] = true;
            const Hits only = query(r, everything(), 0, kPoints, acc);
            std::vector<uint64_t> ids(only.id.begin(), only.id.begin() + long(only.n));
            std::sort(ids.begin(), ids.end());
            CHECK(ids == sorted_sel);

            // get_xyzc_polygon och get_classification visar den nya klassen.
            const Hits again = query(r, diamond(), 0, kPoints);
            CHECK(again.n == h.n);
            uint64_t wrong = 0;
            for (uint64_t k = 0; k < again.n; ++k) {
                const bool picked = std::binary_search(sorted_sel.begin(),
                                                       sorted_sel.end(), again.id[k]);
                if (picked != (again.c[k] == kNewClass)) ++wrong;
                if (r.get_classification(again.id[k]) != again.c[k]) ++wrong;
            }
            CHECK(wrong == 0);
        };
        sees_it(a);
        sees_it(b);                                      // utan att öppnas om

        HLas::Reader c;
        CHECK(c.open(src.c_str(), HLas::Cache::Fast) == HLas::Status::Ok);
        CHECK(c.uses_sidecar());                         // cachen hör till källan
        sees_it(c);

        // Samma skrivning en gång till ändrar ingenting.
        CHECK(b.set_classification(sel.data(), cls.data(), sel.size()) == HLas::Status::Ok);
        sees_it(a);

        printf("  %zu punkter omklassade till %u; två öppna läsare och en ny ser det\n",
               sel.size(), unsigned(kNewClass));
    }

    // --- 4. Källan är orörd, och Cache::Off visar källans klass ---
    {
        CHECK(testdata::read_file(src) == src_bytes);
        HLas::Reader off;
        CHECK(off.open(src.c_str(), HLas::Cache::Off) == HLas::Status::Ok);
        uint64_t hist[256] = {};
        CHECK(off.get_classification_histogram(hist) == HLas::Status::Ok);
        CHECK(hist[kNewClass] == 0);
    }

    // --- 5. Fel ger InvalidArgument, och ingenting skrivs ---
    {
        HLas::Reader off;
        CHECK(off.open(src.c_str(), HLas::Cache::Off) == HLas::Status::Ok);
        const uint64_t one_id = 0;
        const uint8_t one_cls = 99;
        CHECK(off.set_classification(&one_id, &one_cls, 1) == HLas::Status::InvalidArgument);
        CHECK(!off.last_error().empty());

        HLas::Reader r;
        CHECK(r.open(src.c_str(), HLas::Cache::Fast) == HLas::Status::Ok);
        uint64_t before[256] = {};
        CHECK(r.get_classification_histogram(before) == HLas::Status::Ok);
        const std::vector<uint8_t> cache_before = testdata::read_file(cache);

        // Ett giltigt id FÖRE det ogiltiga: det får inte heller skrivas.
        const uint64_t ids[2] = { 0, kPoints };
        const uint8_t  cls[2] = { uint8_t(r.get_classification(0) ^ 0x40), 1 };
        CHECK(r.set_classification(ids, cls, 2) == HLas::Status::InvalidArgument);
        CHECK(!r.last_error().empty());
        CHECK(testdata::read_file(cache) == cache_before);
        uint64_t after[256] = {};
        CHECK(r.get_classification_histogram(after) == HLas::Status::Ok);
        CHECK(std::memcmp(before, after, sizeof before) == 0);

        // Tomma pekare med n > 0, och n == 0.
        CHECK(r.set_classification(nullptr, cls, 1) == HLas::Status::InvalidArgument);
        CHECK(r.set_classification(ids, nullptr, 1) == HLas::Status::InvalidArgument);
        CHECK(r.set_classification(nullptr, nullptr, 0) == HLas::Status::Ok);
        CHECK(r.last_error().empty());

        // Flyttad-från.
        HLas::Reader moved(std::move(r));
        CHECK(r.set_classification(ids, cls, 1) == HLas::Status::FileOpenFailed);

        CHECK(testdata::read_file(cache) == cache_before);
        printf("  utan cache, med id utanför och med tomma pekare: InvalidArgument, "
               "ingenting skrivet\n");
    }

    // --- 6. BuildSidecar skriver över omklassningen ---
    {
        CHECK(HLas::BuildSidecar(src.c_str()) == HLas::Status::Ok);
        HLas::Reader r;
        CHECK(r.open(src.c_str(), HLas::Cache::Fast) == HLas::Status::Ok);
        CHECK(r.uses_sidecar());
        uint64_t hist[256] = {};
        CHECK(r.get_classification_histogram(hist) == HLas::Status::Ok);
        CHECK(hist[kNewClass] == 0);
    }

    // --- 7. En ombyggnad under en öppen läsare ---
    //
    // Samma källa ger en cache av EXAKT samma storlek, så storleken skiljer dem
    // inte åt. Läsarens id:n och bitpositioner hör till den gamla filen, och
    // skrivaren får inte skriva i den nya.
    {
        HLas::Reader r;
        CHECK(r.open(src.c_str(), HLas::Cache::Fast) == HLas::Status::Ok);
        CHECK(r.uses_sidecar());
        const std::vector<uint8_t> before = testdata::read_file(cache);
#ifdef _WIN32
        // Windows ersätter inte en fil som har en mappad vy, så ombyggnaden
        // misslyckas och når aldrig läsaren. Cachen ska då vara orörd.
        CHECK(HLas::BuildSidecar(src.c_str()) != HLas::Status::Ok);
        CHECK(testdata::read_file(cache) == before);
        printf("  ombyggnad under en öppen läsare: nekas av Windows, cachen orörd\n");
#else
        CHECK(HLas::BuildSidecar(src.c_str()) == HLas::Status::Ok);
        const std::vector<uint8_t> rebuilt = testdata::read_file(cache);
        CHECK(rebuilt.size() == before.size());

        const uint64_t one_id = 0;
        const uint8_t  one_cls = kNewClass;
        CHECK(r.set_classification(&one_id, &one_cls, 1) == HLas::Status::FileOpenFailed);
        CHECK(!r.last_error().empty());
        CHECK(testdata::read_file(cache) == rebuilt);
        printf("  ombyggd cache under en öppen läsare: FileOpenFailed, ingenting skrivet\n");
#endif
    }

    testdata::remove_utf8(cache);
    testdata::remove_utf8(other_cache);
    testdata::remove_utf8(src);
    testdata::remove_utf8(other);
    if (fails == 0)
        printf("  omklassningen syns överallt direkt, och fel lämnar cachen orörd\n");
    return fails;
}
