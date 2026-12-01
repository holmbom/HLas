# Skriva klasser i cachen — punkt-id och `set_classification`

**Status:** implementerad i 1.2.0.

## Mål

En anropare som visar cachen ska kunna klassa om punkter. HLas vet ingenting om
mark, volymer eller vad som ska klassas om. Biblioteket ger två verktyg, och
anroparen avgör resten:

1. **Läsa med id.** `get_xyzc_polygon` får en valfri sista parameter
   `uint64_t* out_id = nullptr`. Id:t är punktens index i läsaren, alltså samma
   index som `get_xyz(i)` och `get_classification(i)` redan tar. Det gäller tills
   cachen byggs om.
2. **Skriva per id.** `Status Reader::set_classification(const uint64_t* id,
   const uint8_t* cls, uint64_t n)` skriver en ny klass per punkt i cachen och
   uppdaterar headerns histogram. **Det fungerar medan cachen är öppen**, i den
   här läsaren och i andra, och alla ser de nya klasserna direkt, utan att öppna
   om.

```cpp
uint64_t n = r.get_xyzc_polygon(0, cap, px, py, nv, x, y, z, c,
                                -1, nullptr, nullptr, id);
std::vector<uint64_t> sel;
for (uint64_t i = 0; i < n; ++i) {
    const double h = z[i] - mark(x[i], y[i]);           // anroparens egen mark
    if (h >= 1.0 && h <= 100.0) sel.push_back(id[i]);
}
std::vector<uint8_t> cls(sel.size(), 14);
r.set_classification(sel.data(), cls.data(), sel.size());
```

## Hårda regler

- ⛔ **`.hlz`-formatet ändras inte**, och inga lediga headerbyte får ny betydelse.
  Befintliga cacher ska aldrig behöva migreras. Det som skrivs är klassbitarna och
  histogrammet, på sina befintliga platser.
- **Verktyg, inte garantier.** Anroparen ansvarar för hur skrivningen används:
  - inga frågor mot cachen från andra trådar medan ett anrop pågår,
  - inga två skrivare samtidigt (på Windows stängs en andra skrivare ute av
    delningsläget, på POSIX gör ingenting det),
  - ingen `BuildSidecar` medan läsare som ska skriva är öppna. Id:na gäller den
    gamla filen, och skrivaren öppnar sökvägen, som då pekar på den nya.

  HLas har inget skydd mot avbrott och ingen markering att cachen är redigerad.
- Cachen hör till källan även efteråt: fingeravtryck, storlek, skala och offset
  rörs inte.

## Varför det är billigt

Varje punkt är `bx+by+bz+8` bitar, och klassen ligger i de sista åtta
([sidecar_lite.cpp:630-653](../../src/manager/sidecar_lite.cpp)). En ny klass är en
läs-modifiera-skriv av högst två byte. Koordinatbitarna skrivs tillbaka
oförändrade, och inget annat i filen beror på klassen utom histogrammet
(`uint32[256]` på offset 128). Läsaren behöver inte öppnas om.

## Det som återanvänds

- `bitread` ([sidecar_lite.cpp:46-53](../../src/manager/sidecar_lite.cpp)). Den nya
  `bitwrite8` läggs direkt under den. Slacken på åtta byte efter datan (rad 315-316)
  gör att byten efter den sista klassen alltid finns.
- `SidecarReader::cell()`, `cell_of_point()` och `class_in_cell()` (rad 592-653).
  Cellstrukturen läses ur läsarens egen vy. Den ändras aldrig av en omklassning.
- `get_xyzc_polygon` ([reader.cpp:647-692](../../src/manager/reader.cpp)). Lambdan
  på rad 671 får redan indexet men använder det inte.
- `begin_call`, `has_index` och felmönstret i `raw_records_unavailable`
  ([reader.cpp:79-120](../../src/manager/reader.cpp)).
- `MappedFile` ([file_io.cpp](../../src/core/file_io.cpp)) får lägen. Ingen andra
  mappningsklass skrivs.

## Steg

### 1. `MappedFile` — tre lägen ([file_io.h](../../src/core/file_io.h), [file_io.cpp](../../src/core/file_io.cpp))

```cpp
enum class MapMode : uint8_t { Read, SharedRead, Write };
ErrorCode open(const char* path, MapMode mode = MapMode::Read);
uint8_t*  writable_data();          // nullptr utom i Write
```

