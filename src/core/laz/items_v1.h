#pragma once
#ifdef HLAS_HAVE_LAZ

#include "arithmetic.h"
#include "integer_compressor.h"
#include <cstdint>
#include <cstring>
#include <vector>

namespace HLas::detail::laz {

// De punktvisa itemen i ITEMVERSION 1 — Point10, GPSTime11, RGB12 och Byte —
// för punktformat 0–3. Version 1 är formatets äldsta kodning och en EGEN
// kodning, inte en variant av version 2: andra modeller, andra prediktioner
// och GPS-tider som inte ryms i 32 bitar skrivs som råa 64-bitarsvärden.
// HLas läser version 1 men skriver den inte; skrivarna skriver version 2.
//
// Gränssnittet är detsamma som version 2-avkodarnas: init() binder den
// aritmetiska ström som alla items i chunken delar, och första anropet till
// decompress() får seed-posten och lämnar ut den oförändrad.

// Point10 i version 1: koordinaterna predikteras ur medianen av de tre senaste
// differenserna, och de övriga fälten kodas bara när en ändringsmask säger det.
class Point10V1Decoder {
public:
    void init(ArithmeticDecoder& dec) {
        dec_ = &dec;
        ic_dx_.init(dec, 32, 1);
        ic_dy_.init(dec, 32, 20);
        ic_z_.init(dec, 32, 20);
        ic_intensity_.init(dec, 16, 1);
        ic_scan_angle_rank_.init(dec, 8, 2);
        ic_point_source_.init(dec, 16, 1);
        m_changed_values_.init(64);
        for (bool& u : bit_byte_used_) u = false;
        for (bool& u : classification_used_) u = false;
        for (bool& u : user_data_used_) u = false;
        for (int32_t& d : last_x_diff_) d = 0;
        for (int32_t& d : last_y_diff_) d = 0;
        last_incr_ = 0;
        first_ = true;
    }

    // `dest` får postens 20 byte.
    void decompress(const uint8_t* seed, uint8_t* dest) {
        if (first_) {
            std::memcpy(last_, seed, 20);
            std::memcpy(dest, seed, 20);
            first_ = false;
            return;
        }

        const int32_t median_x = median3(last_x_diff_);
        const int32_t median_y = median3(last_y_diff_);

        const int32_t x_diff = ic_dx_.decompress(median_x, 0);
        set_i32(0, ISum32(get_i32(0), x_diff));
        // Antalet korrektionsbitar i X väljer kontext för Y, och medelvärdet av
        // X:s och Y:s för Z och scanvinkeln.
        uint32_t k_bits = ic_dx_.last_k();
        const int32_t y_diff = ic_dy_.decompress(median_y, k_bits < 19 ? k_bits : 19);
        set_i32(4, ISum32(get_i32(4), y_diff));
        k_bits = (k_bits + ic_dy_.last_k()) / 2;
        set_i32(8, ic_z_.decompress(get_i32(8), k_bits < 19 ? k_bits : 19));

        const uint32_t changed = dec_->decodeSymbol(m_changed_values_);
        if (changed) {
            if (changed & 32) {
                uint16_t v; std::memcpy(&v, last_ + 12, 2);
                v = static_cast<uint16_t>(ic_intensity_.decompress(v, 0));
                std::memcpy(last_ + 12, &v, 2);
            }
            if (changed & 16)
                last_[14] = decode_byte(bit_byte_, bit_byte_used_, last_[14]);
            if (changed & 8)
                last_[15] = decode_byte(classification_, classification_used_, last_[15]);
            if (changed & 4)
                last_[16] = static_cast<uint8_t>(
                    ic_scan_angle_rank_.decompress(last_[16], k_bits < 3 ? 1u : 0u));
            if (changed & 2)
                last_[17] = decode_byte(user_data_, user_data_used_, last_[17]);
            if (changed & 1) {
                uint16_t v; std::memcpy(&v, last_ + 18, 2);
                v = static_cast<uint16_t>(ic_point_source_.decompress(v, 0));
                std::memcpy(last_ + 18, &v, 2);
            }
        }

        last_x_diff_[last_incr_] = x_diff;
        last_y_diff_[last_incr_] = y_diff;
        last_incr_ = (last_incr_ + 1) % 3;

        std::memcpy(dest, last_, 20);
    }

private:
    // Medianen av de tre senaste differenserna.
    static int32_t median3(const int32_t* d) {
        if (d[0] < d[1]) {
            if (d[1] < d[2]) return d[1];
            if (d[0] < d[2]) return d[2];
            return d[0];
        }
        if (d[0] < d[2]) return d[0];
        if (d[1] < d[2]) return d[2];
        return d[1];
    }

