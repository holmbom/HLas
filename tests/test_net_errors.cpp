// Varför en hämtning över nätet misslyckades, sett från CopcReader.
//
// Anroparen ska kunna skilja "servern sa nej" (401, 404, 429, 503) från "servern
// svarade aldrig" (ingen uppkoppling, tidsgräns, TLS) — åtgärderna är olika. Det
// är två små API:er, `last_http_status()` och `last_net_error()`, och proven här
// går mot en RIKTIG server på 127.0.0.1 eftersom felen uppstår i samspelet
// mellan libcurl, källan, poolen och trådarna och inte i någon enskild funktion.
//
// Servern skrivs med råa socketar, utan beroenden. Den svarar med den kod ett
// prov ber om, eller tiger, per intervall i den syntetiska COPC-filen — så ett
// enda nodfel kan sättas och ses utan att en fil rörs.
//
// Beslutet "vilken CURLcode blir vilken klass" prövas för sig i
// test_net_settings.cpp. Här prövas att klassen och koden FÖLJER MED hela vägen
// till anroparen, också från en klonad källa på en annan tråd.

#include "HLas.h"
#include "test_data.h"     // FÖRST av de som drar in systemheaders: se path_utf8.h

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#ifdef HLAS_HAVE_NET

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <atomic>
#include <chrono>
#include <list>
#include <memory>
#include <mutex>
#include <thread>

#include <curl/curl.h>
#include "http_byte_source.h"
#ifdef HLAS_HAVE_LAZ
#include "copc_index.h"
#include "laz_header.h"
#include "test_copc_helpers.h"
#endif

#endif // HLAS_HAVE_NET

#define CHECK(expr) do { if (!(expr)) { printf("  FAIL: %s (line %d)\n", #expr, __LINE__); ++fails; } } while(0)

#ifdef HLAS_HAVE_NET
namespace {

// ---------------------------------------------------------------------------
// Sockets, så lite som möjligt skilt per plattform.

#ifdef _WIN32
using sock_t     = SOCKET;
using addr_len_t = int;
constexpr sock_t kBadSock = INVALID_SOCKET;
inline void close_sock(sock_t s) { ::closesocket(s); }
// WSAStartup en gång per process. libcurl räknar upp och ner sin egen
// initiering, så den här rubbar den inte.
inline void init_sockets() {
    static const bool started = [] {
        WSADATA d;
        return ::WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    (void)started;
}
#else
using sock_t     = int;
using addr_len_t = socklen_t;
constexpr sock_t kBadSock = -1;
inline void close_sock(sock_t s) { ::close(s); }
inline void init_sockets() {}
#endif

// En skrivning mot en stängd förbindelse ska ge ett fel och inte döda processen.
// Linux har flaggan per anrop, macOS har den per socket (SO_NOSIGPIPE nedan),
// Windows har inga signaler alls.
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

// Väntar högst `ms` på att `s` går att läsa. Sant också när motparten stängt.
bool readable(sock_t s, int ms) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    timeval tv;
    tv.tv_sec  = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    return ::select(static_cast<int>(s) + 1, &fds, nullptr, nullptr, &tv) > 0;
}

// recv tar längden som int på Windows och size_t på POSIX; här är den alltid int.
long recv_some(sock_t s, char* buf, int cap) {
    return static_cast<long>(::recv(s, buf, cap, 0));
}

bool send_all(sock_t s, const char* p, size_t n) {
    while (n > 0) {
        const int chunk = n > 65536 ? 65536 : static_cast<int>(n);
        const auto w = ::send(s, p, chunk, kSendFlags);
        if (w <= 0) return false;
        p += w;
        n -= static_cast<size_t>(w);
    }
    return true;
}

// Stänger så att klienten hinner läsa svaret. Stänger man en socket som
// fortfarande har olästa byte i mottagningsbufferten skickar systemet en
// återställning i stället för en vanlig stängning, och klienten kan då förlora
// svaret — vilket ser ut som ett nätfel och är precis vad proven INTE ska mäta.
void close_gracefully(sock_t s) {
#ifdef _WIN32
    ::shutdown(s, SD_SEND);
#else
    ::shutdown(s, SHUT_WR);
#endif
    char sink[512];
    for (int i = 0; i < 6 && readable(s, 50); ++i)
        if (recv_some(s, sink, static_cast<int>(sizeof sink)) <= 0) break;
    close_sock(s);
}

const char* reason_phrase(int code) {
    switch (code) {
        case 200: return "OK";
        case 206: return "Partial Content";
        case 302: return "Found";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 410: return "Gone";
        case 416: return "Range Not Satisfiable";
        case 429: return "Too Many Requests";
        case 503: return "Service Unavailable";
        default:  return "Error";
    }
}

// En port som nyss var ledig och nu inte har någon som lyssnar: en nekad
// uppkoppling utan att en annan process behöver blandas in.
int closed_port() {
    init_sockets();
    sock_t s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kBadSock) return 0;
    sockaddr_in a{};
    a.sin_family      = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port        = 0;
    int port = 0;
    addr_len_t len = sizeof a;
    if (::bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0 &&
        ::getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) == 0)
        port = ntohs(a.sin_port);
    close_sock(s);
    return port;
}