| läge | Windows | POSIX |
|---|---|---|
| `Read`: källfilerna, oförändrat | `GENERIC_READ`, `FILE_SHARE_READ\|FILE_SHARE_DELETE`, `PAGE_READONLY`, `FILE_MAP_READ` | `O_RDONLY`, `PROT_READ`, `MAP_PRIVATE` |
| `SharedRead`: cachens läsare | som `Read`, men `FILE_SHARE_READ\|FILE_SHARE_WRITE\|FILE_SHARE_DELETE` | `O_RDONLY`, `PROT_READ`, `MAP_SHARED` |
| `Write`: skrivaren | `GENERIC_READ\|GENERIC_WRITE`, `FILE_SHARE_READ\|FILE_SHARE_DELETE` (delar inte skrivning, så en andra skrivare nekas), `PAGE_READWRITE`, `FILE_MAP_WRITE` | `O_RDWR`, `PROT_READ\|PROT_WRITE`, `MAP_SHARED` |

- `ERROR_SHARING_VIOLATION` ger `FileOpenFailed`, och anroparens text säger "en
  annan skrivare har cachen öppen".
- Kommentaren om `FILE_SHARE_DELETE` står kvar. En mening till förklarar varför
  cachens läsare delar skrivning.
- Flyttkonstruktorn och flyttilldelningen bär läget med sig.
- Windows håller vyer av samma lokala fil överens mellan mappningar och processer.
  På POSIX gör `MAP_SHARED` det. Därför ser varje öppen läsare skrivningen direkt.

### 2. `SidecarReader` ([sidecar_lite.h](../../src/manager/sidecar_lite.h), [sidecar_lite.cpp](../../src/manager/sidecar_lite.cpp))

- `open_impl` mappar med `MapMode::SharedRead` och sparar sökvägen i `path_`.
- `bitwrite8(p, bitpos, v)` läggs direkt under `bitread` och rör bara klassens
  bitar i `q[0]` och `q[1]`.
- `ErrorCode set_classes(const uint64_t* id, const uint8_t* cls, uint64_t n)`:
  1. Öppna `path_` i `MapMode::Write`. Storleken och filidentiteten
     (`MappedFile::same_file`: volym och filindex, `st_dev` och `st_ino`) måste
     vara läsarens, annars blir det fel och ingenting skrivs. En ombyggnad ur
     samma källa ger samma storlek, så storleken ensam räcker inte.
  2. `wdata = w.writable_data() + (data_ - file_.data())`, och histogrammet på
     `w.writable_data() + HLZ_HIST_OFFSET`.
  3. Gå igenom id:na med en "nuvarande cell", läst ur läsarens egna tabeller.
     `cell_of_point` anropas bara när id:t lämnar cellen, så stigande id från en
     polygonfråga kostar inga sökningar. Godtycklig ordning ger samma resultat.
  4. Läs den gamla klassen ur `wdata`. En punkt som redan har klassen hoppas över.
     Övriga skrivs med `bitwrite8`, och deltat per klass förs.
  5. `hist[c] += delta[c]`, och stäng skrivaren. Ingen spolning: operativsystemet
     skriver tillbaka sidorna.
- Dubbletter: den sista vinner. Deltat stämmer eftersom den gamla klassen läses om
  varje gång.

### 3. `Reader` ([HLas.h](../../include/HLas.h), [reader.cpp](../../src/manager/reader.cpp))

- `Status::InvalidArgument` läggs sist i enumet. `to_status` och `status_message`
  får den.
- I `get_xyzc_polygon`: `if (out_id) out_id[out] = i;`. Taket `out >= count`
  gäller också `out_id`.
- `set_classification`:
  1. Flyttad-från → `FileOpenFailed`.
  2. `begin_call()`.
  3. Ingen cache → `InvalidArgument` med text.
  4. `n == 0` → `Ok`.
  5. Nollpekare → `InvalidArgument`.
  6. **Alla id kontrolleras (< count) innan något skrivs.**
  7. `sidecar.set_classes` inom `try/catch(bad_alloc)`.
  8. Fel → `FileOpenFailed` med text.

### 4. Dokument

- **[CLAUDE.md](../../CLAUDE.md):**
  - Ett avsnitt "Skriva klasser i cachen" efter "Open och cachen": flödet, att det
    fungerar med cachen öppen, anroparens ansvar (de tre punkterna ovan), att det
    inte finns något skydd mot avbrott, och att `BuildSidecar` skriver över
    omklassningen.
  - Ett undantag vid "Cachen lagrar den maskade klassen": efter en omklassning kan
    en källa i format 0–5 ha klasser över 31 i cachen.
  - Under Plattformar: cachens läsare delar skrivning, och källfilerna gör det inte.
- **[include/HLas.h](../../include/HLas.h):** kommentarer vid `out_id` och
  `set_classification`, och vid `BuildSidecar` att den skriver över omklassningar.
