/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraJpeg.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::nv_tegra {

namespace {

namespace M = nvjpg_method;
namespace F = nvjpg_field;
namespace P = nvjpg_layout::nvjpg_drv_pic_param_s;
namespace S = nvjpg_layout::nvjpg_dec_status;

// The tables of ITU T.81 Annex K.3 as the body of a DHT segment (Tc/Th, the 16 counts, the symbols): what a file without its own DHT uses.
constexpr uint8_t kStandardTables[] = {
    0x00, 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
    0x01, 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
    0x10, 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d,
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08,
    0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6,
    0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
    0x11, 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77,
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
    0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
    0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4,
    0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
    0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
};

// A table as a DHT defines it (up to 256 symbols); what reaches the engine is checked at the scan.
struct DefinedTable {
  bool defined = false;
  uint8_t counts[16] = {};
  uint8_t symbols[256] = {};
  uint32_t symbol_count = 0;
};

struct Tables {
  DefinedTable dc[4], ac[4];
  uint8_t quant[4][64] = {};
  bool quant_defined[4] = {};
  bool quant_wide[4] = {};    // 16-bit quantisers (Pq = 1)
};

enum class Step : uint8_t { Ok, Cpu, Invalid };

[[nodiscard]] Step parse_dht(ConstByteView body, Tables& tables) {
  ByteReader r(body);
  while (!r.at_end()) {
    const uint8_t tcth = r.u8();
    DefinedTable table;
    uint32_t total = 0;
    for (uint8_t& count : table.counts) {
      count = r.u8();
      total += count;
    }
    if (!r.ok() || (tcth >> 4) > 1 || (tcth & 0xf) > 3 || total > 256) [[unlikely]] return Step::Invalid;
    // The codes must fit their lengths (T.81 C.2: at most 2^L codes of the lengths up to L).
    uint32_t code = 0;
    for (uint32_t length = 1; length <= 16; ++length) {
      code += table.counts[length - 1];
      if (code > (1u << length)) [[unlikely]] return Step::Invalid;
      code <<= 1;
    }
    const ConstByteView symbols = r.take(total);
    if (!r.ok() || !ByteView(table.symbols, sizeof(table.symbols)).first(total).copy_from(symbols)) [[unlikely]] return Step::Invalid;
    table.symbol_count = total;
    table.defined = true;
    ((tcth >> 4) == 0 ? tables.dc : tables.ac)[tcth & 0xf] = table;
  }
  return Step::Ok;
}

[[nodiscard]] Step parse_dqt(ConstByteView body, Tables& tables) {
  ByteReader r(body);
  while (!r.at_end()) {
    const uint8_t pqtq = r.u8();
    const uint32_t precision = pqtq >> 4, slot = pqtq & 0xf;
    if (!r.ok() || precision > 1 || slot > 3) [[unlikely]] return Step::Invalid;
    for (uint8_t& q : tables.quant[slot]) {
      const uint32_t value = precision == 0 ? r.u8() : r.be16();
      q = static_cast<uint8_t>(value);   // (a 16-bit table never reaches the engine)
    }
    if (!r.ok()) [[unlikely]] return Step::Invalid;
    tables.quant_defined[slot] = true;
    tables.quant_wide[slot] = precision == 1;
  }
  return Step::Ok;
}

struct Frame {
  bool seen = false;
  uint32_t width = 0, height = 0, count = 0;
  uint8_t id[3] = {}, h[3] = {}, v[3] = {}, tq[3] = {};
};

[[nodiscard]] Step parse_sof(uint8_t marker, ConstByteView body, Frame& frame) {
  if (frame.seen) [[unlikely]] return Step::Invalid;   // (one frame per file outside the hierarchical mode, which is refused below)
  ByteReader r(body);
  const uint32_t precision = r.u8();
  frame.height = r.be16();
  frame.width = r.be16();
  const uint32_t count = r.u8();
  if (!r.ok() || count == 0 || frame.width == 0 || body.size() != 6 + 3ull * count) [[unlikely]] return Step::Invalid;
  frame.seen = true;
  // Sequential Huffman (SOF0 baseline, SOF1 extended) with 8-bit samples only; the progressive, lossless, hierarchical and arithmetic modes go to
  // the CPU (or are refused by it).
  if ((marker != 0xc0 && marker != 0xc1) || precision != 8 || (count != 1 && count != 3)) return Step::Cpu;
  if (frame.height == 0) return Step::Cpu;   // the height comes with a DNL marker after the first line of MCUs
  if (frame.width > kNvjpgMaxDimension || frame.height > kNvjpgMaxDimension) return Step::Cpu;
  frame.count = count;
  for (uint32_t i = 0; i < count; ++i) {
    frame.id[i] = r.u8();
    const uint8_t hv = r.u8();
    frame.h[i] = hv >> 4;
    frame.v[i] = hv & 0xf;
    frame.tq[i] = r.u8();
    if (frame.h[i] < 1 || frame.h[i] > 4 || frame.v[i] < 1 || frame.v[i] > 4 || frame.tq[i] > 3) [[unlikely]] return Step::Invalid;
    for (uint32_t j = 0; j < i; ++j) {
      if (frame.id[j] == frame.id[i]) [[unlikely]] return Step::Invalid;
    }
  }
  return r.ok() ? Step::Ok : Step::Invalid;
}

// The sampling of a three-component frame: chroma 1x1, luma one of the four layouts.
Optional<NvTegraJpegSampling> sampling_of(const Frame& frame) {
  if (frame.count == 1) return NvTegraJpegSampling::Grey;
  if (frame.h[1] != 1 || frame.v[1] != 1 || frame.h[2] != 1 || frame.v[2] != 1) return {};
  const uint32_t key = uint32_t{frame.h[0]} << 4 | frame.v[0];
  switch (key) {
    case 0x11: return NvTegraJpegSampling::Yuv444;
    case 0x21: return NvTegraJpegSampling::Yuv422H;
    case 0x12: return NvTegraJpegSampling::Yuv422V;
    case 0x22: return NvTegraJpegSampling::Yuv420;
    default: return {};
  }
}

// The table a component's scan selects, as the engine takes it (DC: at most 12 symbols, each a category 0-11; AC: at most 162 symbols).
[[nodiscard]] Step take_table(const DefinedTable& defined, bool ac, NvTegraJpegHuffman* out) {
  if (!defined.defined) [[unlikely]] return Step::Invalid;
  const uint32_t limit = ac ? kNvjpgAcSymbols : kNvjpgDcSymbols;
  if (defined.symbol_count > limit) return Step::Cpu;
  for (uint32_t i = 0; i < defined.symbol_count; ++i) {
    if (!ac && defined.symbols[i] > 11) return Step::Cpu;
    out->symbols[i] = defined.symbols[i];
  }
  for (uint32_t i = 0; i < 16; ++i) out->counts[i] = defined.counts[i];
  out->symbol_count = defined.symbol_count;
  return Step::Ok;
}

[[nodiscard]] Step parse_sos(ConstByteView body, const Frame& frame, const Tables& tables, NvTegraJpegPicture* picture) {
  ByteReader r(body);
  const uint32_t count = r.u8();
  if (!r.ok() || count == 0 || count > 4 || body.size() != 4 + 2ull * count) [[unlikely]] return Step::Invalid;
  if (count != frame.count) return Step::Cpu;   // one component per scan: the components come in several scans
  uint32_t previous = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t id = r.u8();
    const uint8_t tables_byte = r.u8();
    uint32_t index = frame.count;
    for (uint32_t j = 0; j < frame.count; ++j) {
      if (frame.id[j] == id) index = j;
    }
    // The scan names the frame's components in frame order (T.81 B.2.3).
    if (index == frame.count || (i != 0 && index <= previous) || (tables_byte >> 4) > 3 || (tables_byte & 0xf) > 3) [[unlikely]] return Step::Invalid;
    previous = index;
    NvTegraJpegComponent& c = picture->components[index];
    c.id = id;
    c.h = frame.count == 1 ? 1 : frame.h[index];   // a scan of one component has one block per MCU (T.81 A.2.2)
    c.v = frame.count == 1 ? 1 : frame.v[index];
    c.quant = frame.tq[index];
    c.dc = tables_byte >> 4;
    c.ac = tables_byte & 0xf;
  }
  const uint32_t ss = r.u8(), se = r.u8(), ahal = r.u8();
  if (!r.ok() || ss != 0 || se != 63 || ahal != 0) [[unlikely]] return Step::Invalid;   // (fixed for the sequential modes)
  for (uint32_t i = 0; i < count; ++i) {
    const NvTegraJpegComponent& c = picture->components[i];
    if (!tables.quant_defined[c.quant]) [[unlikely]] return Step::Invalid;
    if (tables.quant_wide[c.quant]) return Step::Cpu;
    const Step dc = take_table(tables.dc[c.dc], false, &picture->dc[i]);
    if (dc != Step::Ok) return dc;
    const Step ac = take_table(tables.ac[c.ac], true, &picture->ac[i]);
    if (ac != Step::Ok) return ac;
  }
  return Step::Ok;
}

// The end of the entropy-coded data that starts at `start`: the next marker that is not a restart marker (stuffed zero bytes and fill bytes are
// part of the data). `marker` is that marker's code, 0 when the file ends first.
uint64_t scan_end(ConstByteView file, uint64_t start, uint8_t* marker) {
  *marker = 0;
  uint64_t i = start;
  const uint64_t size = file.size();
  while (i + 1 < size) {
    if (file[i] != 0xff) {
      ++i;
      continue;
    }
    const uint8_t next = file[i + 1];
    if (next == 0x00 || (next >= 0xd0 && next <= 0xd7)) {
      i += 2;
    } else if (next == 0xff) {
      ++i;   // a fill byte before a marker
    } else {
      *marker = next;
      return i;
    }
  }
  return size;
}

void put(ByteView out, const NvTegraVideoField& field, uint32_t value, bool* ok) { *ok &= video_put(out, field, value); }

// A field of element `index` of an array of structures.
constexpr NvTegraVideoField element(const NvTegraVideoField& array, uint32_t stride, uint32_t index, const NvTegraVideoField& member) {
  return NvTegraVideoField{array.offset + index * stride + member.offset, member.bytes, member.shift, member.width};
}

constexpr uint32_t round_up_256(uint32_t value) { return (value + 255u) & ~255u; }

}  // namespace

