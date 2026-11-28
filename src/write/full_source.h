#pragma once
#include "HLas.h"
#include "point_encode.h"
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <vector>

namespace HLas::detail {

// Vad en skrivare i FULL ärver ur sin källa: formatet, postens längd uppdelad
// i baslängd och extra byte, och den Extra Bytes-VLR som ska följa med.
//
// Kontrollerna ligger här och inte i respektive skrivare. LasWriter och
// LazWriter måste avvisa och godta exakt samma källor — en källa som den ena
// skriver och den andra avvisar vore en skillnad i vad FULL betyder.
//
// Header-only och utan LAZ-beroenden: LasWriter byggs även när LAZ är av.
struct FullSource {
    uint8_t  format = 0;
    uint16_t record_length = 0;   // hela posten, extra byte inräknade
    uint16_t base_length = 0;     // punktformatets egen längd
    uint16_t extra_bytes = 0;     // record_length - base_length
    // Färdig VLR att skriva efter headern: 54 byte huvud följt av källans data
    // byte för byte. Tom när ingen ska skrivas.
    std::vector<uint8_t> extra_bytes_vlr;
};

// Extra Bytes-VLR:ens identitet enligt LAS 1.4.
inline constexpr const char* kExtraBytesUserId   = "LASF_Spec";
inline constexpr uint16_t    kExtraBytesRecordId = 4;

inline bool is_extra_bytes_vlr(const VlrInfo& v) {
    // user_id är 16 byte och behöver inte vara nollterminerad; strncmp stannar
    // vid den första nollan i någon av dem, och "LASF_Spec" har sin på plats 9.
    return v.record_id == kExtraBytesRecordId &&
           std::strncmp(v.user_id, kExtraBytesUserId, sizeof v.user_id) == 0;
}

// Prövar en källa för FULL och fyller `out`. `vlrs_given` skiljer
// create_like() med VLR-lista från den utan: bara den förra får skriva en
// källa med extra byte. `text` får felets beskrivning när svaret inte är Ok.
//
// Bara den första VLR:en med user id "LASF_Spec" och record id 4 tas med, och
// bara när posten har extra byte; övriga VLR:er i listan ignoreras. Saknas den
// skrivs de extra byten ändå, utan VLR.
inline Status plan_full_source(const Header& src, const VlrInfo* vlrs, uint32_t vlr_count,
                               bool vlrs_given, FullSource& out, std::string& text) {
    out = FullSource{};

    // FULL skriver posterna oförändrade, och en post vi inte kan beskriva i
    // headern — eller inte koda — kan vi inte skriva. Att tyst falla tillbaka
    // på format 6 vore att tappa fält bakom ett läge som lovar motsatsen.
    if (!writer_supported_format(src.point_format)) {
        text = "FULL supports source point format 0-3, 6, 7 and 8";
        return Status::UnsupportedPointFormat;
    }
    const uint16_t base = las_record_len(src.point_format);
    if (src.point_record_length < base) {
        text = "FULL source record is shorter than its point format";
        return Status::UnsupportedPointFormat;
    }
    const uint16_t extra = static_cast<uint16_t>(src.point_record_length - base);

    if (extra > 0 && !writer_supports_extra_bytes(src.point_format)) {
        text = "FULL supports extra bytes only for point format 6, 7 and 8";
        return Status::UnsupportedPointFormat;
    }
    // Utan VLR-listan finns ingen fältbeskrivning att föra över, och en fil med
    // extra byte men utan den beskrivningen ska inte uppstå av misstag.
    if (extra > 0 && !vlrs_given) {
        text = "FULL with extra bytes requires create_like() with the source VLRs";
        return Status::UnsupportedPointFormat;
    }

    out.format        = src.point_format;
    out.record_length = src.point_record_length;
    out.base_length   = base;
    out.extra_bytes   = extra;
    if (extra == 0)
        return Status::Ok;

    if (vlr_count > 0 && !vlrs) {
        text = "VLR list is null";
        return Status::InvalidHeader;
    }
    for (uint32_t i = 0; i < vlr_count; ++i) {
        const VlrInfo& v = vlrs[i];
        if (!is_extra_bytes_vlr(v)) continue;
        if (v.data_size > 0 && !v.data) {
            text = "Extra Bytes VLR has no data";
            return Status::InvalidHeader;
        }
        // VLR-huvudets längdfält är uint16.
        if (v.data_size > 0xFFFFu) {
            text = "Extra Bytes VLR is too large";
            return Status::InvalidHeader;
        }
        const uint16_t len = static_cast<uint16_t>(v.data_size);
        try {
            out.extra_bytes_vlr.resize(sizeof(VlrHeader) + len);
        } catch (const std::bad_alloc&) {
            text = "out of memory";
            return Status::InvalidHeader;
        }
        // Beskrivningsfältet bärs inte av VlrInfo, så det skrivs med en egen
        // text. Datadelen — fältbeskrivningarna — kopieras oförändrad.
        build_vlr_header(out.extra_bytes_vlr.data(), kExtraBytesUserId,
                         kExtraBytesRecordId, len, "Extra Bytes");
        if (len) std::memcpy(out.extra_bytes_vlr.data() + sizeof(VlrHeader), v.data, len);
        break;
    }
    return Status::Ok;
}

} // namespace HLas::detail