- **[TODO.md](../../TODO.md):** att skriva tillbaka klasserna till källan. Under
  Plattformar: den skrivbara och den delade POSIX-mappningen är skrivna blint.
- **[doc/CHANGELOG.md](../CHANGELOG.md):** nytt avsnitt. Versionen är 1.2.0.

## Kantfall

- Id ≥ antalet → `InvalidArgument`, och ingenting är skrivet.
- `Cache::Off`, eller ingen cache → `InvalidArgument`.
- Klass 0–255 tillåts. För en källa i format 0–5 finns en klass > 31 bara i cachen;
  `Cache::Off` visar källans maskade klass.
- `bitwrite8` nära filens slut: `q[1]` rörs bara när klassen inte börjar på en
  bytegräns, och byten finns då, i klassen eller i slacken.
- En skrivskyddad cachefil eller ett skrivskyddat medium → `FileOpenFailed`.
  Läsningen påverkas inte.
- Kraschar programmet mitt i en skrivning kan histogrammet bli fel. Botemedlet är
  `BuildSidecar`. Det dokumenteras och skyddas inte.
- En äldre HLas i en annan process har cachen öppen utan att dela skrivning →
  skrivaren nekas på Windows.

## Plattformar

Windows prövas här. `SharedRead` och `Write` på POSIX (`MAP_SHARED`, `O_RDWR`)
skrivs blint och får en rad under Plattformar i TODO.md.

## Uppdelning

Litet nog för **en** implementationsagent, efter att samordnaren låst signaturerna
i `file_io.h`, `sidecar_lite.h` och `HLas.h`.

## Tester — skrivs nu, körs före commit

- **[test_file_io.cpp](../../tests/test_file_io.cpp):**
  - En `SharedRead` som öppnats före en `Write` ser den skrivna byten utan att
    öppnas om.
  - En andra `Write` nekas på Windows.
  - Bara Windows: `Read` nekas medan `Write` är öppen. Det visar varför
    `SharedRead` finns.
  - Flyttkonstruktorn bär läget.
- **[test_sidecar_lite.cpp](../../tests/test_sidecar_lite.cpp):**
  - `bitwrite8` på varje punkt i de syntetiska fallen, `int32:ans ändar`
    inräknat. x, y och z är oförändrade, och `class_in_cell` håller med.
  - `set_classes`: histogrammet är lika med en omräkning, och allt utom
    klassbitarna och histogrammet är bytevis oförändrat. Dubbletter, omvänd
    ordning, och id som korsar celler.
  - Sabotage: skriv hela `q[1]` → grannens x ändras; hoppa över deltat →
    histogrammet avviker; `MAP_PRIVATE` eller ingen `FILE_SHARE_WRITE` i
    `SharedRead` → läsaren ser inte skrivningen.
- **[test_reclassify.cpp](../../tests/test_reclassify.cpp)** (ny), med en egen `.las`
  skriven av `LasWriter` + `BuildSidecar`:
  - `out_id` stämmer med `get_xyz(id)` och `get_classification(id)`, också med
    `start`/`count`, `accepted` och `stride`, och skrivs aldrig förbi taket.
  - Läsarna A och B är öppna samtidigt. A skriver klass 14, och både A och B ser
    den i `get_xyzc_polygon`, i histogrammet och i `accepted[14]` utan att öppnas
    om. En läsare som öppnas efteråt ser samma sak.
  - Cachen hör till källan efteråt.
  - `Cache::Off` → `InvalidArgument`. Ett id utanför → ingenting skrivet.
- **[test_sidecar.cpp](../../tests/test_sidecar.cpp):** på en kopia av autzen.las
  (format 3) ger cachen klass 40, och `Cache::Off` ger källans klass.
- **`bench_reclassify.cpp`** (ny): ormar med `out_id` och `set_classification` på
  träffarna, hela filen, och `BuildSidecar` som jämförelse.
- **Före commit:**
  - `HLas_tests` och `HLas_test_sidecar` i MSVC Release med `las/` på plats.
  - `HLas_tests` i MinGW.
  - Sabotagen, ett i taget.
  - `HLas_bench_ab` före och efter: ormtiderna ska ligga inom bruset.

## Granskning

- Ingenting utanför klassbitarna och histogrammet rörs, och formatet är oförändrat.
- Alla id kontrolleras före den första skrivningen.
- Källfilerna öppnas fortfarande i `Read`, och bara cachen i `SharedRead`.
- `out_id` skrivs aldrig förbi `count`.
- Dubbletter: en andra bitläsare eller bitskrivare, en egen cellsökning, en andra
  mappningsklass, en egen felöversättning.
