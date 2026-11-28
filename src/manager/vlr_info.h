#pragma once
#include "HLas.h"
#include "vlr_parser.h"
#include <cstdint>
#include <cstring>
#include <vector>

namespace HLas::detail {

// VLR nummer `index` i den publika formen, och ett nollställt VlrInfo när
// index ligger utanför listan. `data` pekar in i läsarens buffert och gäller så
// länge läsaren är öppen.
//
// Ligger här och inte i vlr_parser.h, eftersom core inte känner den publika
// headern.
inline VlrInfo vlr_info_at(const std::vector<Vlr>& vlrs, uint32_t index) {
    VlrInfo info{};
    if (index < vlrs.size()) {
        const Vlr& v = vlrs[index];
        std::memcpy(info.user_id, v.user_id, sizeof info.user_id);
        info.record_id = v.record_id;
        info.data = v.data;
        info.data_size = v.data_size;
    }
    return info;
}

} // namespace HLas::detail
