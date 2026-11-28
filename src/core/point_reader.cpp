#include "point_reader.h"
#include <cstring>

namespace HLas::detail {

ErrorCode PointReader::init(const ParsedHeader& header,
                            const uint8_t* file_buffer, size_t file_size) {
    format_ = header.point_format_id;
    record_length_ = header.point_record_length;
    point_count_ = header.point_count;

    if (format_ > 10)
        return ErrorCode::UnsupportedPointFormat;

    extra_bytes_ = record_length_ - kMinPointSize[format_];
    class_offset_ = (format_ <= 5) ? 15 : 16;

    // Punktdatan måste rymmas i filen. Med division och inte produkt: antalet
    // kommer ur filen, och `point_count * record_length` kan spilla över
    // uint64 och då se ut att rymmas — varpå läsningen sker utanför filen.
    if (header.offset_to_point_data > file_size)
        return ErrorCode::ReadPastEnd;
    const uint64_t room = file_size - header.offset_to_point_data;
    if (record_length_ != 0 && point_count_ > room / record_length_)
        return ErrorCode::ReadPastEnd;

    point_data_ = file_buffer + header.offset_to_point_data;

    return ErrorCode::Ok;
}

} // namespace HLas::detail