const char* nvjpg_sampling_name(NvTegraJpegSampling sampling) {
  switch (sampling) {
    case NvTegraJpegSampling::Grey: return "grey";
    case NvTegraJpegSampling::Yuv420: return "4:2:0";
    case NvTegraJpegSampling::Yuv422H: return "4:2:2";
    case NvTegraJpegSampling::Yuv422V: return "4:2:2 vertical";
    case NvTegraJpegSampling::Yuv444: return "4:4:4";
  }
  return "?";
}

NvTegraJpegVerdict nvjpg_parse(ConstByteView file, NvTegraJpegPicture* picture) {
  *picture = NvTegraJpegPicture();
  if (file.size() < 4 || file[0] != 0xff || file[1] != 0xd8) [[unlikely]] return NvTegraJpegVerdict::Invalid;
  Tables tables;
  if (parse_dht(ConstByteView(kStandardTables, sizeof(kStandardTables)), tables) != Step::Ok) [[unlikely]] return NvTegraJpegVerdict::Invalid;
  Frame frame;
  bool cpu = false;   // the engine is not given it, but the file is still followed so that a broken one is told apart
  uint32_t restart = 0;
  uint64_t at = 2;
  const uint64_t size = file.size();
  while (true) {
    // The next marker (fill bytes 0xff may come before it).
    if (at >= size || file[at] != 0xff) [[unlikely]] return NvTegraJpegVerdict::Invalid;
    while (at < size && file[at] == 0xff) ++at;
    if (at >= size) [[unlikely]] return NvTegraJpegVerdict::Invalid;
    const uint8_t marker = file[at++];
    if (marker == 0xd9 || marker == 0xd8 || marker == 0x00 || (marker >= 0xd0 && marker <= 0xd7)) [[unlikely]] {
      return NvTegraJpegVerdict::Invalid;   // an end, a second start, a restart or a stuffed byte before any scan
    }
    if (marker == 0x01) continue;   // TEM: no segment
    ConstByteView length_bytes;
    if (!file.try_subview(at, 2, &length_bytes)) [[unlikely]] return NvTegraJpegVerdict::Invalid;
    const uint32_t length = uint32_t{length_bytes[0]} << 8 | length_bytes[1];
    ConstByteView body;
    if (length < 2 || !file.try_subview(at + 2, length - 2, &body)) [[unlikely]] return NvTegraJpegVerdict::Invalid;
    at += length;
    Step step = Step::Ok;
    if (marker == 0xc4) {
      step = parse_dht(body, tables);
    } else if (marker == 0xdb) {
      step = parse_dqt(body, tables);
    } else if (marker == 0xdd) {
      if (body.size() != 2) [[unlikely]] return NvTegraJpegVerdict::Invalid;
      restart = uint32_t{body[0]} << 8 | body[1];
    } else if (marker == 0xcc) {
      cpu = true;   // DAC: arithmetic coding conditioning
    } else if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc8) {
      step = parse_sof(marker, body, frame);
    } else if (marker == 0xda) {
      if (!frame.seen) [[unlikely]] return NvTegraJpegVerdict::Invalid;
      if (cpu) return NvTegraJpegVerdict::Cpu;
      step = parse_sos(body, frame, tables, picture);
      if (step != Step::Ok) return step == Step::Cpu ? NvTegraJpegVerdict::Cpu : NvTegraJpegVerdict::Invalid;
      uint8_t next = 0;
      const uint64_t end = scan_end(file, at, &next);
      if (next != 0 && next != 0xd9) return NvTegraJpegVerdict::Cpu;   // another scan, tables between scans, or a DNL
      const Optional<NvTegraJpegSampling> sampling = sampling_of(frame);
      if (!sampling) return NvTegraJpegVerdict::Cpu;
      picture->width = frame.width;
      picture->height = frame.height;
      picture->component_count = frame.count;
      picture->sampling = *sampling;
      picture->max_h = frame.count == 1 ? 1 : frame.h[0];
      picture->max_v = frame.count == 1 ? 1 : frame.v[0];
      picture->mcu_width = (frame.width + 8 * picture->max_h - 1) / (8 * picture->max_h);
      picture->mcu_height = (frame.height + 8 * picture->max_v - 1) / (8 * picture->max_v);
      picture->restart_interval = restart;
      for (uint32_t t = 0; t < 4; ++t) {
        for (uint32_t i = 0; i < 64; ++i) picture->quant[t][i] = tables.quant[t][i];
      }
      picture->scan_offset = at;
      picture->scan_bytes = end - at;
      return NvTegraJpegVerdict::Engine;
    }
    // (APPn, COM, JPG, DHP, EXP and the reserved markers carry nothing the decoder needs)
    if (step == Step::Invalid) [[unlikely]] return NvTegraJpegVerdict::Invalid;
    cpu |= step == Step::Cpu;
  }
}

