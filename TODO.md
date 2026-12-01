# HLas — TODO

Avklarat arbete ligger i [doc/CHANGELOG.md](doc/CHANGELOG.md).
Utredningar som ännu inte blivit kod ligger i [doc/plans/](doc/plans/).

## 1.3.0

### Vågformsformaten — punktformat 4, 5, 9 och 10 komprimerade

Ny funktionalitet, inte en rättelse: komprimerade filer i de fyra formaten har
aldrig gått att läsa eller skriva. De ger `LazNotSupported`, och okomprimerade
LAS-filer i samma format läses som vanligt.

- [ ] **Avkodare och kodare för vågformspaketet**, 29 byte per punkt, i dess två
      kodningar: `Wavepacket13` för punktformat 4 och 5 (en ström, som Point10)
      och `Wavepacket14` för 9 och 10 (ett eget lager, som RGB14, med samma
      kanalbyte och samma skillnad mellan itemversion 3 och 4).
- [ ] **Facit finns.** Referensimplementationen stöder alla fyra formaten, så
      gyllene vektorer går att ta fram på samma sätt som för extra byte. En
      publik fil i punktformat 10 finns också:
      `curl -L -o las/wave-f10.laz https://raw.githubusercontent.com/laspy/laspy/master/tests/data/fullwave.laz`
      (10 750 punkter, postlängd 67, items Point14, RGBNIR14 och Wavepacket14 i
      version 3).
- [ ] **Vad FULL ska föra över är inte bestämt.** Paketet i punktposten pekar ut
      själva vågformsdatan, som ligger i en EVLR i filen eller i en `.wdp`-fil
      bredvid, och tolkas med deskriptorer i egna VLR:er. En fil som bara bär
      punktposterna pekar på data som inte finns. Frågan är särskilt öppen när
      ett URVAL av punkterna skrivs.

## 1.1.6

### Octree över utbredningen — det som inte provades före 1.1.5

1.1.5 är släppt med `root_from_extent()`, se [doc/CHANGELOG.md](doc/CHANGELOG.md).

- [ ] **Filproven (`las/`) körda med ändringen.** Taggen byggdes på en maskin utan
      testdata, så Autzen hoppades över. Filen är konform och ska läsas
      med oförändrat antal läsningar (byte_source-provet: 3).
- [ ] **Omkodningsprovet för punktformat 6–7 mot en publik fil.** Det gjordes mot en
      format 7-COPC-fil som inte är publik, och ligger därför inte i sviten. Kandidaten
      är `autzen-classified.copc.laz` — oprövad: att varje nod blir byte-identisk är
      inte uppmätt för den filen.
- [ ] **De tre fältproven körda mot autzens COPC-fil.** `test_write_full`,
      `test_point_view_files` och `test_sidecar` läste tidigare en annan format 7-fil
      och pekar nu på `autzen-classified.copc.laz`, men har inte körts mot den.

### Resten av sidecar-utredningen

1.1.4 är släppt; cachen är `.hlz` v4, ett rutnät med glest cellindex. Se
[doc/CHANGELOG.md](doc/CHANGELOG.md), [doc/plans/sidecar.md](doc/plans/sidecar.md)
och [doc/plans/sidecar-las.md](doc/plans/sidecar-las.md).

Det här står kvar. De två sista är **korrekthetsfrågor**, resten är prestanda och
funktionalitet:

- [ ] **`CUSTOM` och `FULL`** — fler fält i cachen. Bara LITE finns.
- [ ] **En fil i ren SKANNORDNING är oprövad.** Alla mätningar är gjorda på filer
      som redan låg spatialt ordnade (COPC från två olika verktyg).
- [ ] **Cellstorleken är en avvägning som v4 förlorar ibland.** En cell kan inte
      vara liten i tät data och stor i gles, vilket ett Hilbert-block kunde. Mot
      RGB-filen (skala 0,001, liten utbredning) är v4 6 % större än v3 — 6,09 mot
      5,75 B/pt — medan den på de stora filerna är 1–3 % mindre. Ett adaptivt
      rutnät, eller en delning av täta celler, är oprövat.
