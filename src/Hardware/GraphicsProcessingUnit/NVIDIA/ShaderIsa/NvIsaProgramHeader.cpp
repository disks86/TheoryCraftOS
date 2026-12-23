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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaProgramHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSphFields.hpp"

namespace hardware::nv_isa {
namespace {

namespace v3v = sph::v3_vtg;
namespace v3p = sph::v3_ps;
namespace v4v = sph::v4_vtg;
namespace v4p = sph::v4_ps;

// Attribute word ranges of the maps (11.1, 11.2): word = address / 4.
constexpr uint32_t kWordsGeneric = 0x20, kWordsColor = 0xa0, kWordsC = 0xb0, kWordsD = 0xe8, kWordsDEnd = 0xf0;

// The map positions follow the rule "base + word" (1-bit maps) or "base + 2 * word" (2-bit pixel maps); the bases are checked against the fields
// generated from the document so that the two readings agree.
constexpr uint32_t kVtgImapAB = 160, kVtgImapGeneric = 192, kVtgImapC = 336, kVtgImapD = 392;
constexpr uint32_t kVtgOmapAB = 400, kVtgOmapGeneric = 432, kVtgOmapC = 576, kVtgOmapD = 632;
constexpr uint32_t kPsImapAB = 160, kPsImapGeneric = 192, kPsImapC = 464, kPsImapD = 560, kPsImapGenericPerVertex = 672;
static_assert(v3v::kImapPrimitiveId.bit == kVtgImapAB + 0x060 / 4 && v3v::kImapPositionW.bit == kVtgImapAB + 0x07c / 4);
static_assert(v3v::kGenericImapX.bit == kVtgImapGeneric && v3v::kGenericImapW.bit == kVtgImapGeneric + 3 && v3v::kGenericImapX.count == 32);
static_assert(v3v::kImapClipDistance0.bit == kVtgImapC && v3v::kImapVertexId.bit == kVtgImapC + (0x2fc - 0x2c0) / 4);
static_assert(v4v::kImapViewportMask.bit == kVtgImapD && v4v::kImapBarycentric2W.bit == kVtgImapD + (0x3bc - 0x3a0) / 4);
static_assert(v3v::kOmapPrimitiveId.bit == kVtgOmapAB + 0x060 / 4 && v3v::kGenericOmapX.bit == kVtgOmapGeneric);
static_assert(v3v::kOmapClipDistance0.bit == kVtgOmapC && v3v::kOmapTessellationEvaluationPointU.bit == kVtgOmapC + (0x2f0 - 0x2c0) / 4);
static_assert(v4v::kOmapViewportMask.bit == kVtgOmapD && v4v::kOmapVprsTableIndex.bit == kVtgOmapAB + 0x05c / 4);
static_assert(v3p::kImapPositionX.bit == kPsImapAB + 0x070 / 4 && v3p::kGenericImapX.bit == kPsImapGeneric && v3p::kGenericImapY.bit == kPsImapGeneric + 2);
static_assert(v3p::kGenericImapX.width == 2 && v3p::kGenericImapX.stride == 8 && v3p::kImapClipDistance0.bit == kPsImapC);
static_assert(v4p::kImapViewportMask.bit == kPsImapD && v4p::kImapViewportMask.width == 2 && v4p::kGenericImapXExt.bit == kPsImapGenericPerVertex);
static_assert(v3p::kOmapRed.bit == 576 && v3p::kOmapRed.stride == 4 && v3p::kOmapRed.count == 8 && v3p::kOmapAlpha.bit == 579);
// Fields that every version and type keep in place, used through the version 3 type 1 names.
static_assert(v4p::kStoreReqEnd.bit == v3v::kStoreReqEnd.bit && v4v::kMaxOutputVertexCount.bit == v3v::kMaxOutputVertexCount.bit);
static_assert(v4p::kShaderLocalMemoryLowSize.bit == v3v::kShaderLocalMemoryLowSize.bit && v4p::kOmapDepth.bit == v3p::kOmapDepth.bit);

// Bits the tables name only in some versions (11.1 prose): geometry passthrough 24 and ISBE space sharing 25 (RESERVED_COMMON_A), the version 3
// load/store and FP64 bits that NAK also writes in version 4, the per-patch count nibbles.
constexpr uint32_t kPassthroughBit = 24, kIsbeSharingBit = 25;
static_assert(v3v::kDoesLoadOrStore.bit == 26 && v3v::kDoesFp64.bit == 27 && v3v::kReservedCommonB.bit == 124 && v3v::kReservedCommonC.bit == 148);
constexpr uint32_t kPerPatchLowNibble = 124, kPerPatchHighNibble = 148;

class HeaderWords {
 public:
  HeaderWords(ArrayView<uint32_t> out, uint32_t words) : out_(out), bits_(words * 32) {}
  void put(uint32_t bit, uint32_t width, uint32_t value) {
    if (width == 0 || width > 32 || bit >= bits_ || width > bits_ - bit || (width < 32 && (value >> width) != 0)) [[unlikely]] {
      ok_ = false;
      return;
    }
    for (uint32_t i = 0; i < width; ++i) {
      const uint32_t at = bit + i;
      const uint32_t mask = 1u << (at % 32);
      out_[at / 32] = ((value >> i) & 1) != 0 ? (out_[at / 32] | mask) : (out_[at / 32] & ~mask);
    }
  }
  void put(const sph::SphField& field, uint32_t value) { put(field.bit, field.width, value); }
  bool ok() const { return ok_; }