bool nvjpg_codes(const NvTegraJpegHuffman& table, NvTegraJpegCodes* codes) {
  uint32_t code = 0, index = 0;
  for (uint32_t length = 1; length <= 16; ++length) {
    codes->mincode[length - 1] = code;
    codes->valptr[length - 1] = index;
    code += table.counts[length - 1];
    index += table.counts[length - 1];
    if (code > (1u << length)) [[unlikely]] return false;
    code <<= 1;
  }
  return index == table.symbol_count;
}

Optional<NvTegraJpegSurface> nvjpg_surface(const NvTegraJpegPicture& picture) {
  if (picture.mcu_width == 0 || picture.mcu_height == 0 || picture.mcu_width > kNvjpgMaxDimension / 8 ||
      picture.mcu_height > kNvjpgMaxDimension / 8 || picture.max_h > 2 || picture.max_v > 2) [[unlikely]] {
    return {};
  }
  NvTegraJpegSurface s;
  s.luma_pitch = round_up_256(picture.mcu_width * 8 * picture.max_h);
  s.luma_rows = picture.mcu_height * 8 * picture.max_v;
  const uint64_t luma = uint64_t{s.luma_pitch} * s.luma_rows;
  s.chroma_u_offset = luma;
  s.chroma_v_offset = luma;
  s.bytes = luma;
  if (picture.component_count == 3) {
    s.chroma_pitch = round_up_256(picture.mcu_width * 8);
    s.chroma_rows = picture.mcu_height * 8;
    const uint64_t chroma = uint64_t{s.chroma_pitch} * s.chroma_rows;
    s.chroma_v_offset = luma + chroma;
    s.bytes = luma + 2 * chroma;
  }
  return s;
}

