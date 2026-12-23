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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Cs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Pm4.hpp"

namespace hardware::amd_r600 {
namespace {

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600SafeRegisters.inc"

using namespace checked;

// 10.2 opcodes a user stream may send (the kernel-only ones are in AmdR600Pm4.hpp).
constexpr uint32_t kOpSetPredication = 0x20;
constexpr uint32_t kOpStart3dCmdbuf = 0x24;
constexpr uint32_t kOpContextControl = 0x28;
constexpr uint32_t kOpDrawIndexImmdBe = 0x29;
constexpr uint32_t kOpIndexType = 0x2A;
constexpr uint32_t kOpDrawIndex = 0x2B;
constexpr uint32_t kOpDrawIndexAuto = 0x2D;
constexpr uint32_t kOpDrawIndexImmd = 0x2E;
constexpr uint32_t kOpNumInstances = 0x2F;
constexpr uint32_t kOpStrmoutBufferUpdate = 0x34;
constexpr uint32_t kOpCopyDw = 0x3B;
constexpr uint32_t kOpWaitRegMem = 0x3C;
constexpr uint32_t kOpStrmoutBaseUpdate = 0x72;
constexpr uint32_t kOpSurfaceBaseUpdate = 0x73;

// 10.9 the scan-line wait.
constexpr uint32_t kVlineStartEnd[2] = {0x6538, 0x6D38};
constexpr uint32_t kVlineStatus[2] = {0x653C, 0x6D3C};
constexpr uint32_t kVlineStat = 1u << 12;
constexpr uint32_t kWaitFunctionEqual = 3;

constexpr uint64_t kAddressLimit = uint64_t{1} << 40;

// Field positions of the StateRegisters companion.
constexpr uint32_t kCbInfoFormatShift = 2, kCbInfoFormatMask = 0x3F;
constexpr uint32_t kCbInfoArrayModeShift = 8;
constexpr uint32_t kCbInfoTileModeShift = 18;
constexpr uint32_t kDbInfoFormatMask = 0x7;
constexpr uint32_t kDbInfoArrayModeShift = 15;
constexpr uint32_t kDbInfoTileSurfaceEnable = 1u << 25;
constexpr uint32_t kTexTileModeShift = 3;
constexpr uint32_t kSqConfigDx9Consts = 1u << 2;
constexpr uint32_t kDbStencilEnable = 1u << 0, kDbZEnable = 1u << 1;
constexpr uint32_t kHtileWidthHeight = 0x3;

struct Tracked {
  uint32_t value = 0;
  bool known = false;
  void set(uint32_t v) {
    value = v;
    known = true;
  }
};

// A register that took a relocation: the buffer and the offset field the stream wrote (before the kernel added the address).
struct Bound {
  const AmdR600CsRelocation* buffer = nullptr;
  uint32_t offset_field = 0;
  uint32_t patched = 0;
  uint64_t offset() const { return uint64_t{offset_field} << 8; }
};

struct ColourTarget {
  Tracked info, size, view;
  Bound base, tile, frag;
};

// The array mode the tiling flags select (section 17).
uint32_t array_mode_of(uint32_t tiling) {
  if (tiling & kCsTilingMacro) return static_cast<uint32_t>(AmdR600ArrayMode::Tiled2DThin);
  if (tiling & kCsTilingMicro) return static_cast<uint32_t>(AmdR600ArrayMode::Tiled1DThin);
  return static_cast<uint32_t>(AmdR600ArrayMode::LinearAligned);
}

bool in_range(uint32_t reg, uint32_t first, uint32_t count, uint32_t stride, uint32_t* index) {
  if (reg < first) return false;
  const uint32_t delta = reg - first;
  if (delta % stride != 0 || delta / stride >= count) return false;
  *index = delta / stride;
  return true;
}

class Checker {
 public:
  Checker(const AmdR600Chip& chip, const AmdR600Tiling& tiling, ArrayView<uint32_t> ib, ArrayView<const AmdR600CsRelocation> relocations,
          const AmdR600CsOptions& options)
      : chip_(chip), tiling_(tiling), ib_(ib), relocations_(relocations), options_(options) {}

  AmdR600CsResult run();

 private:
  bool fail(AmdR600CsStatus status, uint32_t reg = 0) {
    result_.status = status;
    result_.reg = reg;
    return false;
  }
  uint32_t& payload(uint64_t i) { return ib_[at_ + 1 + i]; }

  // The relocation NOP at next_, if there is one; consumes it.
  bool take_relocation(const AmdR600CsRelocation** out);
  bool relocation_follows() const;
  // A >> 8 address word: checks that the offset it holds lies inside the buffer, adds the buffer's address >> 8.
  bool patch_shifted(uint32_t& word, const AmdR600CsRelocation& buffer, uint64_t bytes_needed, uint32_t reg);
  // A byte address split over a low word and bits 7:0 of a high word: checks [offset, offset + bytes) and patches both words.
  bool patch_split(uint32_t& low, uint32_t& high, uint64_t bytes, uint32_t alignment, uint32_t reg);
  bool bind(Bound& bound, uint32_t& word, uint32_t reg);

  bool type0();
  bool type3(uint32_t header);
  bool set_registers(const pm4::RegisterSpace& space, uint32_t count);
  bool check_register(uint32_t reg, uint32_t& word);
  bool set_resources(uint32_t count);
  bool texture_resource(ArrayView<uint32_t> words);
  bool buffer_resource(ArrayView<uint32_t> words);
  bool draw();
  bool check_colour(uint32_t n, uint32_t samples);
  bool check_depth(uint32_t samples);
  bool check_streamout();

