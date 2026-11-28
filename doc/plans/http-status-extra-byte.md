# Plan: HTTP-status vid fel, och extra byte i FULL

Underlag: [doc/requests/REQ2.md](../requests/REQ2.md). Radnummer gäller trädet på `049bf96`.

Planen har två delar som inte beror på varandra och kan taggas var för sig.

**Läget:** del 1 gjordes i 1.1.6 och del 2 i 1.1.7. Del 2 blev större än planen
nedan: punktformat 8 läses och skrivs också, RGB, NIR och Byte14 får sin kontext ur
`item_context()` och inte ur scannerkanalen, och `Point14Decoder` rättades för byte
tillbaka till en använd kanal. De gyllene vektorerna togs fram med referensen genom ett
skript utanför repot. Beslut B4 gäller alltså inte längre.

## 1. Bakgrund och mål

**Del 1 — `CopcReader` säger varför en begäran misslyckades.** Tre saker ska nå anroparen:

- `long CopcReader::last_http_status() const`
- källans egen text i `last_error()`, t.ex. `could not read node: Timeout was reached`
- ett eget litet enum för fel utan HTTP-svar (uppkoppling / tidsgräns / TLS / annat)

Det gäller `open_url()` och varje läsning, också när felet uppstod i en klonad källa på en
annan tråd. `Status`-värdena ändras inte, och en lokal fil ger samma texter som i dag.

**Del 2 — FULL bevarar extra byte i punktformat 6 och 7**, i `LasWriter` och `LazWriter`.
Extra Bytes-VLR:en (`LASF_Spec`/4) följer med, och en `Byte14Encoder` byggs.

### Fynd som ändrar del 2: avkodaren är fel

Underlaget utgår från att `Byte14Decoder` fungerar och bara behöver en spegel. Det stämmer
inte. Jämfört med referensimplementationens källkod:

1. **Byte14 har ett lager per extra byte.** Referensen läser och skriver N lagerlängder
   (uint32), har en aritmetisk kodare per byte, och ett lager som aldrig ändrats har längd 0.
   `Byte14Decoder` läser i stället EN längd och avkodar alla byte ur EN ström
   ([byte14.cpp:7-10](../../src/core/laz/byte14.cpp#L7-L10), `21-38`, `51-56`).
   För N ≥ 2 hamnar lagerhuvudet 4·(N−1) byte fel, och eftersom alla items längder läses
   före all data ([laz_reader.cpp:121-146](../../src/core/laz_reader.cpp#L121-L146)) läses
   också Point14:s lager från fel ställe. En LAZ- eller COPC-fil i format 6–7 med två eller
   fler extra byte läses alltså i dag **helt till skräp**, inte bara i de extra byten.
   Sviten har inget Byte14-prov, så det har aldrig synts.
2. **Byte14 har samma kanalbytesegenhet som RGB14.** I referensen sätts
   `last_item = contexts[current].last_item` bara INNE i grenen för en oanvänd kanal.
   [byte14.cpp:48](../../src/core/laz/byte14.cpp#L48) har raden utanför — samma fel som
   RGB14 hade före 1.1.2.
3. **RGBNIR14 (format 8) har samma felklass**: referensen har två lagerlängder (RGB och
   NIR), HLas kör `RGB14Decoder` med en ([laz_reader.cpp:25](../../src/core/laz_reader.cpp#L25)).
   Utanför den här planen, se beslut B4.

Del 2 börjar därför med att rätta avkodaren. En kodare som speglade dagens avkodare hade
gett filer ingen annan läsare förstår — och vår egen rundgång hade varit nöjd.

⚠️ Referensen är läst på sin huvudgren, inte på den commit de gyllene vektorerna är låsta
till ([golden_ref.h:7](../../tests/golden_ref.h#L7)). Bekräftas när vektorerna genereras (B5).

## 2. Beslut för användaren

Planen är skriven efter rekommendationerna.

| | Fråga | Rekommendation | Alternativ |
|---|---|---|---|
| **B1** | Hur når Extra Bytes-VLR:en skrivaren? `Header` bär bara antalet VLR:er, och `CopcReader` lämnar inte ut dem alls. | Ny överlagring `create_like(path, source, mode, const VlrInfo* vlrs, uint32_t vlr_count)` i båda skrivarna, plus `CopcReader::vlr_count()`/`vlr(i)` i samma form som `Reader`. Skrivaren letar själv upp `LASF_Spec`/4 och ignorerar resten. Inget befintligt anrop ändrar betydelse. | (a) VLR-fält i `Header` — pekare med oklar livslängd i en struct som kopieras. (b) `create_like(path, const Reader&, mode)` — nytt beroende write → manager. |
| **B2** | Vad gör 3-argumentsvarianten med en källa som har extra byte? | Avvisar som i dag (`UnsupportedPointFormat`), med text som pekar på överlagringen. Ingen får tyst en fil utan fältbeskrivning. | Godta och skriva utan VLR. |
| **B3** | Rätta `Byte14Decoder` mot referensen? | Ja, krävs. Filer som lästes fel läses rätt; står i CHANGELOG som rättelse. | Inget rimligt. |
| **B4** | RGBNIR14 (format 8) | En rad under Buggar i TODO.md, ingen rättelse nu. Kräver NIR-lagrets modeller och ligger utanför underlaget. | Rätta i samma omgång. |
| **B5** | Gyllene vektorer för Byte14 | Användaren genererar `tests/golden_ref_eb.h` med generatorn utanför repot **innan del B startar** (fallen i avsnitt 9). Kanalbytesegenheten är ett delat missförstånd som rundgång aldrig ser. | Utan vektorer; enda externa provet blir `readlaz` för hand. |
| **B6** | Felklassen genom `core`, som inte ser `HLas.h` | `SourceFailure::net_error` är en `uint8_t` med värdet av publika `NetError`. Bara `net/` skriver, bara `manager/` läser. Ett enda enum. | Spegelenum i core + mappning. |
| **B7** | Hur felet kommer ut ur källan | Virtuell `ByteSource::last_failure()` med tomt förval. | `dynamic_cast` i manager. |
| **B8** | Bruten förbindelse (`SEND_ERROR`, `RECV_ERROR`, `GOT_NOTHING`, `PARTIAL_FILE`) | Räknas som `Connect` — åtgärden är densamma: vänta och försök igen. | `Other`. |
| **B9** | 200 i stället för 206, och 206 med fel intervall | Den verkliga koden (200 resp. 206) med `NetError::None`. | 0 och `Other`. |
| **B10** | Text vid HTTP-fel | `server returned HTTP 404` i stället för bibliotekets generiska text. | Generiska texten med koden tillagd. |
| **B11** | Nätfel medan indexet läses i `open_url` | Källans text läggs till; `Status` oförändrad (`CorruptFile`). | `FileOpenFailed` — ändrar beteende. |
| **B12** | libcurls headers i sviten | `tests/CMakeLists.txt` gör `find_package(CURL)` under `HLAS_ENABLE_NET`, så klassningen prövas mot de riktiga konstanterna. | Bara slutprov mot servern. |
| **B13** | Namn | `NetError`, `last_net_error()`, `last_http_status()`. | — |
| **B14** | UBSan för `src/core/laz/` | Körs av användaren på Linux före commit av del 2; finns inte i Windows-byggena. | — |
| **B15** | Format 0–3 med extra byte | Fortsatt avvisning i båda skrivarna: `FULL supports extra bytes only for point format 6 and 7`. | — |
| **B16** | VLR-ordning i LAZ | header, EB-VLR, LAZ-VLR. Läsare söker på user id/record id. ⚠️ Referensens ordning är inte kontrollerad. | LAZ-VLR först. |
| **B17** | EB-VLR:ens beskrivningsfält (32 byte) | `VlrInfo` bär det inte; skrivs som `"Extra Bytes"`. Datadelen kopieras byte för byte. | Utöka `VlrInfo`. |

## 3. Det som återanvänds

**Del 1**

- `make_curl_plan()`/`CurlPlan` ([curl_plan.h:19-123](../../src/net/curl_plan.h#L19-L123)) — mallen för ett prövbart beslut.
- `fail_close()` ([http_byte_source.cpp:233-236](../../src/net/http_byte_source.cpp#L233-L236)) — felet överlever `close()`.
- Stoppflaggan i `run_over_nodes` ([copc_reader.cpp:255-268](../../src/manager/copc_reader.cpp#L255-L268)): ett `false` stoppar nya noder, pågående körs klart.
- `SourcePool` (`copc_reader.cpp:198-236`). Klonar ALLTID upp till `max_connections−1`
  källor, även med en tråd, och `acquire()` tar `free_.back()` — också en enkeltrådad
  läsning går alltså oftast via en klon. Provservern måste klara minst fyra uppkopplingar.
- `begin_call()` (`:56`), `reset_keep_error()` (`:66-73`), `close()` (`:537-548`).
- `MemSource` och COPC-byggaren i `tests/test_copc.cpp:784-868`; `build_laz_vlr()` (`src/write/laz_header.h:75-120`).

**Del 2**

- `Byte14Context` (`byte14.h:11-15`) — delas av avkodare och kodare.
- `ISum8` (`integer_compressor.h:127-132`), `ArithmeticEncoder` (`arithmetic_encoder.h:24-91`).
- `RGB14Encoder` — mallen: `rgb14_encoder.cpp:72-85` (kanalbytet), `156-168` (längd och data).
- `Point14Encoder::finish_chunk`/`append_sizes`/`append_data` (`point14_encoder.cpp:531-577`).
- `append_chunk_layers` (`chunk_layers.h:26-42`).
- `detail::VlrHeader` (`src/core/las_types.h:68-75`, packad, 54 byte).
- `las_record_len()`, `writer_supported_format()` (`point_encode.h:44-70`).
- `Reader::vlr()` (`reader.cpp:505-520`) — formen `CopcReader::vlr()` kopierar.
- `read_head()` (`tests/test_las_writer.cpp:948-956`), `tmp_path`/`remove_utf8`/`fopen_utf8` i `test_data.h`.

## 4. Steg i ordning

### Steg 0 — samordnaren, före alla delar

**0.1 [include/HLas.h](../../include/HLas.h)**

(a) Efter `NetworkSettings` (efter rad 736):

```cpp
// Varför en hämtning över nätet misslyckades när det inte fanns något HTTP-svar.
// En egen grov indelning: den publika headern känner inte HTTP-lagret.
enum class NetError : uint8_t {
    None    = 0,  // lyckat anrop, servern svarade med en kod, eller felet var inte nätets
    Connect = 1,  // namnuppslag, nekad uppkoppling, eller förbindelsen bröts
    Timeout = 2,  // tidsgränsen för uppkoppling eller läsning nåddes
    Tls     = 3,  // TLS-handskakning, certifikat eller CA-lager
    Other   = 4,  // annat fel i HTTP-lagret, t.ex. för många omdirigeringar
};
```

(b) I `CopcReader`, efter `last_error()` (rad 792), med doc-kommentar enligt semantiken i 1.2:

```cpp
long     last_http_status() const;
NetError last_net_error() const;
uint32_t vlr_count() const;
VlrInfo  vlr(uint32_t index) const;
```

(c) I `LasWriter` (efter rad 1036) och `LazWriter` (efter rad 1104):

```cpp
Status create_like(const char* path, const Header& source, WriteMode mode,
                   const VlrInfo* vlrs, uint32_t vlr_count);
```

Kommentaren säger: bara `LASF_Spec`/4 förs över, listan kopieras vid anropet, ignoreras i LITE.

(d) Kommentarerna om extra byte uppdateras: `WriteMode::Full` (984-989), `LasWriter` (953-957), `create_like` (1029-1031).

**0.2 [src/core/byte_source.h](../../src/core/byte_source.h)** — `#include <string>` och:

```cpp
// Varför den senaste läsningen misslyckades, för källor som vet mer än false.
// Rena värden; core känner inget HTTP-bibliotek.
struct SourceFailure {
    long        http_status = 0;  // HTTP-svarets kod när ett svar ligger bakom felet
    uint8_t     net_error   = 0;  // värdet av HLas::NetError (0 = None)
    std::string message;          // källans egen text, tom om den saknar en
};
// i ByteSource:
// Gäller den senaste read() som returnerade false. Varje read() nollställer.
virtual SourceFailure last_failure() const { return {}; }
```

**0.3 `src/net/curl_failure.h` (ny)** — beslutet, i samma stil som `curl_plan.h`.
Includeordning: `"path_utf8.h"` FÖRST, sedan `<curl/curl.h>`, `"byte_source.h"`, `"HLas.h"`, `<cstdio>` (se avsnitt 7).

```cpp
inline NetError      net_error_for(CURLcode rc);
inline SourceFailure transfer_failure(CURLcode rc, long response_code);
```

`transfer_failure`:

- `rc` är `CURLE_OK` eller `CURLE_HTTP_RETURNED_ERROR`:
  - kod > 0 → `{kod, None, text}`; texten är `server returned HTTP %ld` för kod ≥ 400, annars `server ignored Range (HTTP %ld, expected 206)`
  - kod 0 → `{0, Other, curl_easy_strerror(rc)}`
- annars → `{0, net_error_for(rc), curl_easy_strerror(rc)}`. Koden ignoreras: en tidsgräns mitt i kroppen är Timeout, inte 206.

`net_error_for`:

| NetError | CURLcode |
|---|---|
| Connect | `COULDNT_RESOLVE_PROXY`, `COULDNT_RESOLVE_HOST`, `COULDNT_CONNECT`, `GOT_NOTHING`, `SEND_ERROR`, `RECV_ERROR`, `PARTIAL_FILE` |
| Timeout | `OPERATION_TIMEDOUT` |
| Tls | `SSL_CONNECT_ERROR`, `SSL_ENGINE_NOTFOUND`, `SSL_ENGINE_SETFAILED`, `SSL_CERTPROBLEM`, `SSL_CIPHER`, `PEER_FAILED_VERIFICATION`, `USE_SSL_FAILED`, `SSL_ENGINE_INITFAILED`, `SSL_CACERT_BADFILE`, `SSL_SHUTDOWN_FAILED`, `SSL_CRL_BADFILE`, `SSL_ISSUER_ERROR`, `SSL_PINNEDPUBKEYNOTMATCH`, `SSL_INVALIDCERTSTATUS`, `SSL_CLIENTCERT` |
| Other | allt annat |

⛔ `CURLE_SSL_CACERT` får inte stå med: den är ett alias för `PEER_FAILED_VERIFICATION`, och två lika case-värden är ett kompileringsfel.

**0.4 `src/core/laz/byte14_encoder.h` (ny)** — hela deklarationen i 2.2. Del B får ändra privata medlemmar, inte den publika delen.

**0.5 `CopcReader::vlr_count()`/`vlr()`** i [copc_reader.cpp](../../src/manager/copc_reader.cpp), före del A1 som sedan äger filen:

- `Impl` får `std::vector<uint8_t> vlr_block` och `std::vector<detail::Vlr> vlrs`.
- När `open_source` lyckas (rad 172-174) flyttas de lokala `head` och `vlrs` dit med `std::move`. Vektorns buffert följer med vid flytt, så `Vlr::data` förblir giltig — kommentera det.
- Töms i `reset_keep_error()` och `close()`.
- Prov i `tests/test_copc_reader.cpp`: med `kCopc` är antalet och varje VLR:s data lika med `Reader`:s på samma fil; en stängd och en flyttad läsare ger 0.

### Del 1

**1.1 (A1) `src/net/http_byte_source.h/.cpp`**

- `last_error_` ersätts av `detail::SourceFailure failure_`; `last_error()` returnerar `failure_.message`.
- `SourceFailure last_failure() const override { return failure_; }`.
- `fail_close(SourceFailure)` ersätter `fail_close(std::string)`; `close()` nollställer `failure_`.
- `#include "path_utf8.h"` före `<curl/curl.h>` (rad 4).
- `open()`:
  - rad 243, 249, 257 → `{0, 0, text}`; `curl_easy_init` får `Other`
  - rad 295-309: läs `CURLINFO_RESPONSE_CODE` även när `rc != CURLE_OK`; `rc != OK` eller kod ≠ 206 → `fail_close(transfer_failure(rc, code))`
  - rad 314-321 → `{206, None, dagens text}`
- `read()`:
  - nollställ `failure_` FÖRST (rad 328); de tidiga `return false` (329-332) lämnar den tom
  - rad 353-367 → `transfer_failure`
  - rad 373-389 → `{206, None, dagens text}`

**1.2 (A1) [src/manager/copc_reader.cpp](../../src/manager/copc_reader.cpp)**

- `Impl`: `mutable long last_http_status = 0;` och `mutable NetError last_net_error = NetError::None;`. `begin_call()` nollställer alla tre.
- Ny `void fail(const char* what, const detail::SourceFailure& f) const`: `last_error = what` (+ `": " + f.message` när den finns), kod och klass. Klassen kläms till `Other` om värdet är större.
- `close()` och slutet på `open_source` (rad 174) nollställer också kod och klass.
- `open_source`: rad 99, 108, 132, 141, 148 går genom `fail(dagens text, src->last_failure())`. För en lokal fil är felet tomt och texten oförändrad.
- `open_url` (rad 516-519): källans text när den finns, annars `error_message(ec)`, som i dag — men via `fail` så att kod och klass följer med.
- `fetch_and_decompress` (rad 283-301) får `detail::SourceFailure& failure`. ⛔ Fylls FÖRE `pool.release(src)` (rad 296) — efter release kan en annan tråd ha lånat källan och skrivit över felet.
- Ny i den anonyma namnrymden:
  ```cpp
  struct NodeFailure { std::mutex m; bool set = false; detail::SourceFailure f;
                       void record(detail::SourceFailure&& x); };  // första vinner
  ```
  `collect` (342-346), `stream` (423-427) och `generate_dem` (760-765): `err_mtx` och den fasta texten ersätts av `nf.record(...)`; `return false`.
- Efter `run_over_nodes`, när trådarna är joinade: `if (nf.set) fail("could not read node", nf.f);`. `Impl` skrivs då aldrig från arbetstrådar, och texten finns på ETT ställe i stället för tre.
- `estimate()`/`estimate_polygon()` rörs inte — de gör ingen HTTP.

**Semantik** (står i `HLas.h` och CLAUDE.md):

- **0/None:** efter lyckat anrop, för lokal fil, i bygge utan nät, och när felet inte kom ur en begäran (tom URL, uppgifter över http, trasig data).
- **Nollställs:** `begin_call()`, `close()`, `open()`, `open_url()`, och när `open_source` lyckas.
- **Omdirigeringar:** koden är slutmålets. För många hopp ger 0/Other.
- **200 i stället för 206** ger 200; 206 med fel intervall eller kort svar ger 206.
- **Index och hierarkisidor** läses i `open_url` och sätts där.
- **Flera fel:** det som först tar låset — inte den första noden i ordning.
- **Proxy:** proxyns egen kod (CONNECT) räknas inte som serverns.

**1.3 (A2) `tests/CMakeLists.txt`** — efter rad 22, plus `test_net_errors.cpp` i källistan:

```cmake
if(HLAS_ENABLE_NET)
    find_package(CURL REQUIRED)
    target_link_libraries(HLas_tests PRIVATE CURL::libcurl)
    if(WIN32)
        target_link_libraries(HLas_tests PRIVATE ws2_32)
    endif()
endif()
```

**1.4 (A2) `tests/test_net_settings.cpp`** — beslutsproven för `curl_failure.h` (avsnitt 9).

**1.5 (A2) `tests/test_net_errors.cpp` (ny)** — `int test_net_errors()`. Serverdelen under `#ifdef HLAS_HAVE_NET`; utan nät prövas bara 0/None och `open_url` → `LazNotSupported`.

Includeordning på Windows: `"test_data.h"` först, sedan `<winsock2.h>`, `<ws2tcpip.h>`. POSIX: `<sys/socket.h>`, `<netinet/in.h>`, `<unistd.h>`, `<sys/select.h>`.

*`LocalHttpServer`*

- Binder `127.0.0.1:0`, porten ur `getsockname`. `WSAStartup` en gång på Windows.
- Accepttråd med `select` (50 ms) och stoppflagga; en tråd per uppkoppling, EN begäran per uppkoppling, `Connection: close`.
- Begäran som inte börjar med A–Z → `400` direkt (TLS-provet). Annars läses till `\r\n\r\n` (högst 8 kB); sökväg och `Range: bytes=a-b` tolkas, header-namnet skiftlägesokänsligt.
- Regler bakom mutex, ändringsbara mellan proven: felkod (eller tystnad vid 0) för Range vars start ligger i `[fail_lo, fail_hi)`; kod per nodoffset; "ignorera Range" → 200 med hela kroppen; `/r` → 302 till `/f`; annars 206 med `Content-Range`.
- `send` i slinga; `MSG_NOSIGNAL` där den finns, `SO_NOSIGPIPE` på `__APPLE__`. `stop()` joinar allt. Inga filer skrivs.

*`build_synthetic_copc()`* — layouten ur `test_copc.cpp:810-868`: 375 byte LAS 1.4-header (format `6|0x80`, 30 byte, 2 VLR:er, punktdata på 683), copc info, LAZ-VLR via `build_laz_vlr`, fem nodchunkar om 64 byte (rot + fyra på nivå 1; avkodas aldrig), hierarkin sist. Utbredning = kuben, så inga seed-läsningar.

### Del 2

**2.1 (B) `src/core/laz/byte14.h/.cpp` — avkodaren skrivs om mot referensen**

- `Byte14Context::init(const uint8_t* seed, uint16_t n)`: `unused = false`, `last_item.assign`, `m_bytes.resize(n)` med `init(256)`. Delas med kodaren — ingen andra `init_context`.
- `inline constexpr uint64_t byte14_size_header_bytes(uint16_t n) { return 4ull * n; }` ersätter `kChunkSizeHeaderBytes`.
- `read_chunk_sizes(const uint8_t*& ptr, uint16_t n)` läser n uint32; `declared_layer_bytes()` är summan.
- `init_chunk(ptr, seed, context)`: per byte i — längd > 0 ger `dec_[i].init(...)` och `changed_[i] = 1`, annars 0. Alla kontexter oanvända, `current_ = context & 3`, `contexts_[current_].init(seed, n)`.
- `decompress(context, dest)`:
  ```
  last = contexts_[current_].last_item.data()
  if ((context&3) != current_) { current_ = context&3;
     if (contexts_[current_].unused) { contexts_[current_].init(last, n);
                                       last = contexts_[current_].last_item.data(); } }
  for i: if (changed_[i]) last[i] = ISum8(last[i], dec_[i].decodeSymbol(contexts_[current_].m_bytes[i]));
         dest[i] = last[i];
  ```
  ⛔ Kopiera INTE `RGB14Decoder`:s tidiga retur vid tomt lager (`rgb14.cpp:54-57`): här avgörs "ändrat" per byte, och kanalbytet sker alltid.
- Medlemmar: `std::vector<ArithmeticDecoder> dec_`, `std::vector<uint32_t> sizes_`, `std::vector<uint8_t> changed_` (inte `vector<bool>`), `layer_bytes_`.

**2.2 (B) `src/core/laz/byte14_encoder.cpp` (ny)**, och `laz/byte14_encoder.cpp` i `src/core/CMakeLists.txt` efter rad 33.

```cpp
class Byte14Encoder {
public:
    // `seed` = seed-postens extra byte (num_bytes st), `context` = dess scannerkanal.
    void start_chunk(const uint8_t* seed, uint16_t num_bytes, uint32_t context);
    // `item` = punktens extra byte, `context` = punktens scannerkanal.
    void encode(uint32_t context, const uint8_t* item);
    void finish_chunk();
    void append_sizes(std::vector<uint8_t>& out) const;  // num_bytes st uint32
    void append_data(std::vector<uint8_t>& out) const;   // lagren med längd > 0, i byteordning
    bool failed() const { return failed_; }
private:
    Byte14Context contexts_[4];
    std::vector<ArithmeticEncoder> enc_;
    std::vector<uint8_t>  changed_;
    std::vector<uint32_t> sizes_;
    uint32_t current_context_ = 0;
    uint16_t num_bytes_ = 0;
    bool in_chunk_ = false, failed_ = false;
};
```

- `start_chunk`: redan startad chunk eller `num_bytes == 0` sätter `failed_` (jfr `point14_encoder.cpp:260-261`).
- `encode`: samma kanallogik som avkodaren, sedan per byte:
  ```cpp
  const uint8_t sym = static_cast<uint8_t>(int32_t(item[i]) - int32_t(last[i]));
  enc_[i].encodeSymbol(contexts_[current_].m_bytes[i], sym);
  if (sym) { changed_[i] = 1; last[i] = item[i]; }
  ```
  Varje byte kodas för varje punkt — det håller modellerna i fas med avkodarens.
- `finish_chunk`: `done()` per lager; längden är `(!failed_ && changed_[i]) ? size : 0`.
- `append_*` skriver ingenting om `failed_` (jfr `point14_encoder.cpp:560-577`).
- `inline void put_u32_le(std::vector<uint8_t>&, uint32_t)` läggs i `arithmetic_encoder.h`. Det finns redan tre varianter (`point14_encoder.cpp:33`, `laz_chunk_table.cpp:11`, `rgb14_encoder.cpp:156-162`) — lägg inte till en fjärde.

**2.3 (B) `src/core/laz/chunk_layers.h`**

```cpp
bool append_chunk_layers(std::vector<uint8_t>& out, Point14Encoder& p14,
                         RGB14Encoder* rgb, Byte14Encoder* bytes = nullptr);
```

`finish_chunk` på alla → kontroll av `failed` FÖRE första append → Point14:s nio längder, RGB:s, Byte14:s N → Point14:s, RGB:s, Byte14:s data. Förvalet håller befintliga anrop oförändrade.

**2.4 (B) [src/core/laz_reader.cpp](../../src/core/laz_reader.cpp)**

- rad 114-116: `byte14_size_header_bytes(layout_.byte_size)`
- rad 130: `read_chunk_sizes(ptr, layout_.byte_size)`
- rad 146: `init_chunk(ptr, seed_byte14, context)`
- `layout_from_vlr` (efter rad 40): `if (l.has_byte && l.byte_size == 0) return ErrorCode::CorruptVlr;`

**2.5 (C) `src/write/point_encode.h`**

- `inline void build_vlr_header(uint8_t* out54, const char* user_id, uint16_t record_id, uint16_t length_after_header, const char* description)` — fyller en `detail::VlrHeader`.
- `inline constexpr bool writer_supports_extra_bytes(uint8_t f) { return f == 6 || f == 7; }`

**2.6 (C) `src/write/full_source.h` (ny, header-only)**

```cpp
struct FullSource {
    uint8_t  format = 0;
    uint16_t record_length = 0, base_length = 0, extra_bytes = 0;
    std::vector<uint8_t> extra_bytes_vlr;   // 54 byte huvud + data; tom = ingen
};
inline Status plan_full_source(const Header& src, const VlrInfo* vlrs, uint32_t n,
                               bool vlrs_given, FullSource& out, std::string& text);
```

| villkor | Status | text |
|---|---|---|
| formatet stöds inte | `UnsupportedPointFormat` | dagens |
| posten kortare än baslängden | `UnsupportedPointFormat` | ny |
| extra byte i format 0–3 | `UnsupportedPointFormat` | `FULL supports extra bytes only for point format 6 and 7` |
| extra byte och `!vlrs_given` | `UnsupportedPointFormat` | pekar på överlagringen |
| EB-VLR med `data == nullptr` och storlek > 0, eller > 65535 | `InvalidHeader` | — |

Annars kopieras första `LASF_Spec`/4, bara när `extra_bytes > 0`. Ersätter de dubblerade kontrollerna i `las_writer.cpp:258-272` och `laz_writer.cpp:473-489`.

**2.7 (C) `src/write/las_writer.cpp`**

- `Impl` får `std::vector<uint8_t> extra_vlr`, nollställd i `create()` (237-241).
- Båda `create_like` går till en gemensam intern: `(nullptr, 0, false)` resp. `(vlrs, n, true)`.
- `write_header`: offset till punktdata (109) blir `hdr_size + extra_vlr.size()`; antal VLR:er (110) blir 0 eller 1; `extra_vlr` skrivs efter headern (162); `truncate_to` (169-172) räknar med den.

Det räcker alltså inte att ta bort avvisningen.

**2.8 (C) `src/write/laz_header.h`** — nya parametrar med förval, så befintliga anrop står kvar:

- `laz_num_items(format, extra_bytes = 0)`, `laz_vlr_payload(format, extra_bytes = 0)`
- `laz_point_data_offset(format, extra_bytes = 0, extra_vlr_len = 0)`, `laz_first_chunk_offset(...)` likaså
- `build_laz_vlr(out, format, extra_bytes = 0)` — lägger `add_item(14, extra_bytes, 3)` sist; huvudet via `build_vlr_header`
- `LazHeaderInfo` får `uint16_t extra_bytes = 0; uint32_t extra_vlr_len = 0;`, och `build_laz_header` ändrar tre rader: offset (168), antal VLR:er (169), ⛔ postlängd (171) = `las_record_len(format) + extra_bytes` — i dag hade den skrivit fel längd.

**2.9 (C) `src/write/laz_writer.cpp`**

- `Impl` får `base_len`, `extra_bytes`, `extra_vlr`, `detail::laz::Byte14Encoder bytes14`; nollställs i `create()` (441-457).
- `create_file`: header → `extra_vlr` → LAZ-VLR → pekaren. `static_assert(detail::laz_vlr_payload(7, 1) <= 52)` vid bufferten (164).
- `start_chunk` (210-216): `bytes14.start_chunk(rec + base_len, extra_bytes, kanal)`.
- `add_point` (300-306): `bytes14.encode(kanal, rec + base_len)`.
- `close_chunk` (241): `append_chunk_layers(chunk_bytes, p14, format == 7 ? &rgb : nullptr, extra_bytes ? &bytes14 : nullptr)`.
- `finalize`: seek (335) till den nya offseten; `info.extra_bytes`/`extra_vlr_len` sätts (355-369).

## 5. Mönster att följa

- **Beslut som värde:** `curl_plan.h:76-123`, prövat i `test_net_settings.cpp:66-264`.
- **Kodare:** `rgb14_encoder.cpp:65-142` — kanalbytet kommenteras på rad 72-80, och samma förklaring hör hemma i Byte14.
- **Avkodarens kanalbyte:** `rgb14.cpp:72-81`.
- **Gyllene prov:** `test_golden.cpp:38-98` (avkodning) och `183-260` (kodning).
- **Filbaserat FULL-prov:** `test_las_writer.cpp:689-924`.
- **Kommentarer:** svenska, säger vad koden gör; "referensimplementationen"; inga ärendenummer.

## 6. Risker och kantfall

**Del 1**

- Felet kopieras före `pool.release()`, annars skrivs det över av en annan tråd.
- `read()` nollställer `failure_` först, annars hänger en gammal text med.
- 401 kan passera `FAILONERROR` när autentisering är inblandad: `rc` är då OK och koden 401 — täcks av kodgrenen. Provet kör utan uppgifter.
- ⚠️ Windows försöker om i ca 2 s mot en stängd loopback-port. Provet för nekad uppkoppling kör med förvalda tidsgränser, annars blir det Timeout. `127.0.0.1`, aldrig `localhost`. Inte mätt här.
- `http_proxy` i miljön hade skickat proven via proxyn — alla prov sätter `ProxyMode::None`.
- TLS-provets felkod beror på TLS-biblioteket; hoppas över om `CURL_VERSION_SSL` saknas.
- Texten i `last_error()` för HTTP-fel ändras (B10). `Status` gör det inte.

**Del 2**

- Kanalbytet är den svåraste punkten: rundgång ser det aldrig, bara de gyllene vektorerna.
- Lagerordningen: alla längder, sedan all data; Byte14 efter RGB.
- En återanvänd skrivare (FULL med extra byte, sedan LITE) får inte bära med sig VLR:en eller Byte14-tillståndet.
- En fältbeskrivning som ligger i en EVLR följer inte med — `vlr()` listar bara VLR:er.
- Minne: en modell per byte och använd kanal, ca 1 kB styck. 18 byte ger ca 72 kB.

## 7. Plattformar

- **Windows MSVC (utan nät):** `src/net/`, `curl_failure.h` och provservern kompileras inte. Allt annat byggs i Release, Debug, `HLAS_ENABLE_LAZ=OFF`, `BUILD_SHARED_LIBS=ON` och ASan.
- **Windows MinGW (med nät):** här körs del 1. ⛔ Ny fälla: `<curl/curl.h>` drar in `winsock2.h` och därmed `windows.h`, så varje fil som inkluderar den tar `path_utf8.h` först. `http_byte_source.cpp` gör det inte i dag och klarar sig bara för att den inte använder `std::min`/`std::max`. Testerna länkar `ws2_32`.
- **Linux (blint):** serverns POSIX-gren och `MSG_NOSIGNAL`. `release.yml` bygger `-net` utan tester, så CI prövar bara biblioteket. UBSan för del 2 (B14).
- **macOS (helt blint):** `SO_NOSIGPIPE`, ingen `MSG_NOSIGNAL`.
- `long` är 32 bitar på Windows — räcker för koderna, och `CURLINFO_RESPONSE_CODE` kräver `long*`.

Minneslappen om det oprövade läggs i TODO.md under Plattformar.

## 8. Uppdelning för implementationen

Fyra delar med disjunkta filmängder, i samma arbetsträd men var sin byggkatalog.

**Samordnaren först:** steg 0.1–0.5.
**Samordnaren sist:** `tests/main.cpp` (`test_net_errors` efter `test_net_settings`, `test_write_extra_bytes` efter `test_write_full_legacy`), dokumenten, integrationsbygget.

| Del | Filer | Bygger |
|---|---|---|
| **A1** nätfelet i biblioteket | `src/net/http_byte_source.h/.cpp`, `src/manager/copc_reader.cpp` | MinGW med nät |
| **A2** nätproven | `tests/test_net_errors.cpp` (ny), `tests/test_net_settings.cpp`, `tests/CMakeLists.txt` | MinGW med nät; länkar först efter A1 |
| **B** Byte14 | `src/core/laz/byte14.h/.cpp`, `byte14_encoder.cpp` (ny), `chunk_layers.h`, `arithmetic_encoder.h` (bara `put_u32_le`), `src/core/laz_reader.cpp`, `src/core/CMakeLists.txt`, `tests/test_golden.cpp`, `tests/test_laz_encoder.cpp` | MSVC |
| **C** skrivarna | `src/write/point_encode.h`, `full_source.h` (ny), `laz_header.h`, `las_writer.cpp`, `laz_writer.cpp`, `tests/test_las_writer.cpp` | MSVC; biblioteket direkt, proven länkar efter B |

Låsta gränssnitt: `SourceFailure`, `ByteSource::last_failure()`, `NetError`, `transfer_failure()`/`net_error_for()`, `CopcReader`-metoderna, 5-argumentsvarianten av `create_like`, `Byte14Encoder`, `append_chunk_layers(..., Byte14Encoder* = nullptr)`.

## 9. Tester

Skrivs under arbetet, körs först före commit.

**Beslutsprov (A2, `test_net_settings.cpp`)** — `transfer_failure`:

- `(HTTP_RETURNED_ERROR, 404)` → `{404, None, "server returned HTTP 404"}`
- `(OK, 200)` → `{200, None, "server ignored Range (HTTP 200, expected 206)"}`
- `(OK, 401)` → `{401, None, "server returned HTTP 401"}`
- `(OPERATION_TIMEDOUT, 206)` → `{0, Timeout}` med icke-tom text
- `(HTTP_RETURNED_ERROR, 0)` → `{0, Other}`

och `net_error_for` för varje rad i tabellen i 0.3, plus `TOO_MANY_REDIRECTS` och `UNSUPPORTED_PROTOCOL` → Other.

**Slutprov mot den lokala servern (A2, `test_net_errors.cpp`)**

`open_url`:

1. 401, 403, 404, 410, 429, 503 → `FileOpenFailed`, rätt kod, None, koden i texten.
2. 200 i stället för 206 → 200.
3. `/r` omdirigerad till ett 404 → 404.
4. Nekad port → 0/Connect.
5. Tyst server, `timeout_scale = 1` → 0/Timeout.
6. `https://` mot servern → 0/Tls.
7. Lyckad `open_url` efter ett fel → 0, None, tom text.
8. Hierarkin svarar 503 → `CorruptFile`, 503, texten slutar på `server returned HTTP 503`.

Noder (kräver LAZ):

9. `read_region_streaming`, 4 trådar, noderna på 503 / 429 / 401 → rätt kod och exakt `could not read node: server returned HTTP 503`.
10. Samma för `read_region`, `read_polygon_streaming`, `generate_dem`, och med 1 tråd.
11. Tysta noder → 0/Timeout, `could not read node: Timeout was reached`.
12. Därefter: `estimate()` lämnar koden orörd; `close()` och en läsning utan noder ger 0/None och tom text.
13. Olika kod per nod, 20 varv: koden finns i mängden OCH texten slutar på samma kod.
14. `HttpByteSource` direkt: fel → `last_failure().http_status == 503`; lyckad läsning efteråt → tom.
15. Saknad lokal fil, flyttad läsare, bygge utan nät → 0/None.

**Byte14 (B)**

- `test_laz_encoder.cpp`, rundgång via `LazReader::decompress_chunk` med en handbyggd LAZ-VLR, så item-dispatchen prövas: 18 byte över flera chunkar med samma kodarobjekt, konstanta byte, kanalbyten tillbaka till använda kanaler, seed i kanal 2, en byte, format 7.
- Strukturprov som inte beror på vår avkodare: efter 9 (+1) längder följer N längder, summan är resten av chunken, och konstanta byte ger N nollor.
- `test_golden.cpp` utvidgas med fallen ur `golden_ref_eb.h`, åt båda håll:

| fall | format | extra byte | prövar |
|---|---|---|---|
| `Eb18` | 6 | 18 (float64, float64, uint16) | alla fält varierar |
| `Eb_const` | 6 | 4, konstanta | alla lager tomma |
| `Eb_channels` | 6 | 3 | kanalbyten 0→1→2→0→1 — fallet med tänder |
| `Eb_channels_seed` | 6 | 3 | samma, seed i kanal 2 |
| `Eb_rgb` | 7 | 5 | ordningen mellan RGB:s och Byte14:s längder och data |
| `Eb1` | 6 | 1 | minsta fallet |

**Skrivarna (C, `test_write_extra_bytes` i `test_las_writer.cpp`, körs alltid)**

- Syntetisk format 6-källa: 120 000 punkter à 48 byte (tre chunkar), kanalbyte var 1000:e punkt med återbyten, två float64 och en uint16 med konstanta block, EB-VLR med tre beskrivningar à 192 byte.
- Format 7: 60 000 punkter, 18 extra byte, alla noll (tomma lager).
- LAS och LAZ: `create_like` med VLR:er → `write(view)` → `Reader` med `Cache::Off`. Varje post byte-identisk, `extra_bytes() == 18`, EB-VLR:ens data identisk. Rå header: postlängd 48; offset 1005 (LAS) resp. 1105 (LAZ, format 6); 1 resp. 2 VLR:er; LAZ-items (10,30,3)+(14,18,3), för format 7 med (11,6,3) emellan.
- Kedjan: skriven LAS läses och skrivs om till LAZ med läsarens VLR:er.
- Avvisningar i båda skrivarna: 3-argumentsvarianten med extra byte; format 3 med extra byte.
- LITE från en källa med extra byte → format 6, 30 byte, ingen EB-VLR. Återanvänd skrivare → ingen EB-VLR.

**Sabotage** — gör ändringen, se provet falla, återställ:

| sabotage | faller |
|---|---|
| felet kopieras inte i `fetch_and_decompress` | 9 |
| `failure_` nollställs inte i `read()` | 14 |
| `begin_call()` nollställer inte koden | 12 |
| Timeout klassas som Connect | beslutsprovet, 11 |
| `open_url` läser inte källans fel | 1 |
| `last =` flyttas ut ur grenen för oanvänd kanal | `Eb_channels` (bara med vektorer) |
| ett gemensamt lager | strukturprovet, `Eb18` |
| `changed` sätts alltid | konstantprovet |
| postlängden tas ur formatet | läsningen |
| EB-VLR:en saknas i offseten | läsningen |
| Byte14 nollställs inte per chunk | 120 000-punktsfallet |

**Körs före commit (Windows):**

- Del 1: `HLas_tests` i MinGW med nät och utan, MSVC Release och Debug.
- Del 2: `HLas_tests` i MSVC Release, Debug, `LAZ=OFF`, `SHARED`, ASan, och MinGW.

**För hand, användaren:**

1. Gyllene vektorer för fallen ovan, före del B.
2. Generatorns `readlaz` på en format 6- och en format 7-LAZ med extra byte skriven av HLas: noll avvikelser. Det är underlagets "oberoende läsare".
3. Den verkliga 48-bytesfilen, om den finns: `records` mot `Reader`, och FULL-omskrivning följd av `readlaz`.
4. UBSan på Linux.

## 10. Granskning

**Pröva mot:** underlagets "Klart när" i båda delarna; reglerna i CLAUDE.md (ingen libcurl i `HLas.h`, `windows.h` bara via `path_utf8.h`, inga beroenden, 0 varningar, inga ärendenummer eller produktnamn i kod); Byte14 mot referensen rad för rad; att lokala filer ger exakt dagens texter och status.

**Dubbletter är troligast här:**

- en andra `init_context` i stället för `Byte14Context::init`
- en fjärde `put_u32`
- VLR-huvuden byggda på två ställen i stället för `build_vlr_header`
- FULL-kontrollerna kvar i båda `create_like` i stället för `full_source.h`
- `could not read node` på tre ställen
- HTTP-feltexter byggda i `http_byte_source.cpp` i stället för i `transfer_failure`
- en andra COPC-byggare i testerna (mot `test_copc.cpp:810`)
- en handbyggd LAZ-VLR i B:s prov mot `build_laz_vlr`
- en fjärde baslängdstabell (`las_record_len`, `PointView::base_length`, `kMinPointSize` finns)

## 11. Dokument

- **CLAUDE.md:** strukturen (Byte14-kodaren); CopcReader (`last_http_status`, `last_net_error`, `vlr`); Felrapportering; NetworkSettings (klassningen som beslut i `curl_failure.h`); LasWriter/LazWriter (stödda format, överlagringen, EB-VLR:en, ett lager per byte, kanalbytet); Plattformar (curl.h-fällan, `ws2_32`); Gyllene vektorer (`golden_ref_eb.h`).
- **TODO.md:** Byte14 har en kodare; ny bugg — RGBNIR14 läser en lagerlängd där formatet har två; kvar: `readlaz` för extra byte, den verkliga filen, UBSan och nätproven på Linux, provservern på macOS.
- **doc/CHANGELOG.md:** två avsnitt, med en egen punkt om rättelsen av Byte14-avkodaren.
- **README.md / README.sv.md:** FULL med VLR:er, och hur `last_http_status()`/`last_net_error()` används.