uint32_t nvjpg_control_params() { return 1u << F::kSetControlParamsGptimerOnShift; }

bool nvjpg_picture_setup(const NvTegraJpegPicture& picture, const NvTegraJpegSurface& surface, uint32_t bitstream_offset, ByteView out) {
  if (out.size() < P::kSize || picture.component_count == 0 || picture.component_count > 3) [[unlikely]] return false;
  out.first(P::kSize).fill(0);
  bool ok = true;
  namespace Info = nvjpg_layout::PDMA_PIC_INFO_s;
  namespace Packet = nvjpg_layout::PDMA_DEC_PACKET_INFO_s;
  namespace Size = nvjpg_layout::DEC_FRAME_SIZE_s;
  namespace Param = nvjpg_layout::DEC_FRAME_PARAM_s;
  namespace Block = nvjpg_layout::DEC_BLOCK_CTL_s;
  namespace Min = nvjpg_layout::DEC_HUFFMAN_MINCODE_s;
  namespace Sym = nvjpg_layout::DEC_HUFFMAN_SYMBOL_s;
  namespace Output = nvjpg_layout::DEC_OUTPUT_INFO_s;
  const uint32_t sampling = static_cast<uint32_t>(picture.sampling);
  const bool colour = picture.component_count == 3;

  // PDMA: the output picture. input_type 0 and PDMA_PIC_INFO1 0 (pitch linear) are the unit's reading: status file, "NVJPG decode details".
  put(out, element(P::pdma_pic_info, 0, 0, Info::input_type), 0, &ok);
  put(out, element(P::pdma_pic_info, 0, 0, Info::chroma_mode), sampling, &ok);
  put(out, element(P::pdma_pic_info, 0, 0, Info::width_in_8x8), picture.mcu_width * picture.max_h, &ok);
  put(out, element(P::pdma_pic_info, 0, 0, Info::height_in_8x8), picture.mcu_height * picture.max_v, &ok);
  put(out, element(P::pdma_pic_info, 0, 0, Info::power2_scale), 0, &ok);
  put(out, P::luma_stride, surface.luma_pitch, &ok);
  put(out, P::chroma_stride, surface.chroma_pitch, &ok);
  // The lines and blocks of one MCU: the luma rows minus 1 (16 rows do not fit 4 bits otherwise), the blocks as counts.
  put(out, element(P::pdma_dec_packet_info, 0, 0, Packet::luma_8x1_height), 8 * picture.max_v - 1, &ok);
  put(out, element(P::pdma_dec_packet_info, 0, 0, Packet::chroma_8x1_height), colour ? 7 : 0, &ok);
  put(out, element(P::pdma_dec_packet_info, 0, 0, Packet::luma_block_num), picture.max_h * picture.max_v, &ok);
  put(out, element(P::pdma_dec_packet_info, 0, 0, Packet::chroma_block_num), colour ? 2 : 0, &ok);

  // SDMA: the entropy-coded data inside the bitstream buffer.
  if (picture.scan_bytes > 0xffffffffull) [[unlikely]] return false;
  put(out, P::bitstream_offset, bitstream_offset, &ok);
  put(out, P::bitstream_size, static_cast<uint32_t>(picture.scan_bytes), &ok);

  // The decoder.
  put(out, element(P::dec_frame_size, 0, 0, Size::mcu_width), picture.mcu_width, &ok);
  put(out, element(P::dec_frame_size, 0, 0, Size::mcu_height), picture.mcu_height, &ok);
  put(out, element(P::dec_frame_param, 0, 0, Param::component), sampling, &ok);
  put(out, element(P::dec_frame_param, 0, 0, Param::restart_interval), picture.restart_interval, &ok);
  put(out, element(P::dec_frame_param, 0, 0, Param::stream_chroma_mode), sampling, &ok);
  put(out, element(P::dec_frame_param, 0, 0, Param::motion_jpeg_type), 0, &ok);    // type A
  put(out, element(P::dec_frame_param, 0, 0, Param::output_type), 0, &ok);         // YUV
  put(out, element(P::dec_frame_param, 0, 0, Param::power2_downscale), 0, &ok);
  put(out, element(P::dec_frame_param, 0, 0, Param::chroma_subsample), 0, &ok);
  for (uint32_t c = 0; c < picture.component_count; ++c) {
    const NvTegraJpegComponent& component = picture.components[c];
    // Component c's tables are in table slot c (DC and AC alike); its quantisers are the frame's Tq slot.
    put(out, element(P::dec_block_ctl, P::dec_block_ctl_kStride, c, Block::ac_idx), c, &ok);
    put(out, element(P::dec_block_ctl, P::dec_block_ctl_kStride, c, Block::dc_idx), c, &ok);
    put(out, element(P::dec_block_ctl, P::dec_block_ctl_kStride, c, Block::quant), component.quant, &ok);
    put(out, element(P::dec_block_ctl, P::dec_block_ctl_kStride, c, Block::hblock), component.h, &ok);
    put(out, element(P::dec_block_ctl, P::dec_block_ctl_kStride, c, Block::vblock), component.v, &ok);
    for (uint32_t ac = 0; ac < 2; ++ac) {
      const NvTegraJpegHuffman& table = ac ? picture.ac[c] : picture.dc[c];
      NvTegraJpegCodes codes;
      if (!nvjpg_codes(table, &codes)) [[unlikely]] return false;
      // dec_huff_mincode[2c + ac][L - 1]: the first code of length L and the index of its symbol in the table's part of dec_huff_symbol.
      for (uint32_t l = 0; l < 16; ++l) {
        const uint32_t index = (2 * c + ac) * P::dec_huff_mincode_kInner + l;
        put(out, element(P::dec_huff_mincode, P::dec_huff_mincode_kStride, index, Min::ac), ac, &ok);
        put(out, element(P::dec_huff_mincode, P::dec_huff_mincode_kStride, index, Min::comp), c, &ok);
        put(out, element(P::dec_huff_mincode, P::dec_huff_mincode_kStride, index, Min::off), l, &ok);
        put(out, element(P::dec_huff_mincode, P::dec_huff_mincode_kStride, index, Min::idx), codes.valptr[l], &ok);
        put(out, element(P::dec_huff_mincode, P::dec_huff_mincode_kStride, index, Min::val), codes.mincode[l], &ok);
      }
      // dec_huff_symbol[c]: the DC symbols at 0-11, the AC symbols at 12-173.
      const uint32_t base = c * P::dec_huff_symbol_kInner + (ac ? kNvjpgDcSymbols : 0);
      for (uint32_t i = 0; i < table.symbol_count; ++i) {
        const uint32_t index = base + i;
        put(out, element(P::dec_huff_symbol, P::dec_huff_symbol_kStride, index, Sym::ac), ac, &ok);
        put(out, element(P::dec_huff_symbol, P::dec_huff_symbol_kStride, index, Sym::comp), c, &ok);
        put(out, element(P::dec_huff_symbol, P::dec_huff_symbol_kStride, index, Sym::off), i, &ok);
        put(out, element(P::dec_huff_symbol, P::dec_huff_symbol_kStride, index, Sym::val), table.symbols[i], &ok);
      }
    }
  }
  put(out, element(P::dec_output_info, 0, 0, Output::luma_blocks_x), picture.max_h - 1, &ok);
  put(out, element(P::dec_output_info, 0, 0, Output::luma_blocks_y), picture.max_v - 1, &ok);
  put(out, element(P::dec_output_info, 0, 0, Output::chroma_blocks_x), 0, &ok);
  put(out, element(P::dec_output_info, 0, 0, Output::chroma_blocks_y), 0, &ok);
  put(out, element(P::dec_output_info, 0, 0, Output::luma_block_width), 8, &ok);
  put(out, element(P::dec_output_info, 0, 0, Output::luma_block_height), 8, &ok);
  put(out, element(P::dec_output_info, 0, 0, Output::chroma_block_width), colour ? 8 : 0, &ok);
  put(out, element(P::dec_output_info, 0, 0, Output::chroma_block_height), colour ? 8 : 0, &ok);
  put(out, element(P::dec_output_info, 0, 0, Output::alpha_val), 0xff, &ok);
  // dec_quant[i][t]: quantiser i (zig-zag order, as coded) of table slot t. (dec_yuv2rgb_param stays 0: the output is YUV.)
  for (uint32_t t = 0; t < 4; ++t) {
    for (uint32_t i = 0; i < 64; ++i) {
      put(out, NvTegraVideoField{P::dec_quant.offset + (i * P::dec_quant_kInner + t) * P::dec_quant_kStride, 1, 0, 0}, picture.quant[t][i], &ok);
    }
  }
  return ok;
}