- [ ] **Källans fingeravtryck är ett stickprov, inte en checksumma.** 32 fönster
      om 4 kB fångar en omkodning eller en annan fil av samma längd, men en
      ändring som helt ligger mellan två fönster passerar och den gamla cachen
      godkänns. Ett fullt hashvärde vore ett löfte men kostar en genomläsning av
      källan vid varje `open()` — alltså hela poängen med 0 ms-öppningen. Ett
      mellanting vore att hasha hela filen bara när `BuildSidecar` körs och
      stickprova vid `open()`, men det ger inget skydd som stickprovet saknar.
- [ ] **Cachens EGEN integritet kontrolleras inte.** Källan har ett
      fingeravtryck, så en källa som ändrats brett upptäcks — med luckan ovan —
      men en bitflipp i själva
      `.hlz`-filen gör det inte. I cellindexet ger den en LJUGANDE bbox, och
      då försvinner punkter tyst ur en sållad fråga. En checksumma över bara
      cellindexet skulle räcka (~0,3 ms för 140 M punkter) medan en över hela
      filen kostar en genomläsning och därmed hela poängen med 0 ms-öppningen.
      Ohanterat tills vidare: `BuildSidecar` skriver atomiskt med `.tmp` +
      rename. En omklassning (`set_classification`) skrivs däremot på plats
      utan skydd mot avbrott, och den finns bara i cachen — en ombyggnad
      återställer cachen men tar omklassningen med sig.

⛔ **Två punkter ströks när 1.1.5 skrevs, och skälet står här så de inte kommer
tillbaka.** Båda var optimeringar av v3:s form som v4 gjorde ointressanta:

- **Tvånivåindex** — motivet var att skanningen av blockhuvudena var O(N/B).
  Rutnätets radindex hoppar redan över en hel rad utan att röra en enda cell, och
  frågorna ligger på 0,1–8 ms. Det optimerar något som inte är flaskhalsen.
- **Härleda cellens utbredning ur `min + 2^bits - 1`** i stället för att lagra
  `dx0`/`dy0` — sparar 8 byte per cell, alltså ~0,08 B/pt vid målbeläggningen 100
  punkter, mot grövre sållning. Avvägningen är känd nog att avfärdas utan mätning.

### Större arbeten

#### Chunk-cache för nätverksläsning — **avfärdad**
Motivet fanns inte. Rätt arbetsflöde är att hämta *en* gång och arbeta lokalt:

    CopcReader::read_polygon()  ->  LasWriter  ->  Reader::open()  ->  generate_dem()

Mätt på en korridor: hämtningen 4403 ms, sedan skriv 5 ms, öppna 0 ms, DEM 11685 ms —
steg 2–4 rör aldrig nätet. Hämtar man en DEM och sedan punkter har man själv valt två
hämtningar, och det ska biblioteket inte gissa bort åt någon.

Skulle det bli aktuellt igen är det två skilda saker med skilda motiv: en minnescache för
överlappande frågor i samma session, eller en disk-cache i sidecar-stil för samma ruta en
annan dag. Bygg ingetdera på spekulation.

#### Fas 16: Single header
Målet är att LAS/LAZ-läsaren blir *en* fil man droppar in och inkluderar — inget CMake-bygge,
inga 20+ källfiler. "Ladda ner en header, `#include`, klart" är hela poängen.

- [ ] En header per modul, stb-stil — `HLas.hpp` (core), `HLasCopc.hpp`, `HLasHttp.hpp`,
      `HLasDem.hpp`, `HLasManager.hpp`. Den som bara vill läsa punkter drar ner en fil.
      Följer modulgränserna från Fas 14.
- [ ] **Beslut:** äkta header-only (`inline`, stb-stil `#define HLAS_IMPLEMENTATION`) eller
      amalgamerings-script som genererar headerna från källfilerna vid release
- [ ] Test som kompilerar och kör mot enbart single headern, utan resten av repot

#### COPC-utskrift
- [ ] Bygg octreet ovanpå den befintliga LAZ-utskriften: välja spacing, fördela punkter på
      noder, skriva hierarki-EVLR och `copc info`-VLR. Chunkningen och chunk-tabellen finns
      redan sedan 1.1.1, men COPC kräver att chunkarna motsvarar octree-noder och inte bara
      löpande 50000-block. Motiverat först om urvalet ska läggas på en server och läsas
      partiellt igen; ska det bara in i ett annat verktyg räcker LAS eller LAZ.

