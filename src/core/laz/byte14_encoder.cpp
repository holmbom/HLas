#ifdef HLAS_HAVE_LAZ
#include "byte14_encoder.h"
#include <cassert>

namespace HLas::detail::laz {

void Byte14Encoder::start_chunk(const uint8_t* seed, uint16_t num_bytes, uint32_t context,
                                uint16_t version) {
    // Att starta om mitt i en chunk skulle kasta det som kodats utan att någon
    // märkte det. Kontrollen gäller även i release.
    assert(!in_chunk_);
    if (in_chunk_ || num_bytes == 0 || !seed) { failed_ = true; return; }

    num_bytes_ = num_bytes;
    version_ = version;
    enc_.resize(num_bytes);
    for (auto& e : enc_) e.init();
    changed_.assign(num_bytes, 0);
    sizes_.assign(num_bytes, 0);

    for (auto& c : contexts_) c.unused = true;
    current_context_ = context & 3u;
    contexts_[current_context_].init(seed, num_bytes);

    in_chunk_ = true;
    failed_ = false;
}

void Byte14Encoder::encode(uint32_t context, const uint8_t* item) {
    assert(in_chunk_);
    if (!in_chunk_ || failed_ || !item) { failed_ = true; return; }

    // Kontextbytet, samma som avkodarens — se switch_item_context().
    const uint32_t li = switch_item_context(contexts_, current_context_, context, version_,
        [this](uint32_t to, uint32_t from) {
            contexts_[to].init(contexts_[from].last_item.data(), num_bytes_);
        });
    uint8_t* last = contexts_[li].last_item.data();

    // Varje byte kodas för varje punkt, också när den inte ändrats — annars
    // hamnar modellerna ur fas med avkodarens. Differensen tas modulo 256.
    auto& models = contexts_[current_context_].m_bytes;
    for (uint16_t i = 0; i < num_bytes_; ++i) {
        const uint8_t sym = static_cast<uint8_t>(int32_t(item[i]) - int32_t(last[i]));
        enc_[i].encodeSymbol(models[i], sym);
        if (sym) {
            changed_[i] = 1;
            last[i] = item[i];
        }
    }

    for (const auto& e : enc_)
        if (e.failed()) { failed_ = true; break; }
}

void Byte14Encoder::finish_chunk() {
    assert(in_chunk_);
    if (!in_chunk_) { failed_ = true; return; }
    in_chunk_ = false;

    for (auto& e : enc_) {
        e.done();
        if (e.failed()) failed_ = true;
        // Lagerlängden är 32 bitar i formatet; en tyst trunkering hade lagt
        // resten av chunken ur fas.
        if (e.size() > 0xFFFFFFFFull) failed_ = true;
    }

    // Ett lager vars byte aldrig ändrats skrivs inte: längden är noll och
    // avkodaren upprepar seed-värdet.
    for (uint16_t i = 0; i < num_bytes_; ++i)
        sizes_[i] = (!failed_ && changed_[i]) ? static_cast<uint32_t>(enc_[i].size()) : 0u;
}

void Byte14Encoder::append_sizes(std::vector<uint8_t>& out) const {
    // Har något gått fel skrivs ingenting alls — en halv chunk i bufferten går
    // inte att skilja från en giltig.
    if (failed_) return;
    for (uint32_t n : sizes_)
        put_u32_le(out, n);
}

void Byte14Encoder::append_data(std::vector<uint8_t>& out) const {
    if (failed_) return;
    for (uint16_t i = 0; i < num_bytes_; ++i)
        if (sizes_[i])
            out.insert(out.end(), enc_[i].bytes().begin(), enc_[i].bytes().end());
}

} // namespace HLas::detail::laz

#endif // HLAS_HAVE_LAZ