Optional<NvTegraJpegStatus> nvjpg_read_status(ConstByteView status) {
  const Optional<uint32_t> bytes = video_get(status, S::bytes_offset), x = video_get(status, S::mcu_x), y = video_get(status, S::mcu_y),
                           cycles = video_get(status, S::cycle_count), error = video_get(status, S::error_status);
  if (!bytes || !x || !y || !cycles || !error) [[unlikely]] return {};
  NvTegraJpegStatus s;
  s.bytes_offset = *bytes;
  s.mcu_x = *x;
  s.mcu_y = *y;
  s.cycle_count = *cycles;
  s.error_status = *error;
  return s;
}

const char* nvjpg_error_name(uint32_t value) {
  for (const NvTegraJpegErrorName& e : kNvjpgErrors) {
    if (e.value == value) return e.name;
  }
  return nullptr;
}

// --- the decoder

NvTegraJpegDecoder::NvTegraJpegDecoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link, const DecoderConfig& config)
    : config_(config), session_(util::move(link)), cpu_(allocator), i420_(allocator), out_(allocator) {}

bool NvTegraJpegDecoder::prepare() {
  if (config_.codec != VideoCodec::Mjpeg) [[unlikely]] {
    error_ = NvTegraNvdecSession::Error::Closed;
    return false;
  }
  error_ = session_.open();
  if (error_ != NvTegraNvdecSession::Error::None) [[unlikely]] return false;
  prepared_ = true;
  return true;
}