    // En symbolmodell per föregående värde, tagen i bruk första gången den
    // behövs.
    uint8_t decode_byte(SymbolModel* models, bool* used, uint8_t last) {
        if (!used[last]) {
            models[last].init(256);
            used[last] = true;
        }
        return static_cast<uint8_t>(dec_->decodeSymbol(models[last]));
    }

    int32_t get_i32(int off) const { int32_t v; std::memcpy(&v, last_ + off, 4); return v; }
    void set_i32(int off, int32_t v) { std::memcpy(last_ + off, &v, 4); }

    ArithmeticDecoder* dec_ = nullptr;
    IntegerCompressor  ic_dx_, ic_dy_, ic_z_;
    IntegerCompressor  ic_intensity_, ic_scan_angle_rank_, ic_point_source_;
    SymbolModel        m_changed_values_;
    SymbolModel        bit_byte_[256];
    SymbolModel        classification_[256];
    SymbolModel        user_data_[256];
    bool               bit_byte_used_[256] = {};
    bool               classification_used_[256] = {};
    bool               user_data_used_[256] = {};
    int32_t            last_x_diff_[3] = {};
    int32_t            last_y_diff_[3] = {};
    uint32_t           last_incr_ = 0;
    uint8_t            last_[20] = {};
    bool               first_ = true;
};

// GPSTime11 i version 1: tiden räknas som ett int64-bitmönster. En differens
// som ryms i 32 bitar kodas mot en multipel av föregående differens; en som
// inte ryms skrivs som rått 64-bitarsvärde.
class GPSTime11V1Decoder {
public:
    void init(ArithmeticDecoder& dec) {
        dec_ = &dec;
        m_multi_.init(kMultiMax);
        m_0diff_.init(3);
        ic_.init(dec, 32, 6);
        last_diff_ = 0;
        extreme_counter_ = 0;
        first_ = true;
    }

    // `dest` får postens 8 byte.
    void decompress(const uint8_t* seed, uint8_t* dest) {
        if (first_) {
            std::memcpy(&last_, seed, 8);
            std::memcpy(dest, seed, 8);
            first_ = false;
            return;
        }

        if (last_diff_ == 0) {
            const uint32_t multi = dec_->decodeSymbol(m_0diff_);
            if (multi == 1) {
                last_diff_ = ic_.decompress(0, 0);
                last_ = ISum64(last_, last_diff_);
            } else if (multi == 2) {
                last_ = static_cast<int64_t>(read_int64());
            }
            // multi == 0: samma tid som förra punkten.
        } else {
            const int32_t multi = static_cast<int32_t>(dec_->decodeSymbol(m_multi_));
            if (multi < kMultiMax - 2) {
                int32_t diff;
                if (multi == 1) {
                    diff = ic_.decompress(last_diff_, 1);
                    last_diff_ = diff;
                    extreme_counter_ = 0;
                } else if (multi == 0) {
                    diff = ic_.decompress(last_diff_ / 4, 2);
                    if (++extreme_counter_ > 3) {
                        last_diff_ = diff;
                        extreme_counter_ = 0;
                    }
                } else if (multi < 10) {
                    diff = ic_.decompress(IMul32(multi, last_diff_), 3);
                } else if (multi < 50) {
                    diff = ic_.decompress(IMul32(multi, last_diff_), 4);
                } else {
                    diff = ic_.decompress(IMul32(multi, last_diff_), 5);
                    if (multi == kMultiMax - 3 && ++extreme_counter_ > 3) {
                        last_diff_ = diff;
                        extreme_counter_ = 0;
                    }
                }
                last_ = ISum64(last_, diff);
            } else if (multi < kMultiMax - 1) {
                last_ = static_cast<int64_t>(read_int64());
            }
            // multi == kMultiMax - 1: samma tid som förra punkten.
        }
        std::memcpy(dest, &last_, 8);
    }

private:
    static constexpr int32_t kMultiMax = 512;

