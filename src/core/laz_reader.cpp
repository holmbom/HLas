#ifdef HLAS_HAVE_LAZ
#include "laz_reader.h"
#include "laz/arithmetic.h"
#include "laz/integer_compressor.h"
#include "laz/point10.h"
#include "laz/gpstime11.h"
#include "laz/rgb12.h"
#include "laz/byte_item.h"
#include "laz/point14.h"
#include "laz/rgb14.h"
#include "laz/nir14.h"
#include "laz/byte14.h"
#include "laz/item_context.h"
#include "laz/items_v1.h"
#include <cstring>
#include <memory>
#include <new>

namespace HLas::detail {

using namespace laz;

namespace {

// Allokerar bufferten för `count` uppackade poster. Antalet kommer ur
// filhuvudet, så storleken prövas mot spill innan något allokeras, och en
// allokering som ändå misslyckas blir en felkod i stället för ett
// std::bad_alloc ut ur biblioteket: resten av läsningen rapporterar med
// ErrorCode, och en anropare som fångar felkoder men inte undantag hade annars
// fått processen nedlagd.
//
// Anroparen har redan prövat antalet mot det filen kan innehålla; det som
// återstår här är ett antal som är rimligt för filen men för stort för
// maskinen.
ErrorCode allocate_records(std::vector<uint8_t>& out, uint64_t count,
                           uint16_t record_length) {
    if (record_length != 0 && count > out.max_size() / record_length)
        return ErrorCode::CorruptChunk;
    try {
        out.resize(static_cast<size_t>(count) * record_length);
    } catch (const std::bad_alloc&) {
        out.clear();
        out.shrink_to_fit();
        return ErrorCode::FileOpenFailed;
    }
    return ErrorCode::Ok;
}

} // namespace

ErrorCode LazReader::layout_from_vlr(const LazVlrData& laz) {
    bool has_point14 = false;
    Layout l{};
    for (const auto& item : laz.items) {
        // Version 3 och 4 kodar itemen likadant utom vid kanalbyte, och den
        // skillnaden bärs som en parameter till avkodarna. Någon annan version
        // har formatet inte, och att avkoda den som 3 eller 4 hade gett fel
        // värden utan felkod.
        const uint16_t v = layered_item_version(item.version);
        switch (item.type) {
            case LazItemType::Point14:
                has_point14 = true; l.point14_size = item.size; l.point14_version = v; break;
            case LazItemType::RGB14:
                l.has_rgb = true; l.rgb_size = item.size; l.rgb_version = v; break;
            case LazItemType::RGBNIR14:
                l.has_nir = true; l.has_rgb = true; l.rgb_size = item.size; l.rgb_version = v; break;
            case LazItemType::Byte14:
                l.has_byte = true; l.byte_size = item.size; l.byte_version = v; break;
            default:
                // Ett item vi inte avkodar har ändå sina lagerlängder i chunkens
                // huvud och sina byte i posten, så allt som kommer efter det
                // hamnar ur fas: filen hade lästs UTAN FEL men till skräp. Det
                // gäller i praktiken Wavepacket14, alltså punktformat 9 och 10.
                return ErrorCode::LazNotSupported;
        }
        if (v == 0)
            return ErrorCode::LazNotSupported;
    }
    if (!has_point14)
        return ErrorCode::LazNotSupported;

    // Objektstorlekarna kommer ur LAZ-VLR:n, alltså ur filen, men avkodarna
    // skriver fasta antal byte: Point14 alltid 30, RGB alltid 6, RGBNIR 8, och
    // Byte14 en per extra byte. Utan den här kontrollen kan en trasig VLR få en
    // avkodad post att spilla ur sin plats trots att kapacitetskontrollen på
    // punktantalet gick igenom.
    if (l.point14_size != 30)
        return ErrorCode::CorruptVlr;
    if (l.has_rgb && l.rgb_size != (l.has_nir ? 8 : 6))
        return ErrorCode::CorruptVlr;
    // Ett Byte14-item utan byte har inga lager, och ett lagerhuvud på noll
    // längder hade gjort chunken tvetydig.
    if (l.has_byte && l.byte_size == 0)
        return ErrorCode::CorruptVlr;

    const uint32_t item_total = uint32_t(l.point14_size) +
                                (l.has_rgb ? l.rgb_size : 0) +
                                (l.has_byte ? l.byte_size : 0);
    if (item_total > record_length_)
        return ErrorCode::CorruptVlr;

    l.valid = true;
    layout_ = l;
    return ErrorCode::Ok;
}

ErrorCode LazReader::init_layout(const ParsedHeader& header,
                                 const std::vector<Vlr>& vlrs) {
    LazVlrData laz{};
    ErrorCode ec = parse_laz_vlr(vlrs, laz);
    if (ec != ErrorCode::Ok)
        return ec;
    return init_layout(header, laz);
}

ErrorCode LazReader::init_layout(const ParsedHeader& header, const LazVlrData& laz) {
    format_ = header.point_format_id;
    record_length_ = header.point_record_length;
    point_count_ = header.point_count;
    class_offset_ = (format_ <= 5) ? 15 : 16;
    return layout_from_vlr(laz);
}

ErrorCode LazReader::decompress_chunk(const uint8_t* data, size_t len,
                                      uint32_t expected_points,
                                      uint8_t* out, size_t out_capacity,
                                      uint32_t* out_points) const {
    if (!layout_.valid)
        return ErrorCode::LazNotSupported;
    if (!data || !out)
        return ErrorCode::CorruptChunk;

    // Seed-post + uint32 punktantal måste rymmas
    if (len < static_cast<size_t>(record_length_) + 4)
        return ErrorCode::ReadPastEnd;

    const uint8_t* ptr = data;
    const uint8_t* seed = ptr;
    ptr += record_length_;

    uint32_t pts_in_chunk;
    std::memcpy(&pts_in_chunk, ptr, 4);
    ptr += 4;

    if (pts_in_chunk == 0)
        return ErrorCode::CorruptChunk;
    if (expected_points != 0 && pts_in_chunk != expected_points)
        return ErrorCode::CorruptChunk;

    // Punktantalet kommer ur filen. Utan den här kontrollen kan en chunk som
    // påstår fler punkter än bufferten rymmer skriva utanför den.
    const uint64_t needed = static_cast<uint64_t>(pts_in_chunk) * record_length_;
    if (needed > out_capacity)
        return ErrorCode::CorruptChunk;

    if (out_points)
        *out_points = pts_in_chunk;

    // Dela seed-posten i sina delar
    uint16_t seed_off = 0;
    const uint8_t* seed_point14 = seed + seed_off;
    seed_off += layout_.point14_size;

    const uint8_t* seed_rgb14 = layout_.has_rgb ? (seed + seed_off) : nullptr;
    if (layout_.has_rgb) seed_off += layout_.rgb_size;

    const uint8_t* seed_byte14 = layout_.has_byte ? (seed + seed_off) : nullptr;

    // RGBNIR14 är ett item med två lager: RGB-delen (sex byte) avkodas som
    // RGB14, NIR-delen (två byte) av Nir14Decoder. RGB:s längd och data ligger
    // före NIR:s, och båda före Byte14:s.
    const bool has_nir = layout_.has_nir;

    // Lagerhuvudena måste rymmas innan vi läser dem. Avkodarnas read_chunk_sizes
    // tar ingen slutpekare — de litar på att anroparen har kontrollerat.
    const uint64_t hdr_bytes = Point14Decoder::kChunkSizeHeaderBytes +
                               (layout_.has_rgb ? RGB14Decoder::kChunkSizeHeaderBytes : 0) +
                               (has_nir ? Nir14Decoder::kChunkSizeHeaderBytes : 0) +
                               (layout_.has_byte ? byte14_size_header_bytes(layout_.byte_size) : 0);
    const uint64_t consumed = uint64_t(record_length_) + 4 + hdr_bytes;
    if (len < consumed)
        return ErrorCode::ReadPastEnd;

    Point14Decoder p14;
    p14.read_chunk_sizes(ptr);

    RGB14Decoder rgb_dec;
    if (layout_.has_rgb)
        rgb_dec.read_chunk_sizes(ptr);

    Nir14Decoder nir_dec;
    if (has_nir)
        nir_dec.read_chunk_sizes(ptr);

    Byte14Decoder byte_dec;
    if (layout_.has_byte)
        byte_dec.read_chunk_sizes(ptr, layout_.byte_size);

    // Lagerlängderna kommer också ur chunken. init_chunk kopierar blint så många
    // byte som de påstår — de måste rymmas i det som är kvar av indata.
    const uint64_t payload = p14.declared_layer_bytes() +
                             (layout_.has_rgb ? rgb_dec.declared_layer_bytes() : 0) +
                             (has_nir ? nir_dec.declared_layer_bytes() : 0) +
                             (layout_.has_byte ? byte_dec.declared_layer_bytes() : 0);
    if (payload > len - consumed)
        return ErrorCode::CorruptChunk;

    uint32_t context = (seed_point14[15] >> 4) & 0x03;

    p14.init_chunk(ptr, seed_point14);
    if (layout_.has_rgb)
        rgb_dec.init_chunk(ptr, seed_rgb14, context, layout_.rgb_version);
    if (has_nir)
        nir_dec.init_chunk(ptr, seed_rgb14 + 6, context, layout_.rgb_version);
    if (layout_.has_byte)
        byte_dec.init_chunk(ptr, seed_byte14, context, layout_.byte_version);

    for (uint32_t pi = 0; pi < pts_in_chunk; ++pi) {
        uint8_t* dst = out + static_cast<size_t>(pi) * record_length_;
        if (pi == 0) {
            std::memcpy(dst, seed, record_length_);
            continue;
        }
        uint16_t off = 0;
        const uint32_t prev_channel = context;
        p14.decompress(context, dst + off);
        off += layout_.point14_size;
        // De övriga itemen får inte kanalen rakt av i version 3 — se
        // item_context(). Point14:s version avgör, för det är den som lämnar
        // över kontexten.
        const uint32_t ictx = item_context(prev_channel, context, layout_.point14_version);
        if (layout_.has_rgb) {
            rgb_dec.decompress(ictx, dst + off);
            if (has_nir)
                nir_dec.decompress(ictx, dst + off + 6);
            off += layout_.rgb_size;
        }
        if (layout_.has_byte)
            byte_dec.decompress(ictx, dst + off);
    }

    return ErrorCode::Ok;
}

ErrorCode LazReader::init(const ParsedHeader& header, const uint8_t* file_buffer,
                          size_t file_size, const std::vector<Vlr>& vlrs) {
    format_ = header.point_format_id;
    record_length_ = header.point_record_length;
    point_count_ = header.point_count;
    class_offset_ = (format_ <= 5) ? 15 : 16;

    // Parse LAZ VLR
    LazVlrData laz{};
    ErrorCode ec = parse_laz_vlr(vlrs, laz);
    if (ec != ErrorCode::Ok)
        return ec;

    if (laz.compressor == LazCompressor::None) {
        // Uncompressed LAZ file — just copy point data directly. Punktdatan
        // måste rymmas i filen; prövat med division, eftersom produkten av ett
        // orimligt antal och postlängden kan spilla över uint64.
        const uint64_t offset = header.offset_to_point_data;
        if (offset > file_size ||
            (record_length_ != 0 && point_count_ > (file_size - offset) / record_length_))
            return ErrorCode::ReadPastEnd;

        ec = allocate_records(decompressed_, point_count_, record_length_);
        if (ec != ErrorCode::Ok)
            return ec;
        if (!decompressed_.empty())
            std::memcpy(decompressed_.data(), file_buffer + offset, decompressed_.size());
        return ErrorCode::Ok;
    }

    // Parse chunk table (for chunked compression)
    ec = parse_chunk_table(file_buffer, file_size,
                           header.offset_to_point_data, laz);
    if (ec != ErrorCode::Ok)
        return ec;

    // Decompress all chunks
    if (laz.compressor == LazCompressor::LayerChunked) {
        ec = decompress_all_layered(file_buffer, file_size,
                                     header.offset_to_point_data, laz);
    } else {
        ec = decompress_all(file_buffer, file_size,
                            header.offset_to_point_data, laz);
    }
    return ec;
}

ErrorCode LazReader::parse_chunk_table(const uint8_t* file_buffer, size_t file_size,
                                       uint64_t offset_to_point_data,
                                       const LazVlrData& laz) {
    if (laz.compressor == LazCompressor::Pointwise) {
        // Single chunk, no chunk table
        chunk_offsets_.clear();
        chunk_offsets_.push_back(offset_to_point_data);
        return ErrorCode::Ok;
    }

    // Chunked: first 8 bytes at point data offset = chunk table start position
    if (offset_to_point_data + 8 > file_size)
        return ErrorCode::ReadPastEnd;

    int64_t ct_start;
    std::memcpy(&ct_start, file_buffer + offset_to_point_data, 8);

    // If -1, actual position is at end of file
    if (ct_start == -1) {
        if (file_size < 8)
            return ErrorCode::CorruptVlr;
        std::memcpy(&ct_start, file_buffer + file_size - 8, 8);
    }

    if (ct_start < 0 || static_cast<uint64_t>(ct_start) + 8 > file_size)
        return ErrorCode::CorruptVlr;

    const uint8_t* ct = file_buffer + ct_start;
    uint32_t version, num_chunks;
    std::memcpy(&version, ct, 4);
    std::memcpy(&num_chunks, ct + 4, 4);

    if (version != 0)
        return ErrorCode::CorruptVlr;

    if (num_chunks == 0) {
        chunk_offsets_.clear();
        return ErrorCode::Ok;
    }

    // Decompress chunk sizes using IC 32-bit, 2 instances
    ArithmeticDecoder dec;
    dec.init(ct + 8, file_size - static_cast<size_t>(ct_start) - 8);

    IntegerCompressor ic;
    ic.init(dec, 32, 2);

    bool adaptive = (laz.chunk_size == 0xFFFFFFFFu);

    // The chunk table is read in two passes:
    //   Pass 1: decompress individual chunk byte sizes
    //   Pass 2: accumulate into cumulative offsets

    uint64_t data_start = offset_to_point_data + 8;

    // Pass 1: decompress individual chunk sizes
    //
    // Storleken räknas i size_t: num_chunks kommer ur filen, och `num_chunks + 1`
    // i uint32 wrappar till noll vid UINT32_MAX — varefter varje indexering går
    // utanför vektorn.
    // Taket är ett allokeringstak: antalet kommer ur filen och styr en resize
    // innan något lästs. 16 miljoner chunkar är 800 miljarder punkter med
    // standardstorleken — långt bortom vad som kan finnas i en giltig fil.
    constexpr uint32_t kMaxChunks = 16u * 1024u * 1024u;
    if (num_chunks > kMaxChunks)
        return ErrorCode::CorruptVlr;
    std::vector<uint32_t> chunk_bytes(static_cast<size_t>(num_chunks) + 1, 0);
    std::vector<uint32_t> chunk_totals;
    if (adaptive)
        chunk_totals.resize(static_cast<size_t>(num_chunks) + 1, 0);

    for (uint32_t i = 1; i <= num_chunks; ++i) {
        if (adaptive) {
            int32_t pred_t = (i > 1) ? static_cast<int32_t>(chunk_totals[i - 1]) : 0;
            chunk_totals[i] = static_cast<uint32_t>(ic.decompress(pred_t, 0));
        }
        int32_t pred_s = (i > 1) ? static_cast<int32_t>(chunk_bytes[i - 1]) : 0;
        chunk_bytes[i] = static_cast<uint32_t>(ic.decompress(pred_s, 1));
    }

    // Pass 2: kumulera till absoluta positioner.
    //
    // De ENSKILDA längderna är uint32 — det är formatet — men SUMMAN är det
    // inte. Ackumuleringen gjordes tidigare i uint32 och wrappade när den
    // komprimerade punktdatan passerade 4 GiB, vilket gav chunk-positioner
    // långt fram i filen som pekade i början. Det märktes inte förrän vi fick
    // en egen skrivare som kan producera sådana filer.
    chunk_offsets_.resize(num_chunks);
    uint64_t running = 0;
    for (uint32_t i = 0; i < num_chunks; ++i) {
        chunk_offsets_[i] = data_start + running;
        running += chunk_bytes[i + 1];
        // Punktdatan slutar där chunk-tabellen börjar, inte där filen gör.
        // Med file_size som gräns kan korrupta längder löpa in i tabellen och
        // ändå godtas.
        if (data_start + running > static_cast<uint64_t>(ct_start))
            return ErrorCode::CorruptVlr;
    }

    return ErrorCode::Ok;
}

ErrorCode LazReader::decompress_all(const uint8_t* file_buffer, size_t file_size,
                                    uint64_t offset_to_point_data,
                                    const LazVlrData& laz) {
    if (point_count_ == 0) {
        decompressed_.clear();
        return ErrorCode::Ok;
    }

    // Determine which item decoders are needed
    bool has_gps = false, has_rgb = false, has_byte = false;
    uint16_t byte_size = 0;
    uint16_t point10_size = 0;
    uint16_t gps_size = 0;
    uint16_t rgb_size = 0;

    // Itemversion 1 och 2 är två olika kodningar, och versionen gäller varje
    // item för sig. Någon annan version har formatet inte för de här itemen.
    bool has_point10 = false;
    bool p10_v1 = false, gps_v1 = false, rgb_v1 = false, byte_v1 = false;
    for (const auto& item : laz.items) {
        if (item.version != 1 && item.version != 2)
            return ErrorCode::LazNotSupported;
        const bool v1 = item.version == 1;
        switch (item.type) {
            case LazItemType::Point10:
                has_point10 = true; point10_size = item.size; p10_v1 = v1; break;
            case LazItemType::GPSTime11:
                has_gps = true; gps_size = item.size; gps_v1 = v1; break;
            case LazItemType::RGB12:
                has_rgb = true; rgb_size = item.size; rgb_v1 = v1; break;
            case LazItemType::Byte:
                has_byte = true; byte_size = item.size; byte_v1 = v1; break;
            default:
                // Ett OKÄNT item fick tidigare bara passera. Items delar EN
                // aritmetisk ström och ligger efter varandra i posten, så ett
                // item vi inte avkodar flyttar allt som kommer efter det —
                // resultatet blir en fil som läses UTAN FEL men till skräp.
                // Det gäller i praktiken Wavepacket13, alltså punktformat 4
                // och 5, som vi varken kan läsa eller skriva.
                return ErrorCode::LazNotSupported;
        }
    }

    // Samma kontroller som layout_from_vlr gör för det lagerindelade formatet.
    // Storlekarna kommer ur filen men avkodarna skriver fasta antal byte, så en
    // trasig VLR kan annars få en avkodad post att spilla ur sin plats.
    if (!has_point10 || point10_size != 20)
        return ErrorCode::LazNotSupported;
    if (has_gps && gps_size != 8)
        return ErrorCode::CorruptVlr;
    if (has_rgb && rgb_size != 6)
        return ErrorCode::CorruptVlr;

    const uint32_t item_total = uint32_t(point10_size)
                              + (has_gps ? gps_size : 0)
                              + (has_rgb ? rgb_size : 0)
                              + (has_byte ? byte_size : 0);
    if (item_total > record_length_)
        return ErrorCode::CorruptVlr;

    uint32_t chunk_size = laz.chunk_size;
    uint32_t num_chunks = static_cast<uint32_t>(chunk_offsets_.size());

    // Punktantalet kommer ur filhuvudet, men chunkarna rymmer högst
    // `chunk_size` punkter var, och en ensam punktvis ström högst ett uint32.
    // Fler än så slutar i CorruptChunk efter avkodningen ändå — prövat här
    // innan bufferten för dem allokeras.
    const uint64_t capacity = (laz.compressor == LazCompressor::Pointwise)
                            ? uint64_t(0xFFFFFFFFu)
                            : uint64_t(num_chunks) * chunk_size;
    if (point_count_ > capacity)
        return ErrorCode::CorruptChunk;
    ErrorCode ec = allocate_records(decompressed_, point_count_, record_length_);
    if (ec != ErrorCode::Ok)
        return ec;
    uint64_t points_remaining = point_count_;
    uint64_t out_offset = 0;

    // Version 1-avkodarna skapas en gång och sätts upp på nytt per chunk med
    // init(). De ligger på heapen: Point10:s modeller är ett par tiotal kB, och
    // stacken är liten på en del plattformar.
    std::unique_ptr<Point10V1Decoder>   p10_1  = p10_v1  ? std::make_unique<Point10V1Decoder>()   : nullptr;
    std::unique_ptr<GPSTime11V1Decoder> gps_1  = (has_gps && gps_v1)   ? std::make_unique<GPSTime11V1Decoder>() : nullptr;
    std::unique_ptr<RGB12V1Decoder>     rgb_1  = (has_rgb && rgb_v1)   ? std::make_unique<RGB12V1Decoder>()     : nullptr;
    std::unique_ptr<ByteV1Decoder>      byte_1 = (has_byte && byte_v1) ? std::make_unique<ByteV1Decoder>()      : nullptr;

    for (uint32_t ci = 0; ci < num_chunks; ++ci) {
        uint32_t pts_in_chunk;
        if (laz.compressor == LazCompressor::Pointwise) {
            pts_in_chunk = static_cast<uint32_t>(point_count_);
        } else {
            pts_in_chunk = chunk_size;
            if (pts_in_chunk > points_remaining)
                pts_in_chunk = static_cast<uint32_t>(points_remaining);
        }

        if (pts_in_chunk == 0)
            break;

        uint64_t chunk_pos = chunk_offsets_[ci];
        if (chunk_pos >= file_size)
            return ErrorCode::ReadPastEnd;

        const uint8_t* ptr = file_buffer + chunk_pos;
        size_t remaining = file_size - static_cast<size_t>(chunk_pos);

        // Read uncompressed seed record (first point per chunk)
        uint16_t seed_size = record_length_;
        if (remaining < seed_size)
            return ErrorCode::ReadPastEnd;

        // Split seed into item parts
        const uint8_t* seed_ptr = ptr;
        uint16_t seed_offset = 0;

        // Offsets into the uncompressed seed
        const uint8_t* seed_point10 = seed_ptr + seed_offset;
        seed_offset += point10_size;

        const uint8_t* seed_gps = has_gps ? (seed_ptr + seed_offset) : nullptr;
        if (has_gps) seed_offset += gps_size;

        const uint8_t* seed_rgb = has_rgb ? (seed_ptr + seed_offset) : nullptr;
        if (has_rgb) seed_offset += rgb_size;

        const uint8_t* seed_byte = has_byte ? (seed_ptr + seed_offset) : nullptr;
        if (has_byte) seed_offset += byte_size;

        ptr += seed_size;
        remaining -= seed_size;

        // Initialize arithmetic decoder and item decoders
        ArithmeticDecoder dec;
        dec.init(ptr, remaining);

        Point10Decoder p10;
        if (p10_1) p10_1->init(dec); else p10.init(dec);

        GPSTime11Decoder gps_dec;
        if (gps_1) gps_1->init(dec); else if (has_gps) gps_dec.init(dec);

        RGB12Decoder rgb_dec;
        if (rgb_1) rgb_1->init(dec); else if (has_rgb) rgb_dec.init(dec);

        ByteDecoder byte_dec;
        if (byte_1) byte_1->init(dec, byte_size); else if (has_byte) byte_dec.init(dec, byte_size);

        // Decompress each point in chunk. Första punkten är seed-posten, som
        // varje avkodare lämnar ut oförändrad och börjar räkna från.
        for (uint32_t pi = 0; pi < pts_in_chunk; ++pi) {
            uint8_t* out = decompressed_.data() + out_offset;
            uint16_t off = 0;
            const bool first = pi == 0;

            if (p10_1) p10_1->decompress(first ? seed_point10 : nullptr, out + off);
            else       p10.decompress(first ? seed_point10 : nullptr, out + off);
            off += point10_size;

            if (has_gps) {
                if (gps_1) gps_1->decompress(first ? seed_gps : nullptr, out + off);
                else       gps_dec.decompress(first ? seed_gps : nullptr, out + off);
                off += gps_size;
            }

            if (has_rgb) {
                if (rgb_1) rgb_1->decompress(first ? seed_rgb : nullptr, out + off);
                else       rgb_dec.decompress(first ? seed_rgb : nullptr, out + off);
                off += rgb_size;
            }

            if (has_byte) {
                if (byte_1) byte_1->decompress(first ? seed_byte : nullptr, out + off);
                else        byte_dec.decompress(first ? seed_byte : nullptr, out + off);
                off += byte_size;
            }

            out_offset += record_length_;
        }

        points_remaining -= pts_in_chunk;
    }

    // Utan den här kan en chunk-tabell med FÖR FÅ chunkar ge Ok med rätt prefix
    // och en nollfylld svans — alltså en fil som läses utan fel men saknar
    // punkter. Den lagerindelade vägen har haft kontrollen sedan den skrevs;
    // den här hade den inte.
    if (points_remaining != 0 || out_offset != decompressed_.size())
        return ErrorCode::CorruptChunk;

    return ErrorCode::Ok;
}

ErrorCode LazReader::decompress_all_layered(const uint8_t* file_buffer, size_t file_size,
                                             uint64_t offset_to_point_data,
                                             const LazVlrData& laz) {
    (void)offset_to_point_data;

    if (point_count_ == 0) {
        decompressed_.clear();
        return ErrorCode::Ok;
    }

    ErrorCode ec = layout_from_vlr(laz);
    if (ec != ErrorCode::Ok)
        return ec;

    const uint32_t num_chunks = static_cast<uint32_t>(chunk_offsets_.size());

    // Varje chunk bär sitt punktantal direkt efter seed-posten, och summan
    // måste vara filhuvudets antal — annars slutar avkodningen i CorruptChunk
    // ändå. Prövat här, innan bufferten allokeras, så att ett orimligt antal i
    // filhuvudet inte blir en allokering.
    uint64_t declared = 0;
    for (uint32_t ci = 0; ci < num_chunks; ++ci) {
        const uint64_t chunk_pos = chunk_offsets_[ci];
        if (chunk_pos >= file_size || file_size - chunk_pos < uint64_t(record_length_) + 4)
            return ErrorCode::ReadPastEnd;
        uint32_t pts_in_chunk;
        std::memcpy(&pts_in_chunk, file_buffer + chunk_pos + record_length_, 4);
        declared += pts_in_chunk;
    }
    if (declared != point_count_)
        return ErrorCode::CorruptChunk;

    ec = allocate_records(decompressed_, point_count_, record_length_);
    if (ec != ErrorCode::Ok)
        return ec;

    uint64_t out_offset = 0;

    for (uint32_t ci = 0; ci < num_chunks; ++ci) {
        const uint64_t chunk_pos = chunk_offsets_[ci];
        if (chunk_pos >= file_size)
            return ErrorCode::ReadPastEnd;

        // Chunkens längd: fram till nästa chunk, eller filslut för den sista.
        const uint64_t chunk_end = (ci + 1 < num_chunks) ? chunk_offsets_[ci + 1]
                                                         : file_size;
        if (chunk_end <= chunk_pos || chunk_end > file_size)
            return ErrorCode::ReadPastEnd;

        uint32_t written = 0;
        ec = decompress_chunk(file_buffer + chunk_pos,
                              static_cast<size_t>(chunk_end - chunk_pos),
                              /*expected_points=*/0,
                              decompressed_.data() + out_offset,
                              decompressed_.size() - out_offset,
                              &written);
        if (ec != ErrorCode::Ok)
            return ec;

        out_offset += static_cast<uint64_t>(written) * record_length_;
    }

    // För få chunkar, eller chunkar med för få punkter, skulle annars ge Ok med
    // en nollfylld svans i stället för ett fel.
    if (out_offset != decompressed_.size())
        return ErrorCode::CorruptChunk;

    return ErrorCode::Ok;
}

} // namespace HLas::detail

#endif // HLAS_HAVE_LAZ
