#pragma once
#ifdef HLAS_HAVE_LAZ

#include "arithmetic_encoder.h"
#include "byte14.h"
#include <cstdint>
#include <vector>

namespace HLas::detail::laz {

// Byte14-KODARE för itemversion 3 och 4, spegel av Byte14Decoder: de extra
// byten i punktformat 6–10.
//
// Varje extra byte har sitt EGET lager — en egen aritmetisk ström och en egen
// längd i chunkens lagerhuvud. En byte kodas som skillnaden mot samma byte i
// föregående punkt, med en modell per byte och scannerkanal.
//
// Varje byte kodas för VARJE punkt, också när den inte ändrats: annars hamnar
// modellerna ur fas med avkodarens. Men ett lager skrivs bara om dess byte
// någon gång ändrats i chunken — annars är längden noll och lagret saknar data.
//
// Tillståndet är Byte14Context, samma struct som avkodaren använder.
class Byte14Encoder {
public:
    // `seed` är de extra byten ur chunkens första punkt, som anroparen skriver
    // rått; `num_bytes` är deras antal, `context` seed-punktens scannerkanal och
    // `version` itemversionen som skrivs i LAZ-VLR:en, 3 eller 4.
    void start_chunk(const uint8_t* seed, uint16_t num_bytes, uint32_t context,
                     uint16_t version = kItemVersion3);

    // `item` är punktens extra byte, `context` punktens scannerkanal.
    void encode(uint32_t context, const uint8_t* item);

    // Avslutar strömmarna. Måste anropas före append_sizes/append_data.
    void finish_chunk();

    // Lagerlängderna (num_bytes st uint32) respektive lagrens data i byteordning.
    // Skilda för att formatet kräver ALLA items lagerlängder först och sedan
    // alla deras data.
    void append_sizes(std::vector<uint8_t>& out) const;
    void append_data(std::vector<uint8_t>& out) const;

    bool failed() const { return failed_; }

private:
    Byte14Context                  contexts_[4];
    std::vector<ArithmeticEncoder> enc_;
    std::vector<uint8_t>           changed_;   // per byte: har den ändrats i chunken?
    std::vector<uint32_t>          sizes_;     // per byte: lagrets längd, 0 = tomt
    uint32_t                       current_context_ = 0;
    uint16_t                       num_bytes_ = 0;
    uint16_t                       version_ = kItemVersion3;
    bool                           in_chunk_ = false;
    bool                           failed_ = false;
};

} // namespace HLas::detail::laz

#endif // HLAS_HAVE_LAZ