## 1.1.4

*(klar — `.hlz` v4: rutnät med glest cellindex i stället för Hilbert-block,
polygonsållning i stället för bbox, cache även för `.las`, histogram i headern och
LOD med stride per klass. Se [doc/CHANGELOG.md](doc/CHANGELOG.md).)*

- [x] **A. Polygonsållning.** `polygon_row_span()` rastrerar rutnätet rad för rad.
- [x] **B. Formatet v4 — rutnät med GLEST cellindex.**
- [x] **C. `.las`-vägen.** ⛔ Den DUBBLA källan ströks: idén att låta cache och
      källa leva samtidigt för en `.las` gav `get_xyz(i)` ur cellordningen medan
      `points().x(i)` läste filens, med vyn märkt som cacheformat över LAS-poster.
      Cachen äger ordningen för båda källformerna.
- [x] **D. Histogram i headern**, `uint32[256]`.
- [x] **E. LOD** — `stride[256]` per klass. ⛔ **Budget ströks.** Gallringen sker
      per RUTNÄTSCELL på punktens plats i cellen, inte med en löpande räknare, så
      en stride på 10 ger samma punkter utzoomad som inzoomad. En budget är till
      sin natur beroende av frågans utsträckning och hade brutit just det.
- [x] **F. Skiftläget** — ändelsematchningen är skiftlägesokänslig.

Ändelsen är `.hlz` och **läggs till**: `foo.las.hlz`, `foo.laz.hlz`.

⚠️ **Byggtiden beror kraftigt på byggkonfigurationen, och det stod inte utskrivet
förut.** TODO sa "16,0 s för autzen och 223,5 s för en laserruta" utan att nämna
vilken konfiguration det gällde. Mätt i **Release** är v4:s `BuildSidecar` 3,5 s
för autzen och 44,9 s för laserrutan (v3: 4,8 s och 62,3 s). De gamla siffrorna kom
ur en byggkonfiguration som inte antecknades — troligen Debug — och en tidsuppgift
utan sin konfiguration är inte en mätning.

Kvar att mäta: en fil i ren skannordning, kall kontra varm sidcache, och
proxyfelet på en fil med fler än två klasser.

## Buggar

- [ ] **Itemversion 1 är inte prövad mot en riktig gammal fil.** Avkodarna är
      prövade mot chunkar från referensens version 1-kodare, genom läsarens
      hela väg — men ingen fil skriven på den tiden har funnits att läsa.
- [ ] **Provet med en oberoende läsare ligger inte i sviten.** Att filer skrivna
      av `LazWriter` i FULL läses tillbaka utan avvikelser av avkodare vi inte
      skrivit är gjort för hand, liksom summorna `kEbF6RecordFnv` och
      `kEbF8RecordFnv` i `tests/test_data.h`. Det sviten själv prövar är att
      chunken ur de två främmande filerna kodas om byte-identiskt — inte header,
      VLR:er och chunk-tabell mot en annan läsare. Görs om efter varje ändring i
      `src/write/`: skriv en fil i FULL per punktformat 6, 7 och 8, med och utan
      extra byte, och läs den med en annan LAZ-läsare.
- [ ] **UBSan är inte kört på 1.1.7:s ändringar i `src/core/laz/`.** Det finns
      inte i Windows-byggena; kör sviten med sanitizers på Linux.

## Plattformar

- [ ] **macOS är oprövat.** Källan bär inget Linux-specifikt — `mmap`, `madvise`
      och `MADV_SEQUENTIAL` finns även där, och inget i trädet nämner `__linux__`,
      `/proc` eller `MAP_POPULATE` — men ingen har byggt biblioteket på en Mac.
      Det är ett antagande, inte en mätning, och 1.1.4:s Windows-fynd är precis
      vad ett sådant antagande brukar dölja.
- [ ] **`HLAS_ENABLE_NET=ON` är oprövat med MSVC.** Med MinGW (MSYS2, libcurl
      8.22) bygger det och sviten går, men för MSVC finns inget libcurl på
      maskinen, så `src/net/` har aldrig kompilerats med MSVC — och releasen har
      därför inget `-net`-paket för MSVC.
