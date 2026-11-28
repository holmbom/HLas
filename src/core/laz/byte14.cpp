#ifdef HLAS_HAVE_LAZ
#include "byte14.h"
#include "integer_compressor.h"
#include <cstring>

namespace HLas::detail::laz {

void Byte14Context::init(const uint8_t* seed, uint16_t n) {
    unused = false;
    last_item.assign(seed, seed + n);
    m_bytes.resize(n);
    for (auto& m : m_bytes) m.init(256);
}

void Byte14Decoder::read_chunk_sizes(const uint8_t*& ptr, uint16_t num_bytes) {
    num_bytes_ = num_bytes;
    sizes_.resize(num_bytes);
    for (uint16_t i = 0; i < num_bytes; ++i) {
        std::memcpy(&sizes_[i], ptr, 4);
        ptr += 4;
    }
}

uint64_t Byte14Decoder::declared_layer_bytes() const {
    uint64_t sum = 0;
    for (uint32_t s : sizes_) sum += s;
    return sum;
}

void Byte14Decoder::init_chunk(const uint8_t*& ptr, const uint8_t* seed, uint32_t context,
                               uint16_t version) {
    version_ = version;
    // Lagren ligger efter varandra i byteordning. Alla kopieras till en egen
    // buffert, och varje lager med data får sin avkodare pekad in i den.
    layer_bytes_.resize(static_cast<size_t>(declared_layer_bytes()));
    if (!layer_bytes_.empty())
        std::memcpy(layer_bytes_.data(), ptr, layer_bytes_.size());
    ptr += layer_bytes_.size();

    dec_.resize(num_bytes_);
    changed_.assign(num_bytes_, 0);
    size_t off = 0;
    for (uint16_t i = 0; i < num_bytes_; ++i) {
        if (sizes_[i] > 0) {
            dec_[i].init(layer_bytes_.data() + off, sizes_[i]);
            changed_[i] = 1;
            off += sizes_[i];
        }
    }

    for (auto& c : contexts_) c.unused = true;
    current_context_ = context & 3u;
    contexts_[current_context_].init(seed, num_bytes_);
}

void Byte14Decoder::decompress(uint32_t context, uint8_t* dest) {
    // Kontextbytet — se switch_item_context(). Det sker för varje punkt, också
    // när alla lager är tomma: ett lager avgör "ändrat" för sin egen byte.
    const uint32_t li = switch_item_context(contexts_, current_context_, context, version_,
        [this](uint32_t to, uint32_t from) {
            contexts_[to].init(contexts_[from].last_item.data(), num_bytes_);
        });
    uint8_t* last = contexts_[li].last_item.data();

    auto& models = contexts_[current_context_].m_bytes;
    for (uint16_t i = 0; i < num_bytes_; ++i) {
        if (changed_[i])
            last[i] = ISum8(last[i], static_cast<int32_t>(dec_[i].decodeSymbol(models[i])));
        dest[i] = last[i];
    }
}

} // namespace HLas::detail::laz

#endif // HLAS_HAVE_LAZ