bool NvTegraJpegDecoder::read_back(const NvTegraJpegPicture& picture, const NvTegraJpegSurface& surface, ConstByteView planes) {
  const uint32_t width = picture.width, height = picture.height;
  if (!i420_.allocate({width, height, PixelFormat::I420})) [[unlikely]] return false;
  const VideoFormat& f = i420_.format();
  const ByteView y_plane = i420_.plane(0), u_plane = i420_.plane(1), v_plane = i420_.plane(2);
  for (uint32_t y = 0; y < height; ++y) {
    ConstByteView from;
    ByteView to;
    if (!planes.try_subview(uint64_t{y} * surface.luma_pitch, width, &from) || !y_plane.try_subview(uint64_t{y} * f.plane_stride(0), width, &to)) [[unlikely]] {
      return false;
    }
    (void)to.copy_from(from);
  }
  const uint32_t cw = f.chroma_width(), ch = f.chroma_height();
  if (picture.sampling == NvTegraJpegSampling::Grey) {
    u_plane.fill(128);
    v_plane.fill(128);
    return true;
  }
  // The chroma samples that make one 4:2:0 sample: dx x dy of them.
  const uint32_t dx = picture.max_h == 1 ? 2 : 1, dy = picture.max_v == 1 ? 2 : 1;
  const uint64_t offsets[2] = {surface.chroma_u_offset, surface.chroma_v_offset};
  const ByteView targets[2] = {u_plane, v_plane};
  for (uint32_t p = 0; p < 2; ++p) {
    for (uint32_t y = 0; y < ch; ++y) {
      ConstByteView row0, row1;
      ByteView to;
      const uint64_t first = offsets[p] + uint64_t{y * dy} * surface.chroma_pitch;
      const uint64_t second = first + uint64_t{dy - 1} * surface.chroma_pitch;
      if (!planes.try_subview(first, uint64_t{cw} * dx, &row0) || !planes.try_subview(second, uint64_t{cw} * dx, &row1) ||
          !targets[p].try_subview(uint64_t{y} * f.plane_stride(p + 1), cw, &to)) [[unlikely]] {
        return false;
      }
      for (uint32_t x = 0; x < cw; ++x) {
        // With dx or dy 1 the same sample is read twice, so the four reads always weigh the distinct samples equally: their rounded mean.
        const uint32_t a = row0[x * dx], b = row0[x * dx + dx - 1], c = row1[x * dx], d = row1[x * dx + dx - 1];
        to[x] = static_cast<uint8_t>((a + b + c + d + 2) >> 2);
      }
    }
  }
  return true;
}