- [ ] **Den delade och den skrivbara mappningen på POSIX är skrivna blint.**
      `MapMode::SharedRead` (`MAP_SHARED`) och `MapMode::Write` (`O_RDWR`,
      `PROT_READ|PROT_WRITE`, `MAP_SHARED`) i `src/core/file_io.cpp` är bara
      prövade på Windows. Att en öppen läsare ser skrivningen direkt hänger på
      `MAP_SHARED`; kör `test_file_io`, `test_sidecar_lite` och
      `test_reclassify` på Linux och macOS. ⚠️ På Linux fäller proven inte en
      `MAP_PRIVATE` i `SharedRead`: Linux visar ändringen ändå i sidor läsaren
      inte själv skrivit. Det som prövas där är att skrivningen syns, inte att
      den syns av rätt skäl.
- [ ] **Proven mot den lokala HTTP-servern är bara körda på Windows.** Serverns
      POSIX-gren i `tests/test_net_errors.cpp` — `MSG_NOSIGNAL`, och
      `SO_NOSIGPIPE` på macOS — är skriven blint och har aldrig kompilerats.
      Releasebygget för Linux bygger `-net` utan tester, så det fångar det inte.
- [ ] **Ingen CI.** Fyra av 1.1.4:s fem Windows-fel hade fångats av ett bygge per
      plattform. De hittades i stället för att någon råkade öppna repot på en
      annan maskin, efter att taggen redan var pushad.

## 1.1.0

*(klar)*


## 1.1.1

*(klar — egen LAZ-kodare, referensen borta ur bygget)*


## 1.1.2

*(klar — läsvägen, LITE/FULL för punktformat 0–3, 6 och 7, och ett
konfigurerbart nätverkslager. Se [doc/CHANGELOG.md](doc/CHANGELOG.md).)*

## 1.1.3

*(klar — `.hlaz` v3: Hilbert-sorterad med frame-of-reference per block, ~5 B/pt
i stället för 13. ⚠️ Blockens bbox var tänkt som ett spatialt index men sållade
mot FRÅGANS BBOX, och för en diagonal korridor var cachen därför långsammare än
ingen cache alls. Rättat i 1.1.4. Se [doc/CHANGELOG.md](doc/CHANGELOG.md).)*


## Medvetet uppskjutet

**Punktformat 4, 5, 9 och 10 kan varken läsas eller skrivas komprimerade** — planerat
till 1.3.0, se överst.

| codec | krävs av | avkodare | kodare |
|---|---|---|---|
| Wavepacket13 | format 4, 5 | **saknas** | **saknas** |
| RGBNIR14 | format 8, 10 | ✅ | ✅ |
| Wavepacket14 | format 9, 10 | **saknas** | **saknas** |
| Byte14 (extra byte) | format 6–10 | ✅ | ✅ |

Extra byte i punktformat 0–3 (BYTE-itemet i version 2) avkodas men har ingen
kodare, så FULL avvisar en sådan källa.

Vågformsformaten sköts upp för att ingen testfil fanns att mäta mot. Det gäller inte
längre: en publik fil i punktformat 10 finns, och referensen läser den. Att bygga på
spekulation är precis vad chunk-cachen avfärdades för.

Läsaren avvisar dem numera med `LazNotSupported` i stället för att tyst hoppa
över ett okänt item, vilket den gjorde före 1.1.2: items delar EN aritmetisk
ström, så ett överhoppat item flyttar allt som ligger efter, och filen lästes
utan fel men till skräp. FULL avvisar dem av samma skäl i stället för att tappa
fält. Blir det aktuellt behövs en fil att mäta mot först.

**Omklassningen skrivs inte tillbaka till källan.** `Reader::set_classification()`
skriver bara i cachen, och `BuildSidecar()` skriver över det. Ska en omklassning
överleva en ombyggnad, eller nå andra verktyg, måste den skrivas till källfilen.

- [ ] **Id:na är cachens positioner, inte källans.** Cachen lovar ingen
      indexmotsvarighet, så en återskrivning behöver punktens plats i källan —
      ett källindex per punkt, eller en matchning på koordinat.
- [ ] **En `.laz` går inte att skriva på plats.** Klassen ligger i en aritmetisk
      ström; en ändrad klass ändrar allt som följer i chunken, så vägen är en ny
      fil via `LazWriter` i FULL. En `.las` går att skriva på plats, men i
      punktformat 0–5 ryms bara klass 0–31.