// ---------------------------------------------------------------------------
// LocalHttpServer.
//
// Binder 127.0.0.1 på en port systemet väljer. Aldrig `localhost` — det kan
// slås upp till ::1 — och aldrig 0.0.0.0, så att inget annat på nätet når den.
//
// En tråd per uppkoppling, EN begäran per uppkoppling och `Connection: close`.
// CopcReader håller upp till fyra uppkopplingar samtidigt också med en tråd
// (poolen klonar källor i förväg), så servern får aldrig serialisera dem.
//
// Svaret styrs av `Range`-huvudets START:
//   /r        302 till /f
//   /f        regeln vars intervall rymmer starten, annars 206 med exakt det
//             begärda intervallet ur kroppen
//   övrigt    404
//
// En regel säger vad som händer med begäran: en felkod, 200 (servern struntar i
// Range och skickar hela kroppen) eller 0 (servern läser begäran och svarar
// aldrig). Första regeln som träffar gäller.
class LocalHttpServer {
public:
    LocalHttpServer() = default;
    ~LocalHttpServer() { stop(); }
    LocalHttpServer(const LocalHttpServer&) = delete;
    LocalHttpServer& operator=(const LocalHttpServer&) = delete;

    bool start(std::vector<uint8_t> body) {
        stop();
        init_sockets();
        body_ = std::move(body);
        stop_ = false;

        listen_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_ == kBadSock) return false;

        sockaddr_in a{};
        a.sin_family      = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port        = 0;
        addr_len_t len = sizeof a;
        if (::bind(listen_, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0 ||
            ::listen(listen_, 16) != 0 ||
            ::getsockname(listen_, reinterpret_cast<sockaddr*>(&a), &len) != 0) {
            close_sock(listen_);
            listen_ = kBadSock;
            return false;
        }
        port_ = ntohs(a.sin_port);
        acceptor_ = std::thread([this] { accept_loop(); });
        return true;
    }

    // Joinar acceptTråden och varje uppkopplingstråd. Inga filer har skrivits.
    void stop() {
        stop_ = true;
        if (acceptor_.joinable()) acceptor_.join();
        for (auto& c : conns_)
            if (c->t.joinable()) c->t.join();
        conns_.clear();
        if (listen_ != kBadSock) {
            close_sock(listen_);
            listen_ = kBadSock;
        }
    }

    int port() const { return port_; }

    std::string url(const char* path = "/f") const {
        return "http://127.0.0.1:" + std::to_string(port_) + path;
    }

    // ---- Regler ----

    static constexpr uint64_t kAll = UINT64_MAX;

    void clear_rules() {
        std::lock_guard<std::mutex> lk(m_);
        rules_.clear();
    }

    // Begäran vars Range börjar i [lo, hi) får `status`. 200 = skicka hela
    // kroppen utan Content-Range, 0 = svara aldrig.
    void rule(uint64_t lo, uint64_t hi, int status) {
        std::lock_guard<std::mutex> lk(m_);
        rules_.push_back({ lo, hi, status });
    }

    void rule_all(int status) { rule(0, kAll, status); }

private:
    struct Rule { uint64_t lo, hi; int status; };
    struct Conn {
        std::thread       t;
        std::atomic<bool> done{ false };
    };