bool NvTegraJpegDecoder::decode_on_cpu(ConstByteView file) {
  if (!cpu_.decode(file)) return false;
  return i420_.allocate({cpu_.width(), cpu_.height(), PixelFormat::I420}) && cpu_.output(i420_);
}

NvTegraJpegDecoder::EngineResult NvTegraJpegDecoder::decode_on_engine(ConstByteView file, const NvTegraJpegPicture& picture) {
  NvTegraNvdecSession::Use use(session_);
  if (!use.ok()) [[unlikely]] return EngineResult::Failed;
  const Optional<NvTegraJpegSurface> surface = nvjpg_surface(picture);
  if (!surface || file.size() > 0xffffffffull || picture.scan_offset > 0xffffffffull) [[unlikely]] return EngineResult::Failed;
  if (session_.reserve(file.size(), 1) != NvTegraNvdecSession::Error::None) [[unlikely]] return EngineResult::Failed;
  if (!session_.slice_data().first(file.size()).copy_from(file)) [[unlikely]] return EngineResult::Failed;
  NvTegraBuffer* planes = session_.buffer(0, surface->bytes);
  if (planes == nullptr) [[unlikely]] return EngineResult::Failed;
  if (!nvjpg_picture_setup(picture, *surface, static_cast<uint32_t>(picture.scan_offset), session_.picture_setup())) [[unlikely]] {
    return EngineResult::Failed;
  }
  const uint64_t base = session_.address(*planes);
  const Optional<uint32_t> setup = nvdec_address(session_.address(*session_.setup_buffer()));
  const Optional<uint32_t> bitstream = nvdec_address(session_.address(*session_.slice_buffer()));
  const Optional<uint32_t> luma = nvdec_address(base), u = nvdec_address(base + surface->chroma_u_offset), v = nvdec_address(base + surface->chroma_v_offset);
  if (!setup || !bitstream || !luma || !u || !v) [[unlikely]] return EngineResult::Failed;
  NvTegraNvdecMethod methods[9] = {
      {M::kSetApplicationId, F::kSetApplicationIdIdNvjpgDecoder},
      {M::kSetControlParams, nvjpg_control_params()},
      {M::kSetInDrvPicSetup, *setup},
      {M::kSetBitstream, *bitstream},
      {M::kSetCurPic, *luma},
      {M::kSetPictureIndex, picture_index_++},
  };
  uint32_t count = 6;
  if (picture.component_count == 3) {
    methods[count++] = {M::kSetCurPicChromaU, *u};
    methods[count++] = {M::kSetCurPicChromaV, *v};
  }
  NvTegraBuffer* const written[1] = {planes};
  NvTegraNvdecStatus ignored;   // (the session reads NVDEC's status layout; NVJPG's is read below)
  if (session_.run(ArrayView<const NvTegraNvdecMethod>(methods, count), ArrayView<NvTegraBuffer* const>(written, 1), &ignored) !=
      NvTegraNvdecSession::Error::None) [[unlikely]] {
    return EngineResult::Failed;
  }
  const Optional<NvTegraJpegStatus> status = nvjpg_read_status(session_.status_buffer()->view());
  if (!status) [[unlikely]] return EngineResult::Failed;
  last_status_ = *status;
  if (!read_back(picture, *surface, static_cast<const NvTegraBuffer*>(planes)->view())) [[unlikely]] return EngineResult::Failed;
  return status->clean() ? EngineResult::Decoded : EngineResult::Damaged;
}

