#ifdef HLAS_HAVE_LAZ
#include "nir14.h"
#include "integer_compressor.h"
#include <cstring>

namespace HLas::detail::laz {

void Nir14Context::init(uint16_t seed) {
    unused = false;
    last_item = seed;
    m_bytes_used.init(4);
    m_nir_diff[0].init(256);
    m_nir_diff[1].init(256);
}

void Nir14Decoder::read_chunk_sizes(const uint8_t*& ptr) {
    std::memcpy(&num_bytes_, ptr, 4);
    ptr += 4;
}

void Nir14Decoder::init_chunk(const uint8_t*& ptr, const uint8_t* seed, uint32_t context,
                              uint16_t version) {
    version_ = version;
    if (num_bytes_ > 0) {
        layer_bytes_.resize(num_bytes_);
        std::memcpy(layer_bytes_.data(), ptr, num_bytes_);
        ptr += num_bytes_;
        dec_.init(layer_bytes_.data(), num_bytes_);
        changed_ = true;
    } else {
        changed_ = false;
    }

    for (auto& c : contexts_) c.unused = true;
    current_context_ = context & 3u;
    uint16_t s;
    std::memcpy(&s, seed, 2);
    contexts_[current_context_].init(s);
}

void Nir14Decoder::decompress(uint32_t context, uint8_t* dest) {
    // Kontextbytet — se switch_item_context(). Det sker också när lagret är
    // tomt, så att kontexterna följer punkterna precis som i kodaren.
    Nir14Context* last = &contexts_[switch_item_context(
        contexts_, current_context_, context, version_,
        [this](uint32_t to, uint32_t from) { contexts_[to].init(contexts_[from].last_item); })];

    uint16_t nir = last->last_item;
    if (changed_) {
        Nir14Context& m = contexts_[current_context_];
        const uint32_t sym = dec_.decodeSymbol(m.m_bytes_used);
        uint8_t lo = static_cast<uint8_t>(nir & 0xFF);
        uint8_t hi = static_cast<uint8_t>(nir >> 8);
        if (sym & 1u)
            lo = ISum8(lo, static_cast<int32_t>(dec_.decodeSymbol(m.m_nir_diff[0])));
        if (sym & 2u)
            hi = ISum8(hi, static_cast<int32_t>(dec_.decodeSymbol(m.m_nir_diff[1])));
        nir = static_cast<uint16_t>(lo | (hi << 8));
        // Skrivs tillbaka dit `last` pekar — se ovan.
        last->last_item = nir;
    }
    std::memcpy(dest, &nir, 2);
}

} // namespace HLas::detail::laz

#endif // HLAS_HAVE_LAZ