    void accept_loop() {
        while (!stop_) {
            // Färdiga uppkopplingar joinas löpande, annars växer listan under en
            // lång svit.
            for (auto it = conns_.begin(); it != conns_.end();) {
                if ((*it)->done) {
                    if ((*it)->t.joinable()) (*it)->t.join();
                    it = conns_.erase(it);
                } else {
                    ++it;
                }
            }
            if (!readable(listen_, 50)) continue;
            sock_t c = ::accept(listen_, nullptr, nullptr);
            if (c == kBadSock) continue;
#ifdef __APPLE__
            const int one = 1;
            ::setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE,
                         reinterpret_cast<const char*>(&one), sizeof one);
#endif
            auto conn = std::make_unique<Conn>();
            Conn* p = conn.get();
            conn->t = std::thread([this, c, p] {
                serve(c);
                p->done = true;
            });
            conns_.push_back(std::move(conn));
        }
    }

    enum class Read { Ok, NotHttp, Gone };

    // Läser till tomraden efter huvudena. En begäran som inte börjar med en stor
    // bokstav är inte HTTP — det är en TLS-handskakning, vars första byte är 0x16.
    Read read_request(sock_t s, std::string& req) {
        char buf[1024];
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!stop_ && std::chrono::steady_clock::now() < deadline) {
            if (!readable(s, 50)) continue;
            const long n = recv_some(s, buf, static_cast<int>(sizeof buf));
            if (n <= 0) return Read::Gone;
            req.append(buf, static_cast<size_t>(n));
            if (req[0] < 'A' || req[0] > 'Z') return Read::NotHttp;
            if (req.find("\r\n\r\n") != std::string::npos) return Read::Ok;
            if (req.size() > 8192) return Read::NotHttp;
        }
        return Read::Gone;
    }

    static bool starts_with_nocase(const std::string& s, size_t at, const char* name) {
        const size_t n = std::strlen(name);
        if (s.size() < at + n) return false;
        for (size_t i = 0; i < n; ++i) {
            char a = s[at + i], b = name[i];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
            if (a != b) return false;
        }
        return true;
    }

    // "bytes=a-b" eller "bytes=a-". Sant när huvudet finns och går att tolka.
    static bool parse_range(const std::string& req, uint64_t total,
                            uint64_t& first, uint64_t& last) {
        size_t pos = req.find("\r\n");
        while (pos != std::string::npos) {
            const size_t line = pos + 2;
            if (starts_with_nocase(req, line, "range:")) {
                size_t p = req.find("bytes=", line);
                if (p == std::string::npos) return false;
                p += 6;
                char* end = nullptr;
                first = std::strtoull(req.c_str() + p, &end, 10);
                if (!end || *end != '-') return false;
                ++end;
                if (*end >= '0' && *end <= '9')
                    last = std::strtoull(end, nullptr, 10);
                else
                    last = total ? total - 1 : 0;
                return true;
            }
            pos = req.find("\r\n", line);
        }
        return false;
    }

    bool send_head(sock_t s, int code, const std::string& extra, size_t length) {
        std::string h = "HTTP/1.1 " + std::to_string(code) + " " + reason_phrase(code) + "\r\n";
        h += extra;
        h += "Content-Length: " + std::to_string(length) + "\r\n";
        h += "Connection: close\r\n\r\n";
        return send_all(s, h.data(), h.size());
    }

    // Svarar aldrig: väntar tills klienten ger upp eller servern stoppas.
    void stay_silent(sock_t s) {
        char buf[256];
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (!stop_ && std::chrono::steady_clock::now() < deadline) {
            if (!readable(s, 50)) continue;
            if (recv_some(s, buf, static_cast<int>(sizeof buf)) <= 0) return;
        }
    }

    void serve(sock_t s) {
        std::string req;
        const Read r = read_request(s, req);
        if (r == Read::NotHttp) {
            send_head(s, 400, "", 0);
            close_gracefully(s);
            return;
        }
        if (r == Read::Ok) respond(s, req);
        close_gracefully(s);
    }

    void respond(sock_t s, const std::string& req) {
        const size_t sp1 = req.find(' ');
        const size_t sp2 = sp1 == std::string::npos ? sp1 : req.find(' ', sp1 + 1);
        if (sp2 == std::string::npos) { send_head(s, 400, "", 0); return; }
        const std::string path = req.substr(sp1 + 1, sp2 - sp1 - 1);

        if (path == "/r") {
            send_head(s, 302, "Location: " + url("/f") + "\r\n", 0);
            return;
        }
        if (path != "/f") { send_head(s, 404, "", 0); return; }

        const uint64_t total = body_.size();
        uint64_t first = 0, last = 0;
        const bool ranged = parse_range(req, total, first, last);

        std::vector<Rule> rules;
        {
            std::lock_guard<std::mutex> lk(m_);
            rules = rules_;
        }
        const uint64_t start = ranged ? first : 0;
        for (const Rule& ru : rules) {
            if (start < ru.lo || start >= ru.hi) continue;
            if (ru.status == 0) { stay_silent(s); return; }
            if (ru.status == 200) { send_whole(s); return; }
            send_head(s, ru.status, "", 0);
            return;
        }

        if (!ranged) { send_whole(s); return; }
        if (first >= total) {
            send_head(s, 416, "Content-Range: bytes */" + std::to_string(total) + "\r\n", 0);
            return;
        }
        if (last >= total) last = total - 1;
        if (last < first) { send_head(s, 416, "", 0); return; }
        const size_t n = static_cast<size_t>(last - first + 1);
        const std::string cr = "Content-Range: bytes " + std::to_string(first) + "-" +
                               std::to_string(last) + "/" + std::to_string(total) + "\r\n";
        if (!send_head(s, 206, cr, n)) return;
        send_all(s, reinterpret_cast<const char*>(body_.data() + first), n);
    }

    void send_whole(sock_t s) {
        if (!send_head(s, 200, "", body_.size())) return;
        send_all(s, reinterpret_cast<const char*>(body_.data()), body_.size());
    }

    std::vector<uint8_t>             body_;
    sock_t                           listen_ = kBadSock;
    int                              port_   = 0;
    std::atomic<bool>                stop_{ false };
    std::thread                      acceptor_;
    std::list<std::unique_ptr<Conn>> conns_;   // bara acceptTråden och stop() rör den
    std::mutex                       m_;
    std::vector<Rule>                rules_;
};

// ---------------------------------------------------------------------------
// Syntetisk COPC-fil, byggd i minnet och serverad av servern ovan.
//
// Tillräckligt konform för att open_url() ska lyckas: header, copc info,
// LAZ-VLR, noderna och hierarkin sist. Utbredningen ÄR kuben, så
// read_copc_index() har inget att pröva och läser inga seed-punkter.
//
//   0      LAS 1.4-header, 375 byte, punktformat 6 med LAZ-biten
//   375    copc info-VLR, 54 + 160 byte
//   589    LAZ-VLR, 54 + 40 byte (punktdatan börjar på 683)
//   683    fem nodchunkar om 64 byte vardera: roten och fyra på nivå 1
//   1003   hierarkin, fem poster om 32 byte
//   1163   slut
//
// Nodchunkarna är godtyckliga byte. I proven som läser noder kommer felet före
// avkodningen, så innehållet rörs aldrig.
#ifdef HLAS_HAVE_LAZ

