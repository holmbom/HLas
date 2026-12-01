// Omklassning i cachen: vad kostar set_classification, mätt mot frågan som gav
// id:na och mot BuildSidecar, som är det enda andra sättet att få nya klasser
// i cachen.
//
// Tre mätningar:
//   * ormar — buffrade polylines med 8–18 hörn, samma form som i bench_ab:
//     get_xyzc_polygon med out_id, och set_classification på alla träffar
//   * hela filen — varje punkt får en ny klass
//   * BuildSidecar — bygget från källan
//
// Varje skrivning återställs efteråt, så cachen bär källans klasser när
// programmet slutar. Cachen bredvid filen byggs om i början och tas bort i
// slutet, som i bench_ab.

#include "HLas.h"
#include "test_data.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

struct Poly { std::vector<double> x, y; };

// Samma orm som i bench_ab.cpp. Den finns i flera exemplar avsiktligt: bench_ab
// byggs också i äldre träd för A/B-jämförelser, och får därför inte bero på en
// gemensam header som de träden saknar.
Poly snake(double sx, double sy, double hd0, double seg, int segs,
           double bend, double w, uint32_t seed) {
    std::vector<double> px, py;
    double x = sx, y = sy, hd = hd0;
    px.push_back(x); py.push_back(y);
    uint32_t rng = seed ? seed : 1u;
    auto nxt = [&]{ rng = rng*1664525u + 1013904223u;
                    return double(rng >> 8) / double(1u << 24); };
    for (int i = 0; i < segs; ++i) {
        hd += (nxt()*2.0 - 1.0) * bend;
        x += std::cos(hd)*seg; y += std::sin(hd)*seg;
        px.push_back(x); py.push_back(y);
    }
    const size_t n = px.size();
    std::vector<double> nx(n), ny(n);
    for (size_t i = 0; i < n; ++i) {
        double dx = 0, dy = 0;
        if (i + 1 < n) { dx += px[i+1]-px[i]; dy += py[i+1]-py[i]; }
        if (i > 0)     { dx += px[i]-px[i-1]; dy += py[i]-py[i-1]; }
        const double L = std::sqrt(dx*dx + dy*dy);
        nx[i] = -dy/L; ny[i] = dx/L;
    }
    Poly p;
    for (size_t i = 0; i < n; ++i) { p.x.push_back(px[i]+nx[i]*w*0.5);
                                     p.y.push_back(py[i]+ny[i]*w*0.5); }
    for (size_t i = n; i-- > 0; )  { p.x.push_back(px[i]-nx[i]*w*0.5);
                                     p.y.push_back(py[i]-ny[i]*w*0.5); }
    return p;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "bruk: %s <fil.las|fil.laz>\n", argv[0]); return 1; }
    const char* src = argv[1];
    if (!testdata::exists(src)) { std::printf("SKIP: saknar %s\n", src); return 0; }

    const std::string cache = HLas::SidecarPathFor(src);
    if (cache.empty()) { std::printf("FAIL: varken .las eller .laz\n"); return 1; }
    testdata::remove_utf8(cache);
    const auto tb = Clock::now();
    if (HLas::BuildSidecar(src) != HLas::Status::Ok) {
        std::printf("FAIL: BuildSidecar\n"); return 1;
    }
    const double build_ms = ms_since(tb);

    HLas::Reader r;
    if (r.open(src, HLas::Cache::Fast) != HLas::Status::Ok || !r.uses_sidecar()) {
        std::printf("FAIL: cachen togs inte\n");
        testdata::remove_utf8(cache);
        return 1;
    }
    const HLas::Header h = r.header();
    const uint64_t n = h.point_count;

    std::printf("### %s\n", src);
    std::printf("punkter      %llu\n", (unsigned long long)n);
    std::printf("BuildSidecar %.1f ms\n", build_ms);

    std::vector<double> bx(n), by(n), bz(n);
    std::vector<uint8_t> bc(n), nc(n);
    std::vector<uint64_t> bid(n);

    struct Spec { const char* what; double w, seg; int segs; double bend; };
    const Spec specs[] = {
        { "orm 12 m x ~300 m",   12, 100, 3, 0.35 },
        { "orm 50 m x ~1 km",    50, 200, 5, 0.30 },
        { "orm 50 m x ~3 km",    50, 400, 8, 0.25 },
        { "orm 200 m x ~1 km",  200, 200, 5, 0.30 },
    };
    const double X0 = h.min_x, Y0 = h.min_y, X1 = h.max_x, Y1 = h.max_y;
    constexpr int kReps = 12;

    std::printf("\n%-22s %12s %12s %12s %12s\n", "per orm", "fråga (ms)",
                "skriv (ms)", "återst. (ms)", "träffar");
    std::printf("%s\n", std::string(74, '-').c_str());

    int bad = 0;
    for (const Spec& s : specs) {
        std::vector<Poly> ps;
        uint32_t rng = 20260830u;
        for (int i = 0; i < kReps; ++i) {
            rng = rng*1664525u + 1013904223u;
            const double fx = double((rng >> 8) & 0xFFFF) / 65536.0;
            rng = rng*1664525u + 1013904223u;
            const double fy = double((rng >> 8) & 0xFFFF) / 65536.0;
            rng = rng*1664525u + 1013904223u;
            const double hd = double((rng >> 8) & 0xFFFF) / 65536.0 * 6.2831853;
            ps.push_back(snake(X0 + fx*(X1-X0)*0.7, Y0 + fy*(Y1-Y0)*0.7,
                               hd, s.seg, s.segs, s.bend, s.w, rng));
        }

        double t_query = 0, t_write = 0, t_restore = 0;
        uint64_t hits = 0;
        for (const auto& p : ps) {
            const auto t0 = Clock::now();
            const uint64_t got = r.get_xyzc_polygon(0, n, p.x.data(), p.y.data(),
                                                    uint32_t(p.x.size()),
                                                    bx.data(), by.data(), bz.data(),
                                                    bc.data(), -1, nullptr, nullptr,
                                                    bid.data());
            t_query += ms_since(t0);
            hits += got;

            for (uint64_t i = 0; i < got; ++i) nc[i] = uint8_t(bc[i] ^ 0x80);
            const auto t1 = Clock::now();
            if (r.set_classification(bid.data(), nc.data(), got) != HLas::Status::Ok) ++bad;
            t_write += ms_since(t1);

            const auto t2 = Clock::now();
            if (r.set_classification(bid.data(), bc.data(), got) != HLas::Status::Ok) ++bad;
            t_restore += ms_since(t2);
        }
        std::printf("%-22s %12.3f %12.3f %12.3f %12llu\n", s.what,
                    t_query / kReps, t_write / kReps, t_restore / kReps,
                    (unsigned long long)(hits / kReps));
    }

    // Hela filen: alla punkter får en ny klass, och återställs.
    {
        const double px[4] = { X0 - 1, X1 + 1, X1 + 1, X0 - 1 };
        const double py[4] = { Y0 - 1, Y0 - 1, Y1 + 1, Y1 + 1 };
        const auto t0 = Clock::now();
        const uint64_t got = r.get_xyzc_polygon(0, n, px, py, 4, bx.data(), by.data(),
                                                bz.data(), bc.data(), -1, nullptr,
                                                nullptr, bid.data());
        const double tq = ms_since(t0);
        for (uint64_t i = 0; i < got; ++i) nc[i] = uint8_t(bc[i] ^ 0x80);
        const auto t1 = Clock::now();
        if (r.set_classification(bid.data(), nc.data(), got) != HLas::Status::Ok) ++bad;
        const double tw = ms_since(t1);
        const auto t2 = Clock::now();
        if (r.set_classification(bid.data(), bc.data(), got) != HLas::Status::Ok) ++bad;
        const double tr = ms_since(t2);
        std::printf("\nhela filen   %llu punkter: fråga %.1f ms, skriv %.1f ms, "
                    "återställ %.1f ms (BuildSidecar %.1f ms)\n",
                    (unsigned long long)got, tq, tw, tr, build_ms);
    }

    if (bad) std::printf("FAIL: %d anrop till set_classification misslyckades: %s\n",
                         bad, r.last_error().c_str());
    r.close();
    testdata::remove_utf8(cache);
    return bad ? 1 : 0;
}
