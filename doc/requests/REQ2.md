# REQ2 — HTTP-status vid fel, och extra byte i FULL

Två önskemål som hör ihop med samma användning: att hämta ett urval ur många COPC-filer över HTTP och spara det som en fil andra verktyg läser.

## 1. `CopcReader` ska säga VARFÖR en begäran misslyckades

### Läget

När `open_url()` eller en läsning misslyckas får anroparen `Status::FileOpenFailed` och en text i `last_error()`. För ett HTTP-fel är texten libcurls generiska "HTTP response code said error", och för en nod som inte gick att hämta "could not read node" — källans egen text försvinner på vägen. HTTP-koden finns i `http_byte_source.cpp` (`CURLINFO_RESPONSE_CODE`) men lämnas aldrig ut.

### Varför det behövs

En anropare som hämtar ur tiotals filer i följd måste kunna avgöra vad den ska göra härnäst, och det går inte utan koden:

| Kod | Betyder | Rätt åtgärd |
|---|---|---|
| 401 | Fel inloggning | Stanna direkt. Ett nytt försök med samma uppgifter kan låsa kontot. |
| 403 | Kontot saknar behörighet | Stanna, med ett annat besked än för 401. |
| 404, 410 | Filen finns inte | Hoppa över filen, försök inte igen. |
| 429, 5xx | Överlast eller tillfälligt fel | Vänta och försök igen, gärna med färre uppkopplingar. |
| inget svar | Uppkoppling, tidsgräns, TLS | Vänta och försök igen. |

I dag ser alla fem likadana ut. Anroparen måste antingen behandla allt som dödligt (en enda tidsgräns fäller då en lång hämtning) eller försöka om allt (då upprepas också ett felaktigt lösenord). Att ställa en egen kontrollfråga mot servern vid sidan om biblioteket fungerar, men det är en andra HTTP-väg med egna inställningar för något biblioteket redan vet.

### Önskat

- `long CopcReader::last_http_status() const` — koden för den senaste misslyckade begäran; `0` när det inte fanns något HTTP-svar (uppkoppling, tidsgräns, TLS) och när senaste anropet lyckades. Nollställs där `last_error()` nollställs.
- Den ska sättas av `open_url()` och av varje läsning (`read_*`, `read_*_streaming`, `generate_dem`), också när felet uppstod i en klonad läsare på en annan tråd. Vid flera fel i samma läsning räcker det första.
- Ett nodfel ska bära källans text i `last_error()` (t.ex. "could not read node: Timeout was reached"), så att loggen säger något.
- Gärna också libcurls felkod för fallet utan HTTP-svar, om det går utan att den publika headern lär sig libcurl — ett eget litet enum (uppkoppling / tidsgräns / TLS / annat) räcker.

Inget av det ändrar beteendet för den som inte frågar.

### Klart när

Ett prov mot en lokal server som svarar 401, 403, 404, 429 och 503, och ett mot en adress som inte svarar, visar rätt värde efter `open_url()` och efter en strömmande läsning med `thread_count > 1`.

## 2. FULL ska klara källor med extra byte

### Läget

`create_like(path, source, WriteMode::Full)` vägrar en källa vars `point_record_length` är längre än formatets baslängd ("FULL does not support extra bytes", `las_writer.cpp` och `laz_writer.cpp`). Läsningen klarar sådana filer: `Byte14Decoder` finns, och `PointView::extra_bytes()` lämnar ut dem.

### Varför det behövs

Extra byte är inte längre ett kantfall. Nyare laserskanningar levereras i punktformat 6 med skannerns egna attribut som extra byte — ett verkligt exempel är postlängd 48: två `float64` (amplitud och reflektans) och en `uint16` (avvikelse). I ett och samma dataset blandas sådana filer med äldre på 30 byte.

FULL lovar att behålla det källan bär. I dag är valet för de filerna att inte kunna använda FULL alls, eller att anroparen själv klipper posten till baslängden och ljuger om headern för `create_like` — då tappas attributen bakom ett läge som lovar motsatsen. Det enda som saknas är kodaren; avkodaren och vyn är redan på plats, så rundgången går att pröva.

### Önskat

- `create_like(..., WriteMode::Full)` godtar punktformat 6 och 7 med extra byte, i både `LasWriter` och `LazWriter`.
- Extra Bytes-VLR:en (user id `LASF_Spec`, record id 4) följer med från källans header till utdatafilen, så att en läsare kan tolka fälten.
- `write(const PointView&)` kräver som i dag att vyns postlängd är skrivarens.
- En `Byte14Encoder` som spegel av avkodaren, med samma krav som de andra kodarna: referensens avkodare ska läsa tillbaka filen utan avvikelser.

Format 8–10 (NIR) och 4–5 (vågform) ingår inte.

### Klart när

En format 6-fil med 18 extra byte skrivs i FULL som LAS och LAZ, läses tillbaka med `Cache::Off`, och varje post är byte-identisk med källans. Extra Bytes-VLR:en är densamma. En oberoende läsare öppnar LAZ-filen och ger samma poster.

## Ordning

Del 1 är liten och fristående. Del 2 är större (en ny kodare) och kan komma i en senare tagg; de beror inte på varandra.
