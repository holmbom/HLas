#pragma once
#ifdef HLAS_HAVE_LAZ

#include "arithmetic_encoder.h"
#include "nir14.h"
#include <cstdint>
#include <vector>

namespace HLas::detail::laz {

// NIR-lagrets KODARE i RGBNIR14, itemversion 3 och 4, spegel av Nir14Decoder.
//
// Punktformat 8 bär RGB och NIR i ett item med två lager. RGB-delen — de sex
// första byten — kodas av RGB14Encoder, som ger samma ström som RGB-lagret i
// RGBNIR14; den här klassen kodar de två sista. En symbol per punkt säger vilka
// av NIR-byten som ändrats, och varje ändrad byte kodas som differensen mot
// föregående punkts.
//
// Tillståndet är Nir14Context, samma struct som avkodaren använder.
class Nir14Encoder {
public:
    // `seed_nir` är de två NIR-byten ur chunkens första punkt, som anroparen
    // skriver rått; `context` är dess scannerkanal och `version` itemversionen
    // som skrivs i LAZ-VLR:en, 3 eller 4.
    void start_chunk(const uint8_t* seed_nir, uint32_t context,
                     uint16_t version = kItemVersion3);

    // `item` är punktens två NIR-byte (uint16 LE), `context` dess scannerkanal.
    void encode(uint32_t context, const uint8_t* item);

    // Avslutar strömmen. Måste anropas före append_size/append_data.
    void finish_chunk();

    // Lagrets längd (en uint32) respektive dess byte. Skilda för att formatet
    // kräver ALLA items lagerlängder först och sedan alla deras data.
    void append_size(std::vector<uint8_t>& out) const;
    void append_data(std::vector<uint8_t>& out) const;

    bool failed() const { return failed_; }

private:
    Nir14Context      contexts_[4];
    uint32_t          current_context_ = 0;
    uint16_t          version_ = kItemVersion3;
    ArithmeticEncoder enc_;

    // Lagret skrivs bara om någon punkt har ett annat NIR-värde än sin
    // föregångare. En chunk med konstant NIR kostar noll byte.
    bool valid_ = false;
    bool in_chunk_ = false;
    bool failed_ = false;
};

} // namespace HLas::detail::laz

#endif // HLAS_HAVE_LAZ
