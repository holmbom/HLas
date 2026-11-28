#pragma once
#ifdef HLAS_HAVE_LAZ

#include "arithmetic.h"
#include "item_context.h"
#include <cstdint>
#include <vector>

namespace HLas::detail::laz {

// Tillståndet för de extra byten i en scannerkanal. Delas av Byte14Decoder och
// Byte14Encoder — init() är det enda stället en kontext sätts upp.
struct Byte14Context {
    bool unused = true;
    std::vector<uint8_t>     last_item;  // senaste värdet per byte
    std::vector<SymbolModel> m_bytes;    // en modell per byte, 256 symboler var

    // Tar kontexten i bruk: `seed` (n byte) blir senaste värdet och modellerna
    // nollställs. `seed` får inte peka in i den här kontextens egen last_item.
    void init(const uint8_t* seed, uint16_t n);
};

// Lagerhuvudets storlek för Byte14: en uint32-längd per extra byte.
inline constexpr uint64_t byte14_size_header_bytes(uint16_t n) { return 4ull * n; }

// Byte14-avkodare för itemversion 3 och 4: de extra byten i punktformat 6–10
// (lagerindelat).
//
// Varje extra byte har ett EGET lager — en egen längd i chunkens lagerhuvud
// och en egen aritmetisk ström. Ett lager med längd 0 betyder att byten aldrig
// ändras i chunken; den upprepar då senaste värdet utan att något avkodas.
class Byte14Decoder {
public:
    // Läser `num_bytes` lagerlängder (uint32) och flyttar fram `ptr`. Anroparen
    // har kontrollerat att byte14_size_header_bytes(num_bytes) byte ryms.
    void read_chunk_sizes(const uint8_t*& ptr, uint16_t num_bytes);

    // Summan av de längder read_chunk_sizes läste, i uint64 — längderna kommer
    // ur filen och kan tillsammans spilla över 32 bitar.
    uint64_t declared_layer_bytes() const;

    // Läser lagren och sätter upp kanalkontexten ur seed-postens extra byte.
    // Anroparen har kontrollerat att declared_layer_bytes() byte ryms.
    // `version` är itemets version ur LAZ-VLR:en, 3 eller 4.
    void init_chunk(const uint8_t*& ptr, const uint8_t* seed, uint32_t context,
                    uint16_t version = kItemVersion3);

    // Avkodar en punkts extra byte till `dest`. `context` är punktens
    // scannerkanal, som Point14-avkodaren redan räknat fram.
    void decompress(uint32_t context, uint8_t* dest);

private:
    uint16_t                       num_bytes_ = 0;
    std::vector<uint32_t>          sizes_;        // per byte: lagrets längd
    std::vector<uint8_t>           changed_;      // per byte: har lagret data?
    std::vector<ArithmeticDecoder> dec_;          // per byte
    std::vector<uint8_t>           layer_bytes_;  // alla lager efter varandra
    uint32_t                       current_context_ = 0;
    uint16_t                       version_ = kItemVersion3;
    Byte14Context                  contexts_[4];
};

} // namespace HLas::detail::laz

#endif // HLAS_HAVE_LAZ
