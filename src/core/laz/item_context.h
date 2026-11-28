#pragma once
#ifdef HLAS_HAVE_LAZ

#include <cstdint>

namespace HLas::detail::laz {

// Itemversionen för de lagerindelade itemen — Point14, RGB14, RGBNIR14 och
// Byte14 — som den står i LAZ-VLR:en. Formatet har två: 3 och 4. De kodar
// varje item likadant och skiljer sig BARA vid byte av scannerkanal, på två
// ställen:
//
//   - vilken kontext Point14 lämnar över till de övriga itemen
//     (item_context() nedan), och
//   - vad RGB14, NIR och Byte14 räknar mot efter ett byte till en kanal som
//     redan använts (last_follows_channel() nedan).
//
// Version 2 förekommer i filer från en tidig skrivare och betyder version 3.
inline constexpr uint16_t kItemVersion3 = 3;
inline constexpr uint16_t kItemVersion4 = 4;

// Itemversionen ur LAZ-VLR:en som 3 eller 4, eller 0 för en version formatet
// inte har. En okänd version avkodas inte — att gissa hade gett fel värden
// utan felkod.
inline uint16_t layered_item_version(uint16_t vlr_version) {
    switch (vlr_version) {
        case 2:
        case 3:  return kItemVersion3;
        case 4:  return kItemVersion4;
        default: return 0;
    }
}

// Kontexten som RGB14, NIR och Byte14 kodas och avkodas i, för en punkt efter
// chunkens första. `version` är Point14-itemets version, för det är Point14
// som lämnar över kontexten.
//
// Version 4: punktens scannerkanal.
//
// Version 3: INTE punktens scannerkanal. Kontexten lämnas över från Point14 i
// en variabel som är noll vid varje punkt och bara sätts när scannerkanalen
// BYTS vid just den punkten. En punkt i samma kanal som föregående ger därför
// kontext 0 till de övriga itemen, också när kanalen är 1, 2 eller 3 — och då
// byter de kontext till 0. Andra läsare och skrivare tolkar version 3-filer
// så, och en kodare eller avkodare som använder kanalen rakt av ger fel värden
// så snart en kanal utom 0 håller i sig över två punkter.
//
// Vid chunkens början — init_chunk/start_chunk — är kontexten seed-punktens
// kanal i båda versionerna.
//
// `prev_channel` är föregående punkts scannerkanal, `channel` den här punktens.
inline uint32_t item_context(uint32_t prev_channel, uint32_t channel,
                             uint16_t version = kItemVersion3) {
    if (version >= kItemVersion4)
        return channel;
    return channel != prev_channel ? channel : 0u;
}

// Om RGB14, NIR och Byte14 efter ett kontextbyte räknar mot den NYA kontextens
// senaste värde. `version` är det egna itemets version.
//
// Byts kontexten till en som är oanvänd tas den i bruk med föregående
// kontexts senaste värde, och därefter räknas mot den — i båda versionerna.
// Skillnaden är bytet till en kontext som REDAN använts:
//
//   Version 4: differensen räknas mot den nya kontextens senaste värde, och
//   dit skrivs det avkodade värdet.
//
//   Version 3: differensen räknas fortfarande mot FÖREGÅENDE kontexts senaste
//   värde, och dit skrivs det tillbaka — medan modellerna hämtas ur den nya
//   kontexten. Det är formatets beteende i version 3, och andra läsare tolkar
//   filerna så.
inline bool last_follows_channel(uint16_t version) {
    return version >= kItemVersion4;
}

// Kontextbytet i RGB14, NIR och Byte14, som beskrivet ovan. Kodare och
// avkodare går alla genom den här funktionen, så att de inte kan glida isär.
//
// `contexts` är itemets fyra kontexter och `current` den kontext modellerna
// senast hämtades ur. Efter anropet är `current` den begärda kontexten
// (`context` modulo 4), och modellerna hämtas ur den. En oanvänd kontext tas i
// bruk genom `init_from(ny, föregående)`, som fyller den nya kontexten ur den
// föregåendes senaste värde.
//
// Returvärdet är kontexten som `last` pekar i: den vars senaste värde
// differensen räknas mot och dit det nya värdet skrivs tillbaka. Det är den
// nya kontexten om den var oanvänd eller om last_follows_channel(version),
// annars den föregående.
template <typename Context, typename InitFrom>
inline uint32_t switch_item_context(Context (&contexts)[4], uint32_t& current,
                                    uint32_t context, uint16_t version,
                                    InitFrom&& init_from) {
    const uint32_t ctx = context & 3u;
    uint32_t last = current;
    if (ctx != current) {
        current = ctx;
        const bool fresh = contexts[ctx].unused;
        if (fresh)
            init_from(ctx, last);
        if (fresh || last_follows_channel(version))
            last = ctx;
    }
    return last;
}

} // namespace HLas::detail::laz

#endif // HLAS_HAVE_LAZ
