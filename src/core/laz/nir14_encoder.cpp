#ifdef HLAS_HAVE_LAZ
#include "nir14_encoder.h"
#include <cassert>
#include <cstring>

namespace HLas::detail::laz {

void Nir14Encoder::start_chunk(const uint8_t* seed_nir, uint32_t context, uint16_t version) {
    assert(!in_chunk_);
    if (in_chunk_ || !seed_nir) { failed_ = true; return; }

    version_ = version;
    enc_.init();
    for (auto& c : contexts_) c.unused = true;
    current_context_ = context & 3u;
    uint16_t s;
    std::memcpy(&s, seed_nir, 2);
    contexts_[current_context_].init(s);

    valid_ = false;
    in_chunk_ = true;
    failed_ = false;
}

void Nir14Encoder::encode(uint32_t context, const uint8_t* item) {
    assert(in_chunk_);
    if (!in_chunk_ || failed_ || !item) { failed_ = true; return; }

    // Kontextbytet, samma som avkodarens — se switch_item_context().
    Nir14Context* last = &contexts_[switch_item_context(
        contexts_, current_context_, context, version_,
        [this](uint32_t to, uint32_t from) { contexts_[to].init(contexts_[from].last_item); })];
    Nir14Context& m = contexts_[current_context_];

    uint16_t now;
    std::memcpy(&now, item, 2);
    const uint16_t prev = last->last_item;

    const uint32_t sym = (((prev ^ now) & 0x00FFu) ? 1u : 0u)
                       | (((prev ^ now) & 0xFF00u) ? 2u : 0u);
    enc_.encodeSymbol(m.m_bytes_used, sym);
    if (sym & 1u)
        enc_.encodeSymbol(m.m_nir_diff[0],
                          static_cast<uint8_t>(int32_t(now & 0xFF) - int32_t(prev & 0xFF)));
    if (sym & 2u)
        enc_.encodeSymbol(m.m_nir_diff[1],
                          static_cast<uint8_t>(int32_t(now >> 8) - int32_t(prev >> 8)));
    if (sym)
        valid_ = true;

    // Skrivs tillbaka dit `last` pekar.
    last->last_item = now;

    if (enc_.failed())
        failed_ = true;
}

void Nir14Encoder::finish_chunk() {
    assert(in_chunk_);
    if (!in_chunk_) { failed_ = true; return; }
    in_chunk_ = false;

    enc_.done();
    if (enc_.failed())
        failed_ = true;
    if (enc_.size() > 0xFFFFFFFFull)
        failed_ = true;
}

void Nir14Encoder::append_size(std::vector<uint8_t>& out) const {
    if (failed_) return;
    put_u32_le(out, valid_ ? static_cast<uint32_t>(enc_.size()) : 0u);
}

void Nir14Encoder::append_data(std::vector<uint8_t>& out) const {
    if (failed_ || !valid_)
        return;
    out.insert(out.end(), enc_.bytes().begin(), enc_.bytes().end());
}

} // namespace HLas::detail::laz

#endif // HLAS_HAVE_LAZ