    uint64_t read_int64() {
        const uint64_t lo = dec_->readInt();
        const uint64_t hi = dec_->readInt();
        return (hi << 32) | lo;
    }

    ArithmeticDecoder* dec_ = nullptr;
    SymbolModel        m_multi_;
    SymbolModel        m_0diff_;
    IntegerCompressor  ic_;
    int64_t            last_ = 0;
    int32_t            last_diff_ = 0;
    int32_t            extreme_counter_ = 0;
    bool               first_ = true;
};

// RGB12 i version 1: en mask säger vilka av de sex halvbyten som ändrats, och
// varje ändrat halvbyte kodas mot samma halvbyte i föregående punkt.
class RGB12V1Decoder {
public:
    void init(ArithmeticDecoder& dec) {
        dec_ = &dec;
        m_byte_used_.init(64);
        ic_.init(dec, 8, 6);
        first_ = true;
    }

    // `dest` får postens 6 byte: R, G, B som uint16.
    void decompress(const uint8_t* seed, uint8_t* dest) {
        if (first_) {
            std::memcpy(last_, seed, 6);
            std::memcpy(dest, seed, 6);
            first_ = false;
            return;
        }
        const uint32_t sym = dec_->decodeSymbol(m_byte_used_);
        uint16_t now[3];
        for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t lo_bit = 2 * c, hi_bit = 2 * c + 1;
            uint16_t v = (sym & (1u << lo_bit))
                ? static_cast<uint16_t>(ic_.decompress(last_[c] & 0xFF, lo_bit))
                : static_cast<uint16_t>(last_[c] & 0xFF);
            v |= (sym & (1u << hi_bit))
                ? static_cast<uint16_t>(static_cast<uint16_t>(ic_.decompress(last_[c] >> 8, hi_bit)) << 8)
                : static_cast<uint16_t>(last_[c] & 0xFF00);
            now[c] = v;
        }
        std::memcpy(last_, now, 6);
        std::memcpy(dest, now, 6);
    }

private:
    ArithmeticDecoder* dec_ = nullptr;
    SymbolModel        m_byte_used_;
    IntegerCompressor  ic_;
    uint16_t           last_[3] = {};
    bool               first_ = true;
};

// Byte i version 1: varje extra byte kodas mot samma byte i föregående punkt,
// med en kontext per byte.
class ByteV1Decoder {
public:
    void init(ArithmeticDecoder& dec, uint16_t num_bytes) {
        num_bytes_ = num_bytes;
        ic_.init(dec, 8, num_bytes);
        last_.assign(num_bytes, 0);
        first_ = true;
    }

    // `dest` får postens `num_bytes` extra byte.
    void decompress(const uint8_t* seed, uint8_t* dest) {
        if (first_) {
            std::memcpy(last_.data(), seed, num_bytes_);
            std::memcpy(dest, seed, num_bytes_);
            first_ = false;
            return;
        }
        for (uint16_t i = 0; i < num_bytes_; ++i)
            last_[i] = static_cast<uint8_t>(ic_.decompress(last_[i], i));
        std::memcpy(dest, last_.data(), num_bytes_);
    }

private:
    IntegerCompressor    ic_;
    std::vector<uint8_t> last_;
    uint16_t             num_bytes_ = 0;
    bool                 first_ = true;
};

} // namespace HLas::detail::laz

#endif // HLAS_HAVE_LAZ