  const AmdR600Chip& chip_;
  const AmdR600Tiling& tiling_;
  ArrayView<uint32_t> ib_;
  ArrayView<const AmdR600CsRelocation> relocations_;
  const AmdR600CsOptions& options_;
  AmdR600CsResult result_;
  uint64_t at_ = 0;     // header of the current packet
  uint64_t next_ = 0;   // the word after the packet and the relocation NOPs it took

  // Tracked state.
  ColourTarget colour_[8];
  Tracked target_mask_, aa_config_, sq_config_, index_type_;
  Tracked db_info_, db_size_, db_view_, db_control_;
  Bound db_base_, db_htile_;
  Tracked so_enable_, so_buffer_enable_, so_size_[4];
  Bound so_base_[4];
};

bool Checker::relocation_follows() const {
  const uint64_t size = ib_.size();
  if (next_ >= size || size - next_ < 2) return false;
  const uint32_t header = ib_[next_];
  return pm4::header_type(header) == 3 && pm4::header_opcode(header) == pm4::kNop && pm4::header_count(header) == 1;
}

bool Checker::take_relocation(const AmdR600CsRelocation** out) {
  if (!relocation_follows()) [[unlikely]] return fail(AmdR600CsStatus::NoRelocation);
  const uint32_t index = ib_[next_ + 1];
  if ((index & 3) != 0 || index / 4 >= relocations_.size()) [[unlikely]] return fail(AmdR600CsStatus::NoRelocation);
  *out = &relocations_[index / 4];
  next_ += 2;
  ++result_.relocations;
  return true;
}

bool Checker::patch_shifted(uint32_t& word, const AmdR600CsRelocation& buffer, uint64_t bytes_needed, uint32_t reg) {
  if ((buffer.gpu & 0xFF) != 0) [[unlikely]] return fail(AmdR600CsStatus::BadAlignment, reg);
  // The word points into the buffer: at least one byte from it lies inside, `bytes_needed` when the extent is known here.
  const uint64_t offset = uint64_t{word} << 8;
  const uint64_t needed = bytes_needed ? bytes_needed : 1;
  if (offset >= buffer.bytes || needed > buffer.bytes - offset) [[unlikely]] return fail(AmdR600CsStatus::OutOfBounds, reg);
  const uint64_t field = (buffer.gpu >> 8) + word;
  if (field > 0xFFFFFFFFu) [[unlikely]] return fail(AmdR600CsStatus::OutOfBounds, reg);
  word = static_cast<uint32_t>(field);
  return true;
}

bool Checker::patch_split(uint32_t& low, uint32_t& high, uint64_t bytes, uint32_t alignment, uint32_t reg) {
  const AmdR600CsRelocation* buffer = nullptr;
  if (!take_relocation(&buffer)) [[unlikely]] return false;
  const uint64_t offset = uint64_t{low} | uint64_t{high & 0xFF} << 32;
  if ((offset & (alignment - 1)) != 0) [[unlikely]] return fail(AmdR600CsStatus::BadAlignment, reg);
  if (offset > buffer->bytes || bytes > buffer->bytes - offset) [[unlikely]] return fail(AmdR600CsStatus::OutOfBounds, reg);
  const uint64_t address = buffer->gpu + offset;
  if (buffer->gpu >= kAddressLimit || address >= kAddressLimit || (address & (alignment - 1)) != 0) [[unlikely]] {
    return fail(address >= kAddressLimit || buffer->gpu >= kAddressLimit ? AmdR600CsStatus::OutOfBounds : AmdR600CsStatus::BadAlignment, reg);
  }
  low = static_cast<uint32_t>(address);
  high = (high & ~0xFFu) | (static_cast<uint32_t>(address >> 32) & 0xFF);
  return true;
}

bool Checker::bind(Bound& bound, uint32_t& word, uint32_t reg) {
  const AmdR600CsRelocation* buffer = nullptr;
  if (!take_relocation(&buffer)) [[unlikely]] return fail(AmdR600CsStatus::NoRelocation, reg);
  bound.buffer = buffer;
  bound.offset_field = word;
  // Only the start is checked here; the extent is checked at the draw, when the size registers are known.
  if (!patch_shifted(word, *buffer, 0, reg)) [[unlikely]] return false;
  bound.patched = word;
  return true;
}

AmdR600CsResult Checker::run() {
  const uint64_t size = ib_.size();
  while (at_ < size) {
    const uint32_t header = ib_[at_];
    const uint32_t type = pm4::header_type(header);
    result_.word = static_cast<uint32_t>(at_);
    if (type == 2) {
      ++at_;
      continue;
    }
    if (type == 1) [[unlikely]] {
      (void)fail(AmdR600CsStatus::BadPacket);
      return result_;
    }
    const uint64_t count = pm4::header_count(header);
    if (count > size - at_ - 1) [[unlikely]] {
      (void)fail(AmdR600CsStatus::Truncated);
      return result_;
    }
    next_ = at_ + 1 + count;
    if (!(type == 0 ? type0() : type3(header))) [[unlikely]] return result_;
    at_ = next_;
  }
  result_.word = 0;
  return result_;
}

// 10.9: a type-0 packet is accepted only as the first packet of the scan-line wait: D1MODE_VLINE_START_END, the register-form
// WAIT_REG_MEM on D1MODE_VLINE_STATUS, the NOP with the CRTC id. Rewritten for the CRTC named.
bool Checker::type0() {
  const uint32_t header = ib_[at_];
  if (pm4::type0_register(header) != kVlineStartEnd[0] || pm4::header_count(header) != 1) [[unlikely]] {
    return fail(AmdR600CsStatus::ForbiddenRegister, pm4::type0_register(header));
  }
  const uint64_t wait = at_ + 2;
  const uint64_t size = ib_.size();
  if (wait > size || size - wait < 9) [[unlikely]] return fail(AmdR600CsStatus::BadVline);
  const uint32_t wait_header = ib_[wait];
  const uint32_t nop = ib_[wait + 7];
  const bool shape = wait_header == pm4::type3(kOpWaitRegMem, 6) && (ib_[wait + 1] & 0x117) == kWaitFunctionEqual &&
                     ib_[wait + 2] == kVlineStatus[0] >> 2 && ib_[wait + 3] == 0 && ib_[wait + 4] == kVlineStat &&
                     ib_[wait + 5] == kVlineStat && pm4::header_type(nop) == 3 && pm4::header_opcode(nop) == pm4::kNop &&
                     pm4::header_count(nop) == 1;
  if (!shape) [[unlikely]] return fail(AmdR600CsStatus::BadVline);
  const uint32_t object_id = ib_[wait + 8];
  const AmdR600CsCrtc* crtc = nullptr;
  for (const AmdR600CsCrtc& candidate : options_.crtcs) {
    if (candidate.object_id == object_id) {
      crtc = &candidate;
      break;
    }
  }
  if (crtc == nullptr || crtc->controller >= 2) [[unlikely]] return fail(AmdR600CsStatus::BadVline);
  if (!crtc->enabled) {
    for (uint64_t i = 0; i < 7; ++i) ib_[wait + i] = pm4::kType2;
  } else {
    ib_[at_] = pm4::type0(kVlineStartEnd[crtc->controller], 1);
    ib_[wait + 2] = kVlineStatus[crtc->controller] >> 2;
  }
  next_ = wait + 9;
  return true;
}

bool Checker::type3(uint32_t header) {
  const uint32_t count = pm4::header_count(header);
  const uint32_t opcode = pm4::header_opcode(header);
  auto need = [&](bool ok) { return ok ? true : fail(AmdR600CsStatus::BadCount); };
  switch (opcode) {
    case pm4::kNop:
      return true;
    case kOpStart3dCmdbuf:
      if (chip_.r7xx()) [[unlikely]] return fail(AmdR600CsStatus::NotOnThisChip);
      return need(count == 1);
    case kOpContextControl:
      return need(count == 2);
    case kOpIndexType:
      if (!need(count == 1)) [[unlikely]] return false;
      index_type_.set(payload(0));
      return true;
    case kOpNumInstances:
      return need(count == 1);
    case kOpSetPredication: {
      if (!need(count == 2)) [[unlikely]] return false;
      if (((payload(1) >> 16) & 7) == 0) return true;   // clear: no address
      return patch_split(payload(0), payload(1), 16, 16, 0);
    }
    case kOpDrawIndex: {
      if (!need(count == 4)) [[unlikely]] return false;
      // Unknown index type: the larger size (32-bit) is assumed.
      const uint64_t index_bytes = index_type_.known && (index_type_.value & 1) == 0 ? 2 : 4;
      if (!patch_split(payload(0), payload(1), uint64_t{payload(2)} * index_bytes, static_cast<uint32_t>(index_bytes), 0)) [[unlikely]] {
        return false;
      }
      return draw();
    }
    case kOpDrawIndexAuto:
      if (!need(count == 2)) [[unlikely]] return false;
      return draw();
    case kOpDrawIndexImmd:
    case kOpDrawIndexImmdBe: {
      if (!need(count >= 2)) [[unlikely]] return false;
      const uint64_t indices = payload(0);
      const bool sixteen = index_type_.known && (index_type_.value & 1) == 0;
      const uint64_t words = sixteen ? (indices + 1) / 2 : indices;
      if (!need(words <= count - 2)) [[unlikely]] return false;
      return draw();
    }
    case kOpStrmoutBufferUpdate: {
      if (!need(count == 5)) [[unlikely]] return false;
      const uint32_t control = payload(0);
      // Relocations in word order: the store address (words 1, 2) first, then the source address (words 3, 4).
      if ((control & 1) != 0 && !patch_split(payload(1), payload(2), 4, 4, 0)) [[unlikely]] return false;
      if (((control >> 1) & 3) == 2 && !patch_split(payload(3), payload(4), 4, 4, 0)) [[unlikely]] return false;
      return true;
    }
    case kOpCopyDw: {
      if (!need(count == 5)) [[unlikely]] return false;
      const uint32_t control = payload(0);
      if (control & 1) {
        if (!patch_split(payload(1), payload(2), 4, 4, 0)) [[unlikely]] return false;
      } else if (!cs_register_safe(payload(1) << 2) || payload(2) != 0) [[unlikely]] {
        return fail(AmdR600CsStatus::ForbiddenRegister, payload(1) << 2);
      }
      if (control & 2) {
        if (!patch_split(payload(3), payload(4), 4, 4, 0)) [[unlikely]] return false;
      } else if (!cs_register_safe(payload(3) << 2) || payload(4) != 0) [[unlikely]] {
        return fail(AmdR600CsStatus::ForbiddenRegister, payload(3) << 2);
      }
      return true;
    }
    case kOpWaitRegMem: {
      if (!need(count == 6)) [[unlikely]] return false;
      if (payload(0) & (1u << 4)) return patch_split(payload(1), payload(2), 4, 4, 0);
      // Register form outside the scan-line sequence: only a safe register (the stream-out flush wait on CP_STRMOUT_CNTL, 11.12).
      if (!cs_register_safe(payload(1) << 2) || payload(2) != 0) [[unlikely]] {
        return fail(AmdR600CsStatus::ForbiddenRegister, payload(1) << 2);
      }
      return true;
    }
    case pm4::kMemWrite: {
      if (!need(count == 4)) [[unlikely]] return false;
      const uint64_t bytes = (payload(1) & (1u << 18)) ? 4 : 8;
      return patch_split(payload(0), payload(1), bytes, 8, 0);
    }
    case pm4::kCpDma: {
      if (!need(count == 5)) [[unlikely]] return false;
      const uint32_t control = payload(4);
      // Register-space copies: the document does not give the address units of the register form; refused (status gaps).
      if (control & (3u << 26)) [[unlikely]] return fail(AmdR600CsStatus::ForbiddenRegister);
      const uint64_t bytes = control & 0x1FFFFF;
      if (!patch_split(payload(0), payload(1), (control & (1u << 28)) ? 4 : bytes, 1, 0)) [[unlikely]] return false;
      return patch_split(payload(2), payload(3), (control & (1u << 29)) ? 4 : bytes, 1, 0);
    }
    case pm4::kSurfaceSync: {
      if (!need(count == 4)) [[unlikely]] return false;
      if (payload(1) == 0xFFFFFFFFu && payload(2) == 0) return true;
      const AmdR600CsRelocation* buffer = nullptr;
      if (!take_relocation(&buffer)) [[unlikely]] return false;
      return patch_shifted(payload(2), *buffer, uint64_t{payload(1)} << 8, 0);
    }
    case pm4::kEventWrite: {
      if (count == 1) return true;
      if (!need(count == 3)) [[unlikely]] return false;
      const uint32_t index = (payload(0) >> 8) & 0xF;
      const uint32_t backends = chip_.capacity().backends;
      uint64_t bytes = 8;
      if (index == 1) bytes = uint64_t{16} * (backends ? backends - 1 : 0) + 8;   // ZPASS_DONE: one pair per backend (11.11)
      if (index == 2) bytes = 64;                                                // SAMPLE_PIPELINESTAT
      if (index == 3) bytes = 16;                                                // SAMPLE_STREAMOUTSTATS
      return patch_split(payload(1), payload(2), bytes, 8, 0);
    }
    case pm4::kEventWriteEop: {
      if (!need(count == 5)) [[unlikely]] return false;
      const uint32_t data_select = payload(2) >> 29;
      return patch_split(payload(1), payload(2), data_select == 1 ? 4 : 8, 4, 0);
    }
    case pm4::kSetConfigReg:
      return set_registers(pm4::kConfigSpace, count);
    case 0x69:
      return set_registers(pm4::kContextSpace, count);
    case 0x6A: {
      // SET_ALU_CONST: checked only while SQ_CONFIG.DX9_CONSTS is set (unknown: set, as the kernel bring-up leaves it).
      if (!need(count >= 2)) [[unlikely]] return false;
      if (sq_config_.known && (sq_config_.value & kSqConfigDx9Consts) == 0) return true;
      const uint64_t reg = pm4::kAluConstSpace.start + uint64_t{payload(0)} * 4;
      if (reg >= pm4::kAluConstSpace.end || !pm4::inside(pm4::kAluConstSpace, static_cast<uint32_t>(reg), count - 1)) [[unlikely]] {
        return fail(AmdR600CsStatus::BadRange, static_cast<uint32_t>(reg));
      }
      return true;
    }
    case 0x6B:
    case 0x6C:
    case 0x6F: {
      if (!need(count >= 2)) [[unlikely]] return false;
      const pm4::RegisterSpace& space = opcode == 0x6B ? pm4::kBoolConstSpace : opcode == 0x6C ? pm4::kLoopConstSpace : pm4::kCtlConstSpace;
      const uint64_t reg = space.start + uint64_t{payload(0)} * 4;
      if (reg >= space.end || !pm4::inside(space, static_cast<uint32_t>(reg), count - 1)) [[unlikely]] {
        return fail(AmdR600CsStatus::BadRange, static_cast<uint32_t>(reg));
      }
      return true;
    }
    case 0x6D:
      return set_resources(count);
    case 0x6E: {
      if (!need(count >= 2)) [[unlikely]] return false;
      const uint64_t reg = pm4::kSamplerSpace.start + uint64_t{payload(0)} * 4;
      if ((count - 1) % 3 != 0 || payload(0) % 3 != 0 || reg >= pm4::kSamplerSpace.end ||
          !pm4::inside(pm4::kSamplerSpace, static_cast<uint32_t>(reg), count - 1)) [[unlikely]] {
        return fail(AmdR600CsStatus::BadRange, static_cast<uint32_t>(reg > 0xFFFFFFFFu ? 0 : reg));
      }
      return true;
    }
    case kOpStrmoutBaseUpdate: {
      if (!chip_.at_least(Family::RS780)) [[unlikely]] return fail(AmdR600CsStatus::NotOnThisChip);
      if (!need(count == 2)) [[unlikely]] return false;
      if (payload(0) > 3) [[unlikely]] return fail(AmdR600CsStatus::BadPacket);
      const AmdR600CsRelocation* buffer = nullptr;
      if (!take_relocation(&buffer)) [[unlikely]] return false;
      return patch_shifted(payload(1), *buffer, 0, 0);
    }
    case kOpSurfaceBaseUpdate:
      if (!chip_.at_least(Family::RV610) || chip_.r7xx()) [[unlikely]] return fail(AmdR600CsStatus::NotOnThisChip);
      return need(count == 1);
    default:
      // INDIRECT_BUFFER, MEM_SEMAPHORE, ME_INITIALIZE and every opcode 10.2 does not list.
      return fail(AmdR600CsStatus::BadPacket);
  }
}

bool Checker::set_registers(const pm4::RegisterSpace& space, uint32_t count) {
  if (count < 2) [[unlikely]] return fail(AmdR600CsStatus::BadCount);
  const uint64_t start = space.start + uint64_t{payload(0)} * 4;
  if (start >= space.end || !pm4::inside(space, static_cast<uint32_t>(start), count - 1)) [[unlikely]] {
    return fail(AmdR600CsStatus::BadRange, start > 0xFFFFFFFFu ? 0 : static_cast<uint32_t>(start));
  }
  for (uint32_t i = 0; i + 1 < count; ++i) {
    if (!check_register(static_cast<uint32_t>(start) + i * 4, payload(1 + i))) [[unlikely]] return false;
  }
  return true;
}

bool Checker::check_register(uint32_t reg, uint32_t& word) {
  if ((reg >> 7) >= kSafeRegisterWords) [[unlikely]] return fail(AmdR600CsStatus::ForbiddenRegister, reg);
  if (((kSafeBitmap[reg >> 7] >> ((reg >> 2) & 31)) & 1) == 0) return true;
  uint32_t n = 0;
  if (in_range(reg, kCbColor0Base, 8, 4, &n)) return bind(colour_[n].base, word, reg);
  if (in_range(reg, kCbColor0Size, 8, 4, &n)) {
    colour_[n].size.set(word);
    return true;
  }
  if (in_range(reg, kCbColor0View, 8, 4, &n)) {
    colour_[n].view.set(word);
    return true;
  }
  if (in_range(reg, kCbColor0Info, 8, 4, &n)) {
    // Optional relocation: only so that the kernel can set ARRAY_MODE from the buffer's tiling flags.
    if (relocation_follows()) {
      const AmdR600CsRelocation* buffer = nullptr;
      if (!take_relocation(&buffer)) [[unlikely]] return false;
      if (!options_.keep_tiling) word = (word & ~(0xFu << kCbInfoArrayModeShift)) | array_mode_of(buffer->tiling) << kCbInfoArrayModeShift;
    }
    colour_[n].info.set(word);
    return true;
  }
  const bool tile = in_range(reg, kCbColor0Tile, 8, 4, &n);
  if (tile || in_range(reg, kCbColor0Frag, 8, 4, &n)) {
    Bound& bound = tile ? colour_[n].tile : colour_[n].frag;
    if (relocation_follows()) return bind(bound, word, reg);
    // Without a relocation the kernel points the metadata at the colour buffer itself (no separate CMASK / FMASK).
    if (colour_[n].base.buffer == nullptr) [[unlikely]] return fail(AmdR600CsStatus::NoRelocation, reg);
    bound = colour_[n].base;
    word = colour_[n].base.patched;
    return true;
  }
  if (in_range(reg, kCbColor0Mask, 8, 4, &n)) return true;
  if (in_range(reg, kSqAluConstCachePs_0, 48, 4, &n)) {
    const AmdR600CsRelocation* buffer = nullptr;
    if (!take_relocation(&buffer)) [[unlikely]] return false;
    return patch_shifted(word, *buffer, 0, reg);
  }
  if (in_range(reg, kVgtStrmoutBufferBase_0, 4, 16, &n)) return bind(so_base_[n], word, reg);
  if (in_range(reg, kVgtStrmoutBufferSize_0, 4, 16, &n)) {
    so_size_[n].set(word);
    return true;
  }
  if (in_range(reg, kSqEsgsRingItemsize, 9, 4, &n)) return true;
  switch (reg) {
    case kCpCoherBase:
    case kSqEsgsRingBase:
    case kSqGsvsRingBase:
    case kSqEstmpRingBase:
    case kSqGstmpRingBase:
    case kSqVstmpRingBase:
    case kSqPstmpRingBase:
    case kSxMemoryExportBase:
    case kSqPgmStartPs:
    case kSqPgmStartVs:
    case kSqPgmStartGs:
    case kSqPgmStartEs:
    case kSqPgmStartFs: {
      const AmdR600CsRelocation* buffer = nullptr;
      if (!take_relocation(&buffer)) [[unlikely]] return false;
      return patch_shifted(word, *buffer, 0, reg);
    }
    case kSqEsgsRingSize:
    case kSqGsvsRingSize:
    case kSqEstmpRingSize:
    case kSqGstmpRingSize:
    case kSqVstmpRingSize:
    case kSqPstmpRingSize:
    case kSqFbufRingSize:
    case kSqReducRingSize:
    case kSxMisc:
    case kCbColorControl:
    case kCbShaderMask:
      return true;
    case kSqConfig:
      sq_config_.set(word);
      return true;
    case kCbTargetMask:
      target_mask_.set(word);
      return true;
    case kPaScAaConfig:
      aa_config_.set(word);
      return true;
    case kDbDepthControl:
      db_control_.set(word);
      return true;
    case kDbDepthSize:
      db_size_.set(word);
      return true;
    case kDbDepthView:
      db_view_.set(word);
      return true;
    case kDbDepthBase:
      return bind(db_base_, word, reg);
    case kDbHtileDataBase:
      return bind(db_htile_, word, reg);
    case kDbDepthInfo:
      if (relocation_follows()) {
        const AmdR600CsRelocation* buffer = nullptr;
        if (!take_relocation(&buffer)) [[unlikely]] return false;
        if (!options_.keep_tiling) word = (word & ~(0xFu << kDbInfoArrayModeShift)) | array_mode_of(buffer->tiling) << kDbInfoArrayModeShift;
      }
      db_info_.set(word);
      return true;
    case kDbHtileSurface:
      word |= kHtileWidthHeight;   // forced to 8 x 8 HTILE blocks
      return true;
    case kVgtStrmoutEn:
      so_enable_.set(word);
      return true;
    case kVgtStrmoutBufferEn:
      so_buffer_enable_.set(word);
      return true;
    default:
      return fail(AmdR600CsStatus::ForbiddenRegister, reg);
  }
}

bool Checker::set_resources(uint32_t count) {
  if (count < 2) [[unlikely]] return fail(AmdR600CsStatus::BadCount);
  const uint32_t words = count - 1;
  const uint64_t reg = pm4::kResourceSpace.start + uint64_t{payload(0)} * 4;
  if (words % 7 != 0 || payload(0) % 7 != 0 || reg >= pm4::kResourceSpace.end ||
      !pm4::inside(pm4::kResourceSpace, static_cast<uint32_t>(reg), words)) [[unlikely]] {
    return fail(AmdR600CsStatus::BadRange, reg > 0xFFFFFFFFu ? 0 : static_cast<uint32_t>(reg));
  }
  for (uint32_t k = 0; k < words / 7; ++k) {
    ArrayView<uint32_t> resource = ib_.subview(at_ + 2 + uint64_t{k} * 7, 7);
    result_.reg = static_cast<uint32_t>(reg) + k * 28;
    const uint32_t type = resource[6] >> 30;
    if (type == 2 && !texture_resource(resource)) [[unlikely]] return false;
    if (type == 3 && !buffer_resource(resource)) [[unlikely]] return false;
  }
  result_.reg = 0;
  return true;
}

bool Checker::buffer_resource(ArrayView<uint32_t> w) {
  // Word 1 is the size - 1 from the offset in word 0 (11.7).
  return patch_split(w[0], w[2], uint64_t{w[1]} + 1, 1, result_.reg);
}

bool Checker::texture_resource(ArrayView<uint32_t> w) {
  const uint32_t reg = result_.reg;
  const AmdR600CsRelocation* base = nullptr;
  const AmdR600CsRelocation* mip = nullptr;
  if (!take_relocation(&base) || !take_relocation(&mip)) [[unlikely]] return fail(AmdR600CsStatus::NoRelocation, reg);
  if (!options_.keep_tiling) w[0] = (w[0] & ~(0xFu << kTexTileModeShift)) | array_mode_of(base->tiling) << kTexTileModeShift;

  const uint32_t format = w[1] >> 26;
  constexpr uint32_t kFormats = sizeof(kDataFormatBlockBytes) / sizeof(kDataFormatBlockBytes[0]);
  AmdR600Block block;
  if (format >= kFormats || kDataFormatBlockBytes[format] == 0) [[unlikely]] return fail(AmdR600CsStatus::BadFormat, reg);
  block.width = kDataFormatBlockWidth[format];
  block.height = kDataFormatBlockHeight[format];
  block.bytes = kDataFormatBlockBytes[format];

  AmdR600SurfaceDesc desc;
  if (!array_mode_from_field((w[0] >> kTexTileModeShift) & 0xF, &desc.mode)) [[unlikely]] return fail(AmdR600CsStatus::BadSurface, reg);
  desc.block = block;
  const uint32_t pitch_pixels = (((w[0] >> 8) & 0x7FF) + 1) * 8 * block.width;
  const uint32_t width = ((w[0] >> 19) & 0x1FFF) + 1;
  desc.width = width > pitch_pixels ? width : pitch_pixels;   // the programmed pitch, or the width when it is larger
  desc.height = (w[1] & 0x1FFF) + 1;
  const uint32_t depth = ((w[1] >> 13) & 0x1FFF) + 1;
  const uint32_t last_level = w[5] & 0xF;
  desc.levels = last_level + 1;
  switch (w[0] & 7) {
    case 0:   // 1D
      desc.height = 1;
      break;
    case 1:   // 2D
      break;
    case 2:
      desc.kind = AmdR600SurfaceKind::Volume;
      desc.depth = depth;
      break;
    case 3:
      desc.kind = AmdR600SurfaceKind::Cube;
      break;
    case 4:   // 1D array: layers in TEX_DEPTH
      desc.kind = AmdR600SurfaceKind::Array;
      desc.height = 1;
      desc.depth = depth;
      break;
    case 5:
      desc.kind = AmdR600SurfaceKind::Array;
      desc.depth = depth;
      break;
    case 6:   // MSAA: LAST_LEVEL holds log2(samples)
    case 7:
      desc.kind = (w[0] & 7) == 7 ? AmdR600SurfaceKind::Array : AmdR600SurfaceKind::Plain2D;
      desc.depth = (w[0] & 7) == 7 ? depth : 1;
      if (last_level > 3) [[unlikely]] return fail(AmdR600CsStatus::BadSurface, reg);
      desc.samples = 1u << last_level;
      desc.levels = 1;
      break;
  }
  AmdR600SurfaceLayout layout;
  if (surface_layout(desc, tiling_, &layout) != AmdR600SurfaceStatus::Ok) [[unlikely]] return fail(AmdR600CsStatus::BadSurface, reg);
  if (!patch_shifted(w[2], *base, layout.base_bytes, reg)) [[unlikely]] {
    return result_.status == AmdR600CsStatus::OutOfBounds ? fail(AmdR600CsStatus::BadSurface, reg) : false;
  }
  if (!patch_shifted(w[3], *mip, layout.level_count > 1 ? layout.mip_bytes : 0, reg)) [[unlikely]] {
    return result_.status == AmdR600CsStatus::OutOfBounds ? fail(AmdR600CsStatus::BadSurface, reg) : false;
  }
  return true;
}

bool Checker::draw() {
  ++result_.draws;
  bool any_surface = false;
  const uint32_t mask = target_mask_.known ? target_mask_.value : 0xFFFFFFFFu;
  for (uint32_t n = 0; n < 8; ++n) {
    if (((mask >> (4 * n)) & 0xF) == 0) continue;
    if (!colour_[n].info.known) [[unlikely]] return fail(AmdR600CsStatus::UnknownState, kCbColor0Info + 4 * n);
    if (((colour_[n].info.value >> kCbInfoFormatShift) & kCbInfoFormatMask) != 0) any_surface = true;
  }
  const bool depth_used = (!db_control_.known || (db_control_.value & (kDbZEnable | kDbStencilEnable)) != 0);
  if (depth_used) {
    if (!db_info_.known) [[unlikely]] return fail(AmdR600CsStatus::UnknownState, kDbDepthInfo);
    if ((db_info_.value & kDbInfoFormatMask) != 0) any_surface = true;
  }
  uint32_t samples = 1;
  if (any_surface) {
    if (!aa_config_.known) [[unlikely]] return fail(AmdR600CsStatus::UnknownState, kPaScAaConfig);
    samples = 1u << (aa_config_.value & 3);
  }
  for (uint32_t n = 0; n < 8; ++n) {
    if (((mask >> (4 * n)) & 0xF) != 0 && !check_colour(n, samples)) [[unlikely]] return false;
  }
  if (depth_used && !check_depth(samples)) [[unlikely]] return false;
  return check_streamout();
}

bool Checker::check_colour(uint32_t n, uint32_t samples) {
  const ColourTarget& target = colour_[n];
  const uint32_t reg = kCbColor0Base + 4 * n;
  const uint32_t format = (target.info.value >> kCbInfoFormatShift) & kCbInfoFormatMask;
  if (format == 0) return true;   // COLOR_INVALID: the target is off
  constexpr uint32_t kFormats = sizeof(kColourFormatBytes) / sizeof(kColourFormatBytes[0]);
  if (format >= kFormats || kColourFormatBytes[format] == 0) [[unlikely]] return fail(AmdR600CsStatus::BadFormat, kCbColor0Info + 4 * n);
  if (target.base.buffer == nullptr || !target.size.known || !target.view.known) [[unlikely]] {
    return fail(AmdR600CsStatus::UnknownState, reg);
  }
  AmdR600SurfaceCheck check;
  if (!array_mode_from_field((target.info.value >> kCbInfoArrayModeShift) & 0xF, &check.mode)) [[unlikely]] {
    return fail(AmdR600CsStatus::BadSurface, reg);
  }
  check.bpe = kColourFormatBytes[format];
  check.samples = samples;
  check.pitch = ((target.size.value & 0x3FF) + 1) * 8;
  const uint64_t slice = uint64_t{((target.size.value >> 10) & 0xFFFFF) + 1} * 64;
  check.height = static_cast<uint32_t>(slice / check.pitch);
  check.slices = ((target.view.value >> 13) & 0x7FF) + 1;
  check.offset = target.base.offset();
  check.buffer_bytes = target.base.buffer->bytes;
  if (check_surface(check, tiling_) != AmdR600SurfaceStatus::Ok) [[unlikely]] return fail(AmdR600CsStatus::BadSurface, reg);

  // 9.5 metadata the tile mode switches on: CMASK at TILE (CLEAR_ENABLE, FRAG_ENABLE), FMASK at FRAG (FRAG_ENABLE).
  const uint32_t tile_mode = (target.info.value >> kCbInfoTileModeShift) & 3;
  if (tile_mode >= 1) {
    if (target.tile.buffer == nullptr) [[unlikely]] return fail(AmdR600CsStatus::UnknownState, kCbColor0Tile + 4 * n);
    AmdR600Cmask cmask;
    if (!cmask_layout(check.pitch, check.height, check.slices, tiling_, &cmask)) [[unlikely]] {
      return fail(AmdR600CsStatus::BadSurface, kCbColor0Tile + 4 * n);
    }
    const uint64_t offset = target.tile.offset(), bytes = target.tile.buffer->bytes;
    if (offset > bytes || cmask.bytes > bytes - offset) [[unlikely]] return fail(AmdR600CsStatus::BadSurface, kCbColor0Tile + 4 * n);
  }
  if (tile_mode == 2) {
    if (target.frag.buffer == nullptr) [[unlikely]] return fail(AmdR600CsStatus::UnknownState, kCbColor0Frag + 4 * n);
    if (samples < 2) [[unlikely]] return fail(AmdR600CsStatus::BadSurface, kCbColor0Frag + 4 * n);
    AmdR600Fmask fmask;
    if (!fmask_layout(check.pitch, check.height, check.slices, samples, tiling_, &fmask)) [[unlikely]] {
      return fail(AmdR600CsStatus::BadSurface, kCbColor0Frag + 4 * n);
    }
    const uint64_t offset = target.frag.offset(), bytes = target.frag.buffer->bytes;
    if (offset > bytes || fmask.bytes > bytes - offset) [[unlikely]] return fail(AmdR600CsStatus::BadSurface, kCbColor0Frag + 4 * n);
  }
  return true;
}

bool Checker::check_depth(uint32_t samples) {
  const uint32_t format = db_info_.value & kDbInfoFormatMask;
  if (format == 0) return true;   // DEPTH_INVALID: no depth buffer
  if (db_base_.buffer == nullptr || !db_size_.known || !db_view_.known) [[unlikely]] return fail(AmdR600CsStatus::UnknownState, kDbDepthBase);
  AmdR600SurfaceCheck check;
  if (!array_mode_from_field((db_info_.value >> kDbInfoArrayModeShift) & 0xF, &check.mode)) [[unlikely]] {
    return fail(AmdR600CsStatus::BadSurface, kDbDepthInfo);
  }
  check.bpe = kDepthFormatBytes[format];
  check.samples = samples;
  check.pitch = ((db_size_.value & 0x3FF) + 1) * 8;
  const uint64_t slice = uint64_t{((db_size_.value >> 10) & 0xFFFFF) + 1} * 64;
  check.height = static_cast<uint32_t>(slice / check.pitch);
  check.slices = ((db_view_.value >> 13) & 0x7FF) + 1;
  check.offset = db_base_.offset();
  check.buffer_bytes = db_base_.buffer->bytes;
  if (check_surface(check, tiling_) != AmdR600SurfaceStatus::Ok) [[unlikely]] return fail(AmdR600CsStatus::BadSurface, kDbDepthBase);
  if (db_info_.value & kDbInfoTileSurfaceEnable) {
    if (db_htile_.buffer == nullptr) [[unlikely]] return fail(AmdR600CsStatus::UnknownState, kDbHtileDataBase);
    AmdR600Htile htile;
    if (!htile_layout(check.pitch, check.height, check.slices, !chip_.r7xx(), tiling_, &htile)) [[unlikely]] {
      return fail(AmdR600CsStatus::BadSurface, kDbHtileDataBase);
    }
    const uint64_t offset = db_htile_.offset(), bytes = db_htile_.buffer->bytes;
    if (offset > bytes || htile.bytes > bytes - offset) [[unlikely]] return fail(AmdR600CsStatus::BadSurface, kDbHtileDataBase);
  }
  return true;
}

bool Checker::check_streamout() {
  if (so_enable_.known && (so_enable_.value & 1) == 0) return true;
  if (!so_buffer_enable_.known) [[unlikely]] return fail(AmdR600CsStatus::UnknownState, kVgtStrmoutBufferEn);
  for (uint32_t n = 0; n < 4; ++n) {
    if ((so_buffer_enable_.value & (1u << n)) == 0) continue;
    const uint32_t reg = kVgtStrmoutBufferBase_0 + 16 * n;
    if (so_base_[n].buffer == nullptr || !so_size_[n].known) [[unlikely]] return fail(AmdR600CsStatus::UnknownState, reg);
    // VGT_STRMOUT_BUFFER_SIZE_n is (offset + size) in words from the base (11.12).
    const uint64_t bytes = uint64_t{so_size_[n].value} * 4, offset = so_base_[n].offset(), total = so_base_[n].buffer->bytes;
    if (offset > total || bytes > total - offset) [[unlikely]] return fail(AmdR600CsStatus::BadSurface, reg);
  }
  return true;
}

}  // namespace

const char* cs_status_name(AmdR600CsStatus status) {
  switch (status) {
    case AmdR600CsStatus::Ok: return "ok";
    case AmdR600CsStatus::Truncated: return "truncated packet";
    case AmdR600CsStatus::BadPacket: return "packet not allowed";
    case AmdR600CsStatus::BadCount: return "bad payload count";
    case AmdR600CsStatus::NotOnThisChip: return "packet not on this chip";
    case AmdR600CsStatus::ForbiddenRegister: return "forbidden register";
    case AmdR600CsStatus::BadRange: return "register range outside its space";
    case AmdR600CsStatus::NoRelocation: return "missing relocation";
    case AmdR600CsStatus::OutOfBounds: return "access outside its buffer";
    case AmdR600CsStatus::BadAlignment: return "misaligned address";
    case AmdR600CsStatus::BadFormat: return "format without element size";
    case AmdR600CsStatus::BadSurface: return "surface does not fit its buffer";
    case AmdR600CsStatus::UnknownState: return "draw depends on state not set in this stream";
    case AmdR600CsStatus::BadVline: return "bad scan-line wait";
  }
  return "unknown";
}

AmdR600CsResult check_cs_stream(const AmdR600Chip& chip, const AmdR600Tiling& tiling, ArrayView<uint32_t> ib,
                                ArrayView<const AmdR600CsRelocation> relocations, const AmdR600CsOptions& options) {
  if (!tiling.valid()) [[unlikely]] {
    AmdR600CsResult result;
    result.status = AmdR600CsStatus::BadSurface;
    return result;
  }
  Checker checker(chip, tiling, ib, relocations, options);
  return checker.run();
}

bool cs_register_safe(uint32_t offset) {
  if ((offset & 3) != 0 || (offset >> 7) >= kSafeRegisterWords) return false;
  return ((kSafeBitmap[offset >> 7] >> ((offset >> 2) & 31)) & 1) == 0;
}

bool cs_register_checked(uint32_t offset) {
  for (uint32_t reg : kCheckedRegisters) {
    if (reg == offset) return true;
  }
  return false;
}

uint32_t cs_safe_register_count() { return kSafeRegisterCount; }
uint32_t cs_checked_register_count() { return kCheckedRegisterCount; }

}  // namespace hardware::amd_r600