SubmitResult NvTegraJpegDecoder::submit(const VideoPacket& packet) {
  if (!prepared_ || !session_.is_open()) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (pending_) return SubmitResult::Full;
  NvTegraJpegPicture& picture = picture_;
  const NvTegraJpegVerdict verdict = nvjpg_parse(packet.data, &picture);
  bool done = false;
  if (verdict == NvTegraJpegVerdict::Engine) {
    switch (decode_on_engine(packet.data, picture)) {
      case EngineResult::Decoded:
        ++engine_stats_.pictures;
        done = true;
        break;
      case EngineResult::Damaged:
        ++engine_stats_.damaged;
        (void)decode_on_cpu(packet.data);   // the CPU's picture if it has one, else the engine's concealed one (already in i420_)
        done = true;
        break;
      case EngineResult::Failed: ++engine_stats_.failed; break;
    }
  }
  if (!done) {
    if (!decode_on_cpu(packet.data)) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    if (verdict != NvTegraJpegVerdict::Engine) ++engine_stats_.cpu_pictures;
  }
  const VideoFormat& f = i420_.format();
  if (!out_.allocate({f.width, f.height, config_.output}) || !convert_frame(i420_.frame(packet.pts_us, true), out_)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  pts_ = packet.pts_us;
  pending_ = true;
  return SubmitResult::Accepted;
}

bool NvTegraJpegDecoder::receive(VideoFrame* frame) {
  if (!pending_) return false;
  pending_ = false;
  *frame = out_.frame(pts_, true);
  frame->limited_range = false;   // JPEG (JFIF) samples are full range
  ++stats_.frames;
  return true;
}

VideoFormat NvTegraJpegDecoder::output_format() const {
  VideoFormat f;
  if (!i420_.valid()) return f;
  f.width = i420_.format().width;
  f.height = i420_.format().height;
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics NvTegraJpegDecoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += engine_stats_.damaged;
  return s;
}

// --- the device

bool NvTegraJpegDevice::start(const NvTegraNvdecLink::Config& config) {
  shutdown();
  const uint32_t cls = config.client.host1x_class;
  if (config.host1x == nullptr || config.allocator == nullptr || config.host1x->soc() == nullptr ||
      (cls != host1x_class::kNvJpg && cls != host1x_class::kNvJpg1) || (config.client.shared_domain && config.shared == nullptr)) [[unlikely]] {
    return false;
  }
  NvTegraNvdecLink::Config c = config;
  c.setup_bytes = P::kSize;
  c.status_method = M::kSetOutStatus;
  link_ = SharedPointer<NvTegraNvdecLink>::make(*config.allocator, c);
  if (!link_) [[unlikely]] return false;
  allocator_ = config.allocator;
  info_ = VideoCodecInfo();
  info_.hardware_engine = true;
  info_.accelerated = true;
  info_.decode_codecs = codec_mask(VideoCodec::Mjpeg);
  info_.accelerated_decode_codecs = info_.decode_codecs;
  info_.max_width = kNvjpgMaxDimension;
  info_.max_height = kNvjpgMaxDimension;
  summary_.clear();
  (void)summary_.append(cls == host1x_class::kNvJpg ? "NVJPG" : "NVJPG1");
  (void)summary_.append(" on ");
  (void)summary_.append(config.host1x->soc()->name);
  (void)summary_.append(": JPEG decode");
  last_error_ = "";
  return true;
}

void NvTegraJpegDevice::shutdown() {
  if (link_) link_->shut_down();
  link_ = SharedPointer<NvTegraNvdecLink>();
}

UniquePointer<IVideoDecoder> NvTegraJpegDevice::create_decoder(const DecoderConfig& config) {
  if (!running() || allocator_ == nullptr) [[unlikely]] {
    last_error_ = "not running";
    return UniquePointer<IVideoDecoder>();
  }
  if (config.codec != VideoCodec::Mjpeg) [[unlikely]] {
    last_error_ = "codec not offered";
    return UniquePointer<IVideoDecoder>();
  }
  UniquePointer<NvTegraJpegDecoder> decoder = UniquePointer<NvTegraJpegDecoder>::make(*allocator_, *allocator_, link_, config);
  if (!decoder) [[unlikely]] {
    last_error_ = "out of memory";
    return UniquePointer<IVideoDecoder>();
  }
  if (!decoder->prepare()) [[unlikely]] {
    last_error_ = nvdec_session_error_name(decoder->error());
    return UniquePointer<IVideoDecoder>();
  }
  last_error_ = "";
  return UniquePointer<IVideoDecoder>(util::move(decoder));
}

UniquePointer<IVideoEncoder> NvTegraJpegDevice::create_encoder(const EncoderConfig& config) {
  (void)config;
  // The document's nvjpg_drv_pic_param_s has no encoder part (status file, gap "NVJPG encode"): info_ lists no encode codecs.
  last_error_ = "encoding not offered";
  return UniquePointer<IVideoEncoder>();
}

}  // namespace hardware::nv_tegra
