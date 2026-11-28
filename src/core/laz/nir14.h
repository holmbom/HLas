#pragma once
#ifdef HLAS_HAVE_LAZ

#include "arithmetic.h"
#include "item_context.h"
#include <cstdint>
#include <vector>

namespace HLas::detail::laz {

// Tillståndet för NIR-kanalen i en scannerkanal. Delas av Nir14Decoder och
// Nir14Encoder — init() är det enda stället en kontext sätts upp.
struct Nir14Context {
    bool        unused = true;
    uint16_t    last_item = 0;     // senaste NIR-värdet
    SymbolModel m_bytes_used;      // 4 symboler: bit 0 låg byte, bit 1 hög byte
    SymbolModel m_nir_diff[2];     // låg respektive hög byte, 256 symboler var

    void init(uint16_t seed);
};

// NIR-lagret i RGBNIR14, itemversion 3 och 4 (punktformat 8, lagerindelat).
//
// RGBNIR14 är ett item med TVÅ lager: RGB och NIR, med var sin längd i chunkens
// lagerhuvud och var sin aritmetiska ström. RGB-delen — de sex första byten —
// har samma form som RGB14 och avkodas av RGB14Decoder; den här klassen tar de
// två sista. RGB:s längd och data ligger före NIR:s.
//
// En NIR-byte som skiljer sig från föregående punkts kodas som differensen mot
// den; vilka av de två byten som följer säger en symbol per punkt.
class Nir14Decoder {
public:
    // Läser lagrets längd (en uint32) och flyttar fram `ptr`.
    void read_chunk_sizes(const uint8_t*& ptr);

    static constexpr uint64_t kChunkSizeHeaderBytes = 4;
    uint64_t declared_layer_bytes() const { return num_bytes_; }

    // `seed` pekar på seed-postens två NIR-byte, `context` är dess scannerkanal
    // och `version` RGBNIR14-itemets version ur LAZ-VLR:en, 3 eller 4.
    void init_chunk(const uint8_t*& ptr, const uint8_t* seed, uint32_t context,
                    uint16_t version = kItemVersion3);

    // Skriver punktens två NIR-byte till `dest`.
    void decompress(uint32_t context, uint8_t* dest);

private:
    uint32_t             num_bytes_ = 0;
    std::vector<uint8_t> layer_bytes_;
    ArithmeticDecoder    dec_;
    bool                 changed_ = false;
    uint32_t             current_context_ = 0;
    uint16_t             version_ = kItemVersion3;
    Nir14Context         contexts_[4];
};

} // namespace HLas::detail::laz

#endif // HLAS_HAVE_LAZ