 private:
  ArrayView<uint32_t> out_;
  uint32_t bits_;
  bool ok_ = true;
};

uint32_t shader_type(ShaderStage stage, bool mesh_after_task) {
  switch (stage) {
    case ShaderStage::Vertex: return v3v::kShaderTypeVertex;
    case ShaderStage::TessellationControl: return v3v::kShaderTypeTessellationInit;
    case ShaderStage::TessellationEvaluation: return v3v::kShaderTypeTessellation;
    case ShaderStage::Geometry: return v3v::kShaderTypeGeometry;
    case ShaderStage::Fragment: return v3v::kShaderTypePixel;
    case ShaderStage::Task: return v3v::kShaderTypeVertex;
    case ShaderStage::Mesh: return mesh_after_task ? v3v::kShaderTypeTessellation : v3v::kShaderTypeVertex;
    case ShaderStage::Compute: break;
  }
  return 0;
}

bool has_header(const Generation& generation, ShaderStage stage) { return generation.encoder != Encoder::Nv50 && stage != ShaderStage::Compute; }
uint32_t header_words(const Generation& generation) { return generation.sm >= 73 ? v4v::kWords : v3v::kWords; }

// A per-vertex map bit of a type 1 header: inputs (imap) or outputs (omap). False for words no map covers.
bool vtg_map_bit(bool version4, bool output, uint32_t word, uint32_t* bit) {
  if (word < kWordsGeneric) *bit = (output ? kVtgOmapAB : kVtgImapAB) + word;
  else if (word < kWordsColor) *bit = (output ? kVtgOmapGeneric : kVtgImapGeneric) + (word - kWordsGeneric);
  else if (word >= kWordsC && word < kWordsC + 16) *bit = (output ? kVtgOmapC : kVtgImapC) + (word - kWordsC);
  else if (version4 && word >= kWordsD && word < kWordsDEnd) *bit = (output ? kVtgOmapD : kVtgImapD) + (word - kWordsD);
  else [[unlikely]] return false;   // front/back colours (not handled, as NAK), system values D on version 3, unmapped words
  return true;
}

void put_common(HeaderWords& header, const Generation& generation, const ProgramHeaderDesc& desc, bool pixel, bool version4) {
  header.put(v3v::kSphType, pixel ? v3v::kSphTypeType02Ps : v3v::kSphTypeType01Vtg);
  header.put(v3v::kVersion, version4 ? 4 : 3);
  header.put(v3v::kShaderType, shader_type(desc.stage, desc.mesh_after_task));
  header.put(v3v::kMrtEnable, pixel ? 1 : 0);
  header.put(v3v::kKillsPixels, pixel && desc.kills_pixels ? 1 : 0);
  header.put(v3v::kDoesGlobalStore, desc.global_store ? 1 : 0);
  header.put(v3v::kSassVersion, 1);
  const bool kepler = generation.family == Family::KeplerA || generation.family == Family::KeplerB;
  const bool load_store = desc.global_access || desc.global_store || (kepler && desc.local_memory_bytes != 0);
  header.put(v3v::kDoesLoadOrStore, load_store ? 1 : 0);
  header.put(v3v::kDoesFp64, desc.fp64 ? 1 : 0);
}

}  // namespace

uint32_t crs_bytes_for_depth(uint32_t depth) {
  if (depth <= 16) return 0;
  if (depth <= 32) return 1024;
  const uint64_t bytes = (uint64_t{depth} + 32) * 16;
  const uint64_t rounded = (bytes + 511) & ~uint64_t{511};
  return rounded > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(rounded);
}

uint32_t program_header_bytes(const Generation& generation, ShaderStage stage) {
  return has_header(generation, stage) ? header_words(generation) * 4 : 0;
}

HeaderError build_program_header(const Generation& generation, const ProgramHeaderDesc& desc, ArrayView<uint32_t> out, uint32_t* words) {
  *words = 0;
  if (!has_header(generation, desc.stage)) return HeaderError::NoHeader;   // an ordinary outcome: compute and NV50 programs have none
  if (static_cast<uint8_t>(desc.stage) > static_cast<uint8_t>(ShaderStage::Mesh)) [[unlikely]] return HeaderError::BadStage;
  const uint32_t count = header_words(generation);
  if (out.size() < count) [[unlikely]] return HeaderError::BufferTooSmall;
  const bool version4 = count == v4v::kWords;
  const bool pixel = desc.stage == ShaderStage::Fragment;
  ArrayView<uint32_t> header_view = out.first(count);
  header_view.fill(0);
  HeaderWords header(header_view, count);
  put_common(header, generation, desc, pixel, version4);

  // 9: local memory in the low area, 16-byte multiples, 24 bits; the high area unused.
  const uint64_t local = (uint64_t{desc.local_memory_bytes} + 15) & ~uint64_t{15};
  if (local > 0xffffff) [[unlikely]] return HeaderError::TooLarge;
  header.put(v3v::kShaderLocalMemoryLowSize, static_cast<uint32_t>(local));
  header.put(v3v::kShaderLocalMemoryHighSize, 0);
  if (!version4 && generation.sm < 70) {   // the CRS stack exists from Fermi to Pascal
    const uint32_t crs = crs_bytes_for_depth(desc.crs_depth);
    if (crs > (1u << 20)) [[unlikely]] return HeaderError::TooLarge;
    header.put(v3v::kShaderLocalMemoryCrsSize, crs);
  }

  if (desc.stage == ShaderStage::TessellationControl) {
    if (desc.per_patch_words > 0xff) [[unlikely]] return HeaderError::TooLarge;
    header.put(v3v::kPerPatchAttributeCount, desc.per_patch_words);
    header.put(kPerPatchLowNibble, 4, desc.per_patch_words & 0xf);
    header.put(kPerPatchHighNibble, 4, desc.per_patch_words >> 4);
    header.put(v3v::kThreadsPerInputPrimitive, desc.threads_per_input_primitive);
  }
  if (desc.stage == ShaderStage::Geometry) {
    const uint8_t topology = desc.output_topology;
    const bool topology_ok = topology == v3v::kOutputTopologyPointlist || topology == v3v::kOutputTopologyLinestrip ||
                             topology == v3v::kOutputTopologyTrianglestrip;
    if (!topology_ok || desc.max_output_vertices < 1 || desc.max_output_vertices > 1024 || desc.stream_out_mask > 0xf) [[unlikely]]
      return HeaderError::TooLarge;
    header.put(v3v::kStreamOutMask, desc.stream_out_mask);
    header.put(v3v::kThreadsPerInputPrimitive, desc.threads_per_input_primitive);
    header.put(v3v::kOutputTopology, topology);
    header.put(v3v::kMaxOutputVertexCount, desc.max_output_vertices);
    header.put(kPassthroughBit, 1, desc.geometry_passthrough ? 1 : 0);
  }
  if (desc.stage == ShaderStage::Vertex) header.put(kIsbeSharingBit, 1, desc.isbe_space_sharing ? 1 : 0);

  // STORE_REQ: the attribute words written with AST/ISBEWR that the program may read back (START > END: none).
  uint32_t first = 0xff, last = 0;
  for (uint32_t word = 0; word < AttributeWords::kWords; ++word) {
    if (!desc.stores.has(word)) continue;
    first = word < first ? word : first;
    last = word > last ? word : last;
  }
  header.put(v3v::kStoreReqStart, first);
  header.put(v3v::kStoreReqEnd, last);

  if (!pixel) {
    for (uint32_t word = 0; word < AttributeWords::kWords; ++word) {
      uint32_t bit = 0;
      if (desc.inputs.has(word)) {
        if (!vtg_map_bit(version4, false, word, &bit)) [[unlikely]] return HeaderError::BadAttribute;
        header.put(bit, 1, 1);
      }
      if (desc.outputs.has(word)) {
        if (!vtg_map_bit(version4, true, word, &bit)) [[unlikely]] return HeaderError::BadAttribute;
        header.put(bit, 1, 1);
      }
    }
    if (desc.stage == ShaderStage::TessellationEvaluation) {   // the tessellation coordinate's OMAP bits, always (16)
      header.put(v3v::kOmapTessellationEvaluationPointU, 1);
      header.put(v3v::kOmapTessellationEvaluationPointV, 1);
    }
  } else {
    for (uint32_t word = 0; word < AttributeWords::kWords; ++word) {
      const PixelInput mode = desc.pixel_inputs[word];
      if (mode == PixelInput::Unused) continue;
      const uint32_t value = static_cast<uint32_t>(mode);
      if (value > 3) [[unlikely]] return HeaderError::BadAttribute;
      if (word < kWordsGeneric) header.put(kPsImapAB + word, 1, 1);
      else if (word < kWordsColor) header.put(kPsImapGeneric + 2 * (word - kWordsGeneric), 2, value);
      else if (word >= kWordsC && word < kWordsC + 16) header.put(kPsImapC + (word - kWordsC), 1, 1);
      else if (version4 && word >= kWordsD && word < kWordsDEnd) header.put(kPsImapD + 2 * (word - kWordsD), 2, value);
      else if (word == attr::kFrontFace / 4) continue;   // read through the attribute space, no map bit
      else [[unlikely]] return HeaderError::BadAttribute;
    }
    for (uint32_t word = 0; word < AttributeWords::kWords; ++word) {
      if (!desc.pixel_per_vertex.has(word)) continue;
      if (!version4 || word < kWordsGeneric || word >= kWordsColor) [[unlikely]] return HeaderError::BadAttribute;
      header.put(kPsImapGenericPerVertex + (word - kWordsGeneric), 1, 1);
    }
    header.put(v3p::kOmapRed.bit, 32, desc.color_outputs);   // render targets 0-7, 4 bits each (607:576)
    header.put(v3p::kOmapSampleMask, desc.writes_sample_mask ? 1 : 0);
    header.put(v3p::kOmapDepth, desc.writes_depth ? 1 : 0);
    if ((desc.reads_interlock_ticket || desc.uses_inner_coverage) && !version4) [[unlikely]] return HeaderError::BadAttribute;
    if (version4) {
      header.put(v4p::kReadsInterlockTicket, desc.reads_interlock_ticket ? 1 : 0);
      header.put(v4p::kUsesInnerCoverage, desc.uses_inner_coverage ? 1 : 0);
    }
  }
  if (!header.ok()) [[unlikely]] return HeaderError::TooLarge;
  *words = count;
  return HeaderError::None;
}

HeaderError build_mesh_geometry_header(const Generation& generation, const AttributeWords& primitive_outputs, ArrayView<uint32_t> out,
                                       uint32_t* words) {
  ProgramHeaderDesc desc;
  desc.stage = ShaderStage::Geometry;
  desc.geometry_passthrough = true;
  desc.stream_out_mask = 0;
  desc.threads_per_input_primitive = 1;
  desc.output_topology = static_cast<uint8_t>(v3v::kOutputTopologyPointlist);
  desc.max_output_vertices = 1;
  desc.outputs = primitive_outputs;
  return build_program_header(generation, desc, out, words);
}

}  // namespace hardware::nv_isa