constexpr int      kNodes     = 5;
constexpr uint32_t kNodePts   = 10;
constexpr uint64_t kChunkSize = 64;
constexpr double   kCubeMid   = 100.0;     // kuben är 0–200 på alla tre axlar
constexpr double   kCubeHalf  = 100.0;

struct SyntheticCopc {
    std::vector<uint8_t> bytes;
    uint64_t hier_at   = 0;
    uint64_t hier_size = 0;
    uint64_t node_at[kNodes] = {};
};

SyntheticCopc build_synthetic_copc() {
    using namespace HLas::detail;

    constexpr uint64_t kHeader  = 375;
    constexpr uint64_t kInfoAt  = kHeader;
    constexpr uint64_t kLazAt   = kInfoAt + 54 + testdata::kCopcInfoSize;
    constexpr uint64_t kChunkAt = kLazAt + kLazVlrHeaderSize + laz_vlr_payload(6);
    constexpr uint64_t kHierAt  = kChunkAt + kNodes * kChunkSize;
    constexpr uint64_t kHierLen = kNodes * kCopcEntrySize;
    constexpr uint16_t kRecLen  = 30;
    constexpr double   kScale   = 0.01;
    static_assert(kChunkAt == 683 && kHierAt + kHierLen == 1163,
                  "layouten i kommentaren ovan");

    SyntheticCopc s;
    s.hier_at   = kHierAt;
    s.hier_size = kHierLen;
    s.bytes.assign(static_cast<size_t>(kHierAt + kHierLen), 0);
    auto& b = s.bytes;

    // Headern: utbredningen är kuben.
    testdata::CopcHeaderFields hf;
    hf.offset_to_points = static_cast<uint32_t>(kChunkAt);
    hf.num_vlrs         = 2;                                     // copc + LAZ
    hf.record_length    = kRecLen;
    hf.scale            = kScale;
    hf.max_x = hf.max_y = hf.max_z = 2 * kCubeHalf;
    hf.point_count      = static_cast<uint64_t>(kNodes) * kNodePts;
    testdata::put_copc_header(b, hf);

    // copc info-VLR, spacing 1.
    testdata::put_copc_info(b, kInfoAt, kCubeMid, kCubeMid, kCubeMid, kCubeHalf, 1.0,
                            kHierAt, kHierLen);

    // LAZ-VLR: samma byggare som skrivaren använder.
    build_laz_vlr(b.data() + kLazAt, 6);

    // Noderna: roten och de fyra kvadranterna på nivå 1 (z = 0).
    struct Key { int32_t l, x, y; };
    const Key keys[kNodes] = { {0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {1, 0, 1}, {1, 1, 1} };
    for (int i = 0; i < kNodes; ++i) {
        const uint64_t at = kChunkAt + static_cast<uint64_t>(i) * kChunkSize;
        s.node_at[i] = at;
        for (uint64_t k = 0; k < kChunkSize; ++k)
            b[static_cast<size_t>(at + k)] = static_cast<uint8_t>(k * 7 + static_cast<uint64_t>(i));

        testdata::put_copc_entry(b, kHierAt + static_cast<uint64_t>(i) * kCopcEntrySize,
                                 keys[i].l, keys[i].x, keys[i].y, 0, at,
                                 static_cast<int32_t>(kChunkSize),
                                 static_cast<int32_t>(kNodePts));
    }
    return s;
}

bool ends_with(const std::string& s, const std::string& tail) {
    return s.size() >= tail.size() &&
           s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

// Ett rent tillstånd: ingen kod, ingen klass, ingen text.
bool clean(const HLas::CopcReader& r) {
    return r.last_http_status() == 0 &&
           r.last_net_error() == HLas::NetError::None &&
           r.last_error().empty();
}

bool sink_none(void*, const HLas::PointView&) { return true; }

// Hela kuben som rektangel och som polygon: urvalet väljer alla fem noder.
constexpr uint64_t kBufPoints = 1000;

enum Op { kRegion, kRegionStream, kPolygon, kPolygonStream, kDem, kOpCount };

const char* op_name(int op) {
    switch (op) {
        case kRegion:        return "read_region";
        case kRegionStream:  return "read_region_streaming";
        case kPolygon:       return "read_polygon";
        case kPolygonStream: return "read_polygon_streaming";
        default:             return "generate_dem";
    }
}

uint64_t run_op(int op, const HLas::CopcReader& r, int threads) {
    const double px[] = { 10, 190, 190, 10 }, py[] = { 10, 10, 190, 190 };
    // Heapen: Windows-stacken är 1 MB.
    std::vector<uint8_t> buf(static_cast<size_t>(kBufPoints) * r.header().point_record_length);
    switch (op) {
        case kRegion:
            return r.read_region(0, 0, 200, 200, buf.data(), kBufPoints, nullptr, -1, threads);
        case kRegionStream:
            return r.read_region_streaming(0, 0, 200, 200, sink_none, nullptr, nullptr, -1, threads);
        case kPolygon:
            return r.read_polygon(px, py, 4, buf.data(), kBufPoints, nullptr, -1, threads);
        case kPolygonStream:
            return r.read_polygon_streaming(px, py, 4, sink_none, nullptr, nullptr, -1, threads);
        default: {
            // Rutnätet lämnas ut också när noderna felade — det är då tomt på
            // höjder men har sin form. Felsignalen är last_error(), så det
            // finns inget punktantal att svara med här.
            (void)r.generate_dem(px, py, 4, 10.0, HLas::DemFill::None,
                                 nullptr, -1, threads);
            return 0;
        }
    }
}

#endif // HLAS_HAVE_LAZ

HLas::NetworkSettings loopback_settings(int timeout_scale = 100) {
    HLas::NetworkSettings s;
    // Annars går proven via en proxy i miljön, och den kan inte nå 127.0.0.1.
    s.proxy_mode    = HLas::NetworkSettings::ProxyMode::None;
    s.timeout_scale = timeout_scale;
    return s;
}

} // namespace
#endif // HLAS_HAVE_NET

int test_net_errors() {
    int fails = 0;
    printf("test_net_errors:\n");

    // ---- Utan server: gäller i alla byggen ----

    // En lokal fil som saknas är inte ett nätfel.
    {
        HLas::CopcReader r;
        CHECK(r.open("finns-inte.copc.laz") == HLas::Status::FileNotFound);
        CHECK(!r.last_error().empty());
        CHECK(r.last_http_status() == 0);
        CHECK(r.last_net_error() == HLas::NetError::None);
    }

    // En flyttad-från läsare har ingen Impl, och ska ändå svara.
    {
        HLas::CopcReader a;
        HLas::CopcReader b(std::move(a));
        CHECK(a.last_http_status() == 0);                        // NOLINT: flyttad-från är avsikten
        CHECK(a.last_net_error() == HLas::NetError::None);
        CHECK(b.last_http_status() == 0);
        CHECK(b.last_net_error() == HLas::NetError::None);
    }

#ifndef HLAS_HAVE_NET
    // Utan nät finns varken servern eller klassningen. open_url säger det, och
    // koden och klassen står kvar på noll — felet kom inte ur en begäran.
    {
        HLas::CopcReader r;
        CHECK(r.open_url("http://127.0.0.1:1/f") == HLas::Status::LazNotSupported);
        CHECK(!r.last_error().empty());
        CHECK(r.last_http_status() == 0);
        CHECK(r.last_net_error() == HLas::NetError::None);
    }
    if (fails == 0)
        printf("  OK — 0/None utan nät, open_url ger LazNotSupported\n");
#else

    // ---- Server ----

#ifdef HLAS_HAVE_LAZ
    const SyntheticCopc synth = build_synthetic_copc();
    std::vector<uint8_t> body = synth.bytes;
#else
    // Utan LAZ går ingen COPC-fil att öppna, men det räcker för proven som
    // stannar vid uppkopplingen och för källan direkt.
    std::vector<uint8_t> body(1163, 0x5A);
#endif

    LocalHttpServer srv;
    if (!srv.start(body)) {
        printf("  FAIL: servern kunde inte starta (line %d)\n", __LINE__);
        return fails + 1;
    }
    const std::string url = srv.url("/f");

    // 1. Felkoden når anroparen, och den finns i texten.
    {
        const int codes[] = { 401, 403, 404, 410, 429, 503 };
        for (int code : codes) {
            srv.clear_rules();
            srv.rule_all(code);
            HLas::CopcReader r;
            r.set_network_settings(loopback_settings());
            CHECK(r.open_url(url.c_str()) == HLas::Status::FileOpenFailed);
            CHECK(!r.is_open());
            CHECK(r.last_http_status() == code);
            CHECK(r.last_net_error() == HLas::NetError::None);
            CHECK(r.last_error() == "server returned HTTP " + std::to_string(code));
        }
    }

    // 2. 200 i stället för 206: servern svarade, men inte som begärt. Den
    //    verkliga koden lämnas ut, och det är inget nätfel.
    {
        srv.clear_rules();
        srv.rule_all(200);
        HLas::CopcReader r;
        r.set_network_settings(loopback_settings());
        CHECK(r.open_url(url.c_str()) == HLas::Status::FileOpenFailed);
        CHECK(r.last_http_status() == 200);
        CHECK(r.last_net_error() == HLas::NetError::None);
        CHECK(r.last_error() == "server ignored Range (HTTP 200, expected 206)");
    }

    // 3. Koden är slutmålets, efter omdirigeringen.
    {
        srv.clear_rules();
        srv.rule_all(404);
        HLas::CopcReader r;
        r.set_network_settings(loopback_settings());
        CHECK(r.open_url(srv.url("/r").c_str()) == HLas::Status::FileOpenFailed);
        CHECK(r.last_http_status() == 404);
        CHECK(r.last_net_error() == HLas::NetError::None);
        CHECK(r.last_error() == "server returned HTTP 404");
    }

    // 4. Nekad uppkoppling: ingen kod, klassen Connect. FÖRVALDA tidsgränser —
    //    Windows försöker om i ungefär två sekunder mot en stängd loopbackport,
    //    och med en tidsgräns på en sekund blev det här Timeout.
    {
        const int port = closed_port();
        CHECK(port != 0);
        HLas::CopcReader r;
        r.set_network_settings(loopback_settings());
        const std::string dead = "http://127.0.0.1:" + std::to_string(port) + "/f";
        CHECK(r.open_url(dead.c_str()) == HLas::Status::FileOpenFailed);
        CHECK(r.last_http_status() == 0);
        CHECK(r.last_net_error() == HLas::NetError::Connect);
        CHECK(!r.last_error().empty());
    }

    // 5. Tyst server och en sekunds tidsgräns: Timeout, och texten är libcurls.
    {
        srv.clear_rules();
        srv.rule_all(0);
        HLas::CopcReader r;
        r.set_network_settings(loopback_settings(1));
        CHECK(r.open_url(url.c_str()) == HLas::Status::FileOpenFailed);
        CHECK(r.last_http_status() == 0);
        CHECK(r.last_net_error() == HLas::NetError::Timeout);
        CHECK(r.last_error() == "Timeout was reached");
    }

    // 6. https mot en server som talar klartext: handskakningen felar, och det är
    //    TLS och inte uppkopplingen. Hoppas över när libcurl byggts utan TLS.
    if (curl_version_info(CURLVERSION_NOW)->features & CURL_VERSION_SSL) {
        srv.clear_rules();
        HLas::CopcReader r;
        r.set_network_settings(loopback_settings());
        const std::string tls = "https://127.0.0.1:" + std::to_string(srv.port()) + "/f";
        CHECK(r.open_url(tls.c_str()) == HLas::Status::FileOpenFailed);
        CHECK(r.last_http_status() == 0);
        CHECK(r.last_net_error() == HLas::NetError::Tls);
        CHECK(!r.last_error().empty());
    } else {
        printf("  SKIP — libcurl saknar TLS, https-provet hoppas över\n");
    }

    // 14. Källan direkt: felet följer med read(), och nästa lyckade read() lämnar
    //     inget kvar. Utan nollställning i read() hade koden hängt med.
    {
        srv.clear_rules();
        srv.rule(100, 200, 503);
        srv.rule(300, 400, 200);
        srv.rule(500, 600, 0);

        HLas::detail::HttpByteSource src;
        CHECK(src.open(url.c_str(), nullptr, nullptr, loopback_settings(1)) ==
              HLas::detail::ErrorCode::Ok);
        CHECK(src.size() == body.size());

        std::vector<uint8_t> buf(64);

        CHECK(!src.read(100, 50, buf.data()));
        auto f = src.last_failure();
        CHECK(f.http_status == 503);
        CHECK(f.net_error == static_cast<uint8_t>(HLas::NetError::None));
        CHECK(f.message == "server returned HTTP 503");
        CHECK(src.last_error() == f.message);

        // Ett lyckat anrop efter ett misslyckat är tomt.
        CHECK(src.read(700, 50, buf.data()));
        f = src.last_failure();
        CHECK(f.http_status == 0 && f.net_error == 0 && f.message.empty());

        CHECK(!src.read(300, 50, buf.data()));
        f = src.last_failure();
        CHECK(f.http_status == 200);
        CHECK(f.net_error == 0);
        CHECK(f.message == "server ignored Range (HTTP 200, expected 206)");

        // En tidsgräns har ingen kod, och ett svar mitt i kroppen hade inte heller.
        CHECK(!src.read(500, 50, buf.data()));
        f = src.last_failure();
        CHECK(f.http_status == 0);
        CHECK(f.net_error == static_cast<uint8_t>(HLas::NetError::Timeout));
        CHECK(f.message == "Timeout was reached");

        // Källan klarar en läsning efter en tidsgräns.
        CHECK(src.read(700, 50, buf.data()));
        f = src.last_failure();
        CHECK(f.http_status == 0 && f.net_error == 0 && f.message.empty());
        CHECK(std::memcmp(buf.data(), body.data() + 700, 50) == 0);
    }

#ifdef HLAS_HAVE_LAZ

    // 7. En lyckad open_url efter ett fel lämnar ingenting kvar — också när den
    //    går genom en omdirigering.
    {
        HLas::CopcReader r;
        r.set_network_settings(loopback_settings());

        srv.clear_rules();
        srv.rule_all(503);
        CHECK(r.open_url(url.c_str()) == HLas::Status::FileOpenFailed);
        CHECK(r.last_http_status() == 503);

        srv.clear_rules();
        CHECK(r.open_url(url.c_str()) == HLas::Status::Ok);
        CHECK(r.is_open());
        CHECK(r.node_count() == kNodes);
        CHECK(clean(r));

        // VLR:erna ur headern: copc info och LAZ-VLR:en, i filordning, och
        // datan är filens egna byte. En källa över nätet har ingen mappad fil
        // att peka in i, så läsaren måste hålla blocket själv.
        CHECK(r.vlr_count() == 2);
        if (r.vlr_count() == 2) {
            const HLas::VlrInfo v0 = r.vlr(0), v1 = r.vlr(1);
            CHECK(std::strncmp(v0.user_id, "copc", 16) == 0);
            CHECK(v0.record_id == 1 && v0.data_size == 160);
            CHECK(v0.data && std::memcmp(v0.data, body.data() + 375 + 54, 160) == 0);
            CHECK(std::strncmp(v1.user_id, "laszip encoded", 16) == 0);
            CHECK(v1.record_id == 22204);
            CHECK(v1.data && v1.data_size > 0 &&
                  std::memcmp(v1.data, body.data() + 375 + 54 + 160 + 54,
                              static_cast<size_t>(v1.data_size)) == 0);
        }
        // Utanför listan: en tom VlrInfo, inte en pekare någonstans.
        CHECK(r.vlr(2).data == nullptr && r.vlr(2).data_size == 0);

        // En flyttad läsare tar VLR:erna med sig, och den flyttade-från har inga.
        {
            HLas::CopcReader moved(std::move(r));
            CHECK(moved.vlr_count() == 2);
            CHECK(moved.vlr(0).data &&
                  std::memcmp(moved.vlr(0).data, body.data() + 375 + 54, 160) == 0);
            CHECK(r.vlr_count() == 0);
            CHECK(r.vlr(0).data == nullptr);
            // close() tömmer listan.
            moved.close();
            CHECK(moved.vlr_count() == 0);
            r = std::move(moved);
        }
        r.set_network_settings(loopback_settings());
        CHECK(r.open_url(url.c_str()) == HLas::Status::Ok);

        // Och tvärtom: ett fel efter ett lyckat öppnande gör inte läsaren öppen.
        srv.rule_all(404);
        CHECK(r.open_url(url.c_str()) == HLas::Status::FileOpenFailed);
        CHECK(!r.is_open());
        CHECK(r.last_http_status() == 404);

        srv.clear_rules();
        CHECK(r.open_url(srv.url("/r").c_str()) == HLas::Status::Ok);
        CHECK(clean(r));

        // Ett nätfel nollställer också koden: först en kod, sedan ingen.
        srv.rule_all(503);
        CHECK(r.open_url(url.c_str()) == HLas::Status::FileOpenFailed);
        CHECK(r.last_http_status() == 503);
        const int port = closed_port();
        const std::string dead = "http://127.0.0.1:" + std::to_string(port) + "/f";
        CHECK(r.open_url(dead.c_str()) == HLas::Status::FileOpenFailed);
        CHECK(r.last_http_status() == 0);
        CHECK(r.last_net_error() == HLas::NetError::Connect);
        srv.clear_rules();
    }

    // 8. Hierarkin svarar 503: Status är oförändrad (CorruptFile), men koden och
    //    källans text finns kvar.
    {
        srv.clear_rules();
        srv.rule(synth.hier_at, synth.hier_at + synth.hier_size, 503);
        HLas::CopcReader r;
        r.set_network_settings(loopback_settings());
        CHECK(r.open_url(url.c_str()) == HLas::Status::CorruptFile);
        CHECK(!r.is_open());
        CHECK(r.last_http_status() == 503);
        CHECK(r.last_net_error() == HLas::NetError::None);
        CHECK(ends_with(r.last_error(), "server returned HTTP 503"));
        srv.clear_rules();
    }

    // Öppnar en läsare mot den friska servern, med den tidsgräns provet ber om.
    auto open_reader = [&](HLas::CopcReader& r, int timeout_scale) {
        srv.clear_rules();
        r.set_network_settings(loopback_settings(timeout_scale));
        return r.open_url(url.c_str()) == HLas::Status::Ok;
    };
    auto fail_nodes = [&](int status) {
        srv.clear_rules();
        for (int i = 0; i < kNodes; ++i)
            srv.rule(synth.node_at[i], synth.node_at[i] + kChunkSize, status);
    };

    // 9 + 10. Varje läsfunktion, med en och fyra trådar: koden och den exakta
    //         texten. Felet uppstår i en klonad källa, ofta på en annan tråd.
    for (int op = 0; op < kOpCount; ++op) {
        for (int threads : { 1, 4 }) {
            HLas::CopcReader r;
            CHECK(open_reader(r, 100));
            fail_nodes(503);
            const uint64_t n = run_op(op, r, threads);
            if (n != 0 ||
                r.last_http_status() != 503 ||
                r.last_net_error() != HLas::NetError::None ||
                r.last_error() != "could not read node: server returned HTTP 503") {
                printf("  FAIL: %s, %d trådar: n=%llu status=%ld net=%d '%s' (line %d)\n",
                       op_name(op), threads, static_cast<unsigned long long>(n),
                       r.last_http_status(), static_cast<int>(r.last_net_error()),
                       r.last_error().c_str(), __LINE__);
                ++fails;
            }
            srv.clear_rules();
        }
    }

    // 9. Olika kod per nod, fyra trådar: koden är EN av dem och texten är samma
    //    felets — de får inte komma från olika noder.
    {
        const int codes[kNodes] = { 503, 429, 401, 503, 429 };
        HLas::CopcReader r;
        CHECK(open_reader(r, 100));
        srv.clear_rules();
        for (int i = 0; i < kNodes; ++i)
            srv.rule(synth.node_at[i], synth.node_at[i] + kChunkSize, codes[i]);
        CHECK(run_op(kRegionStream, r, 4) == 0);
        const long s = r.last_http_status();
        CHECK(s == 503 || s == 429 || s == 401);
        CHECK(r.last_net_error() == HLas::NetError::None);
        CHECK(r.last_error() == "could not read node: server returned HTTP " + std::to_string(s));
        srv.clear_rules();
    }

    // 9. En nod som svarar 200 i stället för 206 ger 200, inte en nätklass.
    {
        HLas::CopcReader r;
        CHECK(open_reader(r, 100));
        fail_nodes(200);
        CHECK(run_op(kRegionStream, r, 1) == 0);
        CHECK(r.last_http_status() == 200);
        CHECK(r.last_net_error() == HLas::NetError::None);
        CHECK(r.last_error() ==
              "could not read node: server ignored Range (HTTP 200, expected 206)");
        srv.clear_rules();
    }

    // 11. Tysta noder och en sekunds tidsgräns: Timeout utan kod. Uppkopplingen
    //     som öppnade läsaren och klonerna svarade; det är noderna som tiger.
    for (int threads : { 1, 4 }) {
        HLas::CopcReader r;
        CHECK(open_reader(r, 1));
        fail_nodes(0);
        const uint64_t n = run_op(kRegionStream, r, threads);
        CHECK(n == 0);
        CHECK(r.last_http_status() == 0);
        CHECK(r.last_net_error() == HLas::NetError::Timeout);
        CHECK(r.last_error() == "could not read node: Timeout was reached");
        srv.clear_rules();
    }

    // 12. Vad som nollställer koden — och vad som inte gör det.
    {
        HLas::CopcReader r;
        CHECK(open_reader(r, 100));

        fail_nodes(503);
        CHECK(run_op(kRegionStream, r, 1) == 0);
        CHECK(r.last_http_status() == 503);

        // estimate() gör ingen HTTP och rör inte felet.
        const auto est = r.estimate(0, 0, 200, 200);
        CHECK(est.node_count == kNodes);
        CHECK(r.last_http_status() == 503);
        CHECK(r.last_net_error() == HLas::NetError::None);
        CHECK(!r.last_error().empty());

        // En läsning som inte träffar några noder är ett nytt anrop och lyckas.
        std::vector<uint8_t> buf(static_cast<size_t>(kBufPoints) * r.header().point_record_length);
        CHECK(r.read_region(1000, 1000, 1100, 1100, buf.data(), kBufPoints) == 0);
        CHECK(clean(r));

        // close() nollställer.
        CHECK(run_op(kRegionStream, r, 1) == 0);
        CHECK(r.last_http_status() == 503);
        r.close();
        CHECK(clean(r));
        CHECK(!r.is_open());

        // En läsare som flyttas bär felet med sig och lämnar en ren efter sig.
        CHECK(open_reader(r, 100));
        fail_nodes(503);
        CHECK(run_op(kRegion, r, 1) == 0);
        CHECK(r.last_http_status() == 503);
        HLas::CopcReader moved(std::move(r));
        CHECK(moved.last_http_status() == 503);
        CHECK(r.last_http_status() == 0);                        // NOLINT: flyttad-från är avsikten
        CHECK(r.last_net_error() == HLas::NetError::None);
        CHECK(r.last_error().empty());
        srv.clear_rules();
    }

    // 13. Olika kod per nod, upprepat: trådarnas inbördes ordning ändras mellan
    //     varven, men koden ska alltid vara EN av dem och texten samma felets.
    {
        const int codes[kNodes] = { 503, 429, 401, 410, 403 };
        HLas::CopcReader r;
        CHECK(open_reader(r, 100));
        bool consistent = true;
        for (int round = 0; round < 20; ++round) {
            srv.clear_rules();
            for (int i = 0; i < kNodes; ++i)
                srv.rule(synth.node_at[i], synth.node_at[i] + kChunkSize, codes[i]);
            run_op(round % 2 ? kPolygonStream : kRegionStream, r, 4);
            const long s = r.last_http_status();
            bool member = false;
            for (int c : codes) member = member || (s == c);
            if (!member || r.last_net_error() != HLas::NetError::None ||
                r.last_error() != "could not read node: server returned HTTP " + std::to_string(s))
                consistent = false;
        }
        CHECK(consistent);
        srv.clear_rules();
    }

#endif // HLAS_HAVE_LAZ

    srv.stop();

    if (fails == 0) {
#ifdef HLAS_HAVE_LAZ
        printf("  OK — koden och klassen följer med från open_url och varje läsning,"
               " också från klonade källor\n");
#else
        printf("  OK — koden och klassen följer med från open_url och från källan;"
               " läsningarna prövas inte utan LAZ\n");
#endif
    }
#endif // HLAS_HAVE_NET

    return fails;
}
