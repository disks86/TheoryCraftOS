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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenVmCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
using amd_radeon::CsError;
using amd_radeon::CsPacket;
using amd_radeon::CsPacketType;
using namespace vm_check;

// 10.7: the config registers user streams may write, in the order of the document's list sorted by offset. The 30 border-colour
// registers (6 stages x 5 registers, 0x14 apart from 0xA400) are appended by the builder below.
constexpr uint32_t kListed[] = {
    0x802C,   // GRBM_GFX_INDEX
    0x8040,   // WAIT_UNTIL
    0x84FC,   // CP_STRMOUT_CNTL
    0x85F0, 0x85F4,                                   // CP_COHER_CNTL, CP_COHER_SIZE
    0x88B0, 0x88C4, 0x88D4,                           // VGT_VTX_VECT_EJECT_REG, VGT_CACHE_INVALIDATION, VGT_GS_VERTEX_REUSE
    0x8958, 0x895C, 0x8970, 0x8974,                   // VGT_PRIMITIVE_TYPE, VGT_INDEX_TYPE, VGT_NUM_INDICES, VGT_NUM_INSTANCES
    0x8988,                                           // VGT_TF_RING_SIZE
    0x8990, 0x8994, 0x8998, 0x899C, 0x89A0, 0x89A4,   // VGT_COMPUTE_DIM_X/Y/Z, VGT_COMPUTE_START_X/Y/Z
    0x89A8, 0x89AC,                                   // VGT_COMPUTE_INDEX, VGT_COMPUTE_THREAD_GROUP_SIZE
    0x89B0, 0x89B4,                                   // VGT_HS_OFFCHIP_PARAM, VGT_OFFCHIP_LDS_BASE (Cayman)
    0x8A14, 0x8A60, 0x8B10, 0x8BF0,                   // PA_CL_ENHANCE, PA_SU_LINE_STIPPLE_VALUE, PA_SC_LINE_STIPPLE_STATE, PA_SC_ENHANCE
    0x8C00, 0x8C04, 0x8C10, 0x8C14,                   // SQ_CONFIG, SQ_GPR_RESOURCE_MGMT_1, SQ_GLOBAL_GPR_RESOURCE_MGMT_1/2
    0x8C40, 0x8C44, 0x8C48, 0x8C4C, 0x8C50, 0x8C54,   // SQ_ESGS/GSVS/ESTMP_RING_BASE/SIZE
    0x8C58, 0x8C5C, 0x8C60, 0x8C64, 0x8C68, 0x8C6C,   // SQ_GSTMP/VSTMP/PSTMP_RING_BASE/SIZE
    0x8D8C, 0x8D94, 0x8DF8,                           // SQ_DYN_GPR_CNTL_PS_FLUSH_REQ, SQ_DYN_GPR_SIMD_LOCK_EN, SQ_CONST_MEM_BASE
    0x8E10, 0x8E14, 0x8E18, 0x8E1C,                   // SQ_LSTMP/HSTMP_RING_BASE/SIZE
    0x8E20, 0x8E24, 0x8E28,                           // SQ_STATIC_THREAD_MGMT_1/2/3
    0x8E48,                                           // SQ_EX_ALLOC_TABLE_SLOTS (Cayman)
    0x9100, 0x913C, 0x9508,                           // SPI_CONFIG_CNTL, SPI_CONFIG_CNTL_1, TA_CNTL_AUX
    0x9830, 0x9834, 0x9838, 0x983C, 0x9854,           // DB_DEBUG .. DB_DEBUG4, DB_WATERMARKS
};
constexpr uint32_t kBorderColourBase = 0xA400, kBorderColourStages = 6, kBorderColourRegisters = 5;
constexpr uint32_t kListedCount = sizeof(kListed) / sizeof(kListed[0]);
static_assert(kListedCount + kBorderColourStages * kBorderColourRegisters == kWhitelistCount);

struct Whitelist {
  uint32_t list[kWhitelistCount] = {};
  // One bit per config dword 0x8000 .. 0xABFF (2816 bits): the hot test, a load and a shift.
  uint64_t bits[(kConfigEnd - kConfigStart) / 4 / 64] = {};
};
constexpr Whitelist build_whitelist() {
  Whitelist w;
  uint32_t n = 0;
  for (uint32_t reg : kListed) w.list[n++] = reg;
  for (uint32_t i = 0; i < kBorderColourStages * kBorderColourRegisters; ++i) w.list[n++] = kBorderColourBase + 4 * i;
  for (uint32_t reg : w.list) {
    const uint32_t dword = (reg - kConfigStart) / 4;
    w.bits[dword / 64] |= uint64_t{1} << (dword % 64);
  }
  return w;
}
constexpr Whitelist kWhitelist = build_whitelist();

constexpr bool sorted_in_range() {
  for (uint32_t i = 0; i < kWhitelistCount; ++i) {
    if (kWhitelist.list[i] < kConfigStart || kWhitelist.list[i] >= kConfigEnd || (kWhitelist.list[i] & 3) != 0) return false;
    if (i > 0 && kWhitelist.list[i] <= kWhitelist.list[i - 1]) return false;
  }
  return true;
}
static_assert(sorted_in_range(), "the whitelist must be sorted, dword aligned and inside the config range");

VmCheckResult refuse(VmCheckReason reason, uint32_t word, uint32_t reg = 0) {
  VmCheckResult r;
  r.error = CsError::Invalid;
  r.reason = reason;
  r.word = word;
  r.reg = reg;
  return r;
}

// Every register of [start, start + 4 * count) valid, with the 32-bit wrap of the kernel's arithmetic (a range that wraps reaches
// register 0, which is not valid). Only the part below 0x28000 needs a look, so at most 0xA000 registers are tested.
bool vm_range_valid(uint32_t start, uint64_t count, uint32_t* bad) {
  const uint64_t end = uint64_t{start} + 4 * count;
  if (end > (uint64_t{1} << 32)) [[unlikely]] {
    *bad = 0;
    return false;
  }
  const uint64_t check_end = end < kContextStart ? end : kContextStart;
  for (uint64_t reg = start; reg < check_end; reg += 4) {
    if (!vm_register_valid(static_cast<uint32_t>(reg))) [[unlikely]] {
      *bad = static_cast<uint32_t>(reg);
      return false;
    }
  }
  return true;
}

// Body dword `n` (1-based, as the document counts them) of a packet; false when the packet is shorter.
bool body(ArrayView<const uint32_t> ib, const CsPacket& p, uint32_t n, uint32_t* out) {
  if (n >= p.words) [[unlikely]] return false;
  return ib.try_get(p.index + n, out);
}

// The opcodes accepted without inspection: a 256-bit set.
struct OpcodeSet {
  uint64_t bits[4] = {};
};
constexpr OpcodeSet build_accepted() {
  constexpr uint32_t kAccepted[] = {
      eg::kPacket3Nop, eg::kPacket3ClearState, eg::kPacket3IndexBufferSize, eg::kPacket3DispatchDirect, eg::kPacket3DispatchIndirect,
      eg::kPacket3ModeControl, eg::kPacket3SetPredication, eg::kPacket3CondExec, eg::kPacket3PredExec, eg::kPacket3DrawIndirect,
      eg::kPacket3DrawIndexIndirect, eg::kPacket3IndexBase, eg::kPacket3DrawIndex2, eg::kPacket3ContextControl,
      eg::kPacket3DrawIndexOffset, eg::kPacket3IndexType, eg::kPacket3DrawIndex, eg::kPacket3DrawIndexAuto, eg::kPacket3DrawIndexImmd,
      eg::kPacket3NumInstances, eg::kPacket3DrawIndexMultiAuto, eg::kPacket3StrmoutBufferUpdate, eg::kPacket3DrawIndexOffset2,
      eg::kPacket3DrawIndexMultiElement, eg::kPacket3MpegIndex, eg::kPacket3WaitRegMem, eg::kPacket3MemWrite, eg::kPacket3PfpSyncMe,
      eg::kPacket3SurfaceSync, eg::kPacket3EventWrite, eg::kPacket3EventWriteEop, eg::kPacket3EventWriteEos,
      eg::kPacket3SetContextReg, eg::kPacket3SetBoolConst, eg::kPacket3SetLoopConst, eg::kPacket3SetResource, eg::kPacket3SetSampler,
      eg::kPacket3SetCtlConst, eg::kPacket3SetResourceOffset, eg::kPacket3SetContextRegIndirect, eg::kPacket3SetResourceIndirect,
      kOpDeallocState,
  };
  OpcodeSet s;
  for (uint32_t op : kAccepted) s.bits[op / 64] |= uint64_t{1} << (op % 64);
  return s;
}
constexpr OpcodeSet kAcceptedOpcodes = build_accepted();
bool accepted_without_inspection(uint32_t opcode) { return ((kAcceptedOpcodes.bits[(opcode >> 6) & 3] >> (opcode & 63)) & 1) != 0; }

VmCheckResult check_register(uint32_t reg, uint32_t word) {
  if (!vm_register_valid(reg)) [[unlikely]] return refuse(VmCheckReason::Register, word, reg);
  return {};
}

VmCheckResult check_cond_write(ArrayView<const uint32_t> ib, const CsPacket& p) {
  uint32_t control = 0;
  if (!body(ib, p, 1, &control)) [[unlikely]] return refuse(VmCheckReason::Truncated, p.index);
  if ((control & (1u << 4)) == 0) {   // the poll target is a register
    uint32_t poll = 0;
    if (!body(ib, p, 2, &poll)) [[unlikely]] return refuse(VmCheckReason::Truncated, p.index);
    const VmCheckResult r = check_register(poll * 4, p.index);
    if (!r.ok()) [[unlikely]] return r;
  }
  if ((control & (1u << 8)) == 0) {   // the write target is a register
    uint32_t target = 0;
    if (!body(ib, p, 6, &target)) [[unlikely]] return refuse(VmCheckReason::Truncated, p.index);
    return check_register(target * 4, p.index);
  }
  return {};
}

VmCheckResult check_copy_dw(ArrayView<const uint32_t> ib, const CsPacket& p) {
  uint32_t control = 0;
  if (!body(ib, p, 1, &control)) [[unlikely]] return refuse(VmCheckReason::Truncated, p.index);
  if ((control & (1u << 1)) == 0) return {};   // the destination is memory
  uint32_t target = 0;
  if (!body(ib, p, 4, &target)) [[unlikely]] return refuse(VmCheckReason::Truncated, p.index);
  return check_register(target * 4, p.index);
}

VmCheckResult check_set_config_reg(ArrayView<const uint32_t> ib, const CsPacket& p) {
  uint32_t offset = 0;
  if (!body(ib, p, 1, &offset)) [[unlikely]] return refuse(VmCheckReason::Truncated, p.index);
  // The registers written are the payload after the offset dword: `count` of them.
  const uint64_t start = uint64_t{offset} * 4 + kConfigStart;
  const uint64_t end = start + uint64_t{p.count} * 4;   // one past the last register
  if (p.count == 0 || start >= kConfigEnd || end > kConfigEnd) [[unlikely]] return refuse(VmCheckReason::ConfigRange, p.index);
  for (uint64_t reg = start; reg < end; reg += 4) {
    const VmCheckResult r = check_register(static_cast<uint32_t>(reg), p.index);
    if (!r.ok()) [[unlikely]] return r;
  }
  return {};
}

VmCheckResult check_cp_dma(ArrayView<const uint32_t> ib, const CsPacket& p) {
  uint32_t src_low = 0, info = 0, dst_low = 0, command = 0;
  if (!body(ib, p, 1, &src_low) || !body(ib, p, 2, &info) || !body(ib, p, 3, &dst_low) || !body(ib, p, 5, &command)) [[unlikely]] {
    return refuse(VmCheckReason::Truncated, p.index);
  }
  const uint32_t src_sel = (info >> 29) & 3, dst_sel = (info >> 20) & 3;
  const uint32_t bytes = command & pm4::cp_dma::kByteCountMask;
  const bool sas = (command & pm4::cp_dma::kSas) != 0, das = (command & pm4::cp_dma::kDas) != 0;
  const bool needs_dwords = (src_sel == 1) | (src_sel == 2) | (dst_sel == 1) | sas | das;
  if (needs_dwords && (bytes % 4) != 0) [[unlikely]] return refuse(VmCheckReason::ByteCount, p.index);
  uint32_t bad = 0;
  if (sas && src_sel == 0) {
    // A register source. Without SAIC the kernel walks one register per unit of the byte count (10.7), and so does this.
    const uint32_t start = src_low << 2;
    const uint64_t count = (command & pm4::cp_dma::kSaic) != 0 ? 1 : bytes;
    if (!vm_range_valid(start, count, &bad)) [[unlikely]] return refuse(VmCheckReason::Register, p.index, bad);
  }
  if (das && dst_sel == 0) {
    // A register destination: body dword 3 taken as a byte address.
    const uint64_t count = (command & pm4::cp_dma::kDaic) != 0 ? 1 : bytes;
    if (!vm_range_valid(dst_low, count, &bad)) [[unlikely]] return refuse(VmCheckReason::Register, p.index, bad);
  }
  return {};
}

VmCheckResult check_set_append_cnt(ArrayView<const uint32_t> ib, const CsPacket& p) {
  if (p.count != 2) [[unlikely]] return refuse(VmCheckReason::AppendCount, p.index);
  uint32_t control = 0;
  if (!body(ib, p, 1, &control)) [[unlikely]] return refuse(VmCheckReason::Truncated, p.index);
  const uint32_t target = control >> 16;
  const uint32_t first = (kGdsAppendCount0 - kContextStart) / 4;
  if (target - first >= kGdsAppendCounters) [[unlikely]] return refuse(VmCheckReason::AppendCount, p.index);
  return {};
}

VmCheckResult check_type3(ArrayView<const uint32_t> ib, const CsPacket& p) {
  if (accepted_without_inspection(p.opcode)) return {};
  switch (p.opcode) {
    case eg::kPacket3SetBase: {
      uint32_t value = 0;
      if (!body(ib, p, 1, &value)) [[unlikely]] return refuse(VmCheckReason::Truncated, p.index);
      if (value != 1) [[unlikely]] return refuse(VmCheckReason::SetBase, p.index);
      return {};
    }
    case eg::kPacket3CondWrite: return check_cond_write(ib, p);
    case eg::kPacket3CopyDw: return check_copy_dw(ib, p);
    case eg::kPacket3SetConfigReg: return check_set_config_reg(ib, p);
    case eg::kPacket3CpDma: return check_cp_dma(ib, p);
    case eg::kPacket3SetAppendCnt: return check_set_append_cnt(ib, p);
    default: return refuse(VmCheckReason::Opcode, p.index);
  }
}

}  // namespace

const char* vm_check_reason_name(VmCheckReason reason) {
  switch (reason) {
    case VmCheckReason::None: return "none";
    case VmCheckReason::Truncated: return "truncated packet";
    case VmCheckReason::Type0: return "type-0 packet";
    case VmCheckReason::Type1: return "type-1 packet";
    case VmCheckReason::Opcode: return "opcode not allowed";
    case VmCheckReason::SetBase: return "bad SET_BASE";
    case VmCheckReason::Register: return "register not allowed";
    case VmCheckReason::ConfigRange: return "SET_CONFIG_REG out of range";
    case VmCheckReason::ByteCount: return "CP_DMA byte count not a dword multiple";
    case VmCheckReason::AppendCount: return "bad SET_APPEND_CNT";
    case VmCheckReason::DmaPacket: return "DMA packet not allowed";
  }
  return "unknown";
}

bool vm_register_valid(uint32_t reg) {
  if (reg >= kContextStart) return true;
  const uint32_t offset = reg - kConfigStart;   // wraps for registers below the config range
  if (offset >= kConfigEnd - kConfigStart || (reg & 3) != 0) return false;
  const uint32_t dword = offset / 4;
  return ((kWhitelist.bits[dword / 64] >> (dword % 64)) & 1) != 0;
}

ArrayView<const uint32_t> vm_config_whitelist() { return ArrayView<const uint32_t>(kWhitelist.list, kWhitelistCount); }

VmCheckResult vm_check_gfx_ib(ArrayView<const uint32_t> ib) {
  uint32_t index = 0;
  while (index < ib.size()) {
    const uint32_t type = ib[index] >> 30;
    if (type == 0) [[unlikely]] return refuse(VmCheckReason::Type0, index);
    if (type == 1) [[unlikely]] return refuse(VmCheckReason::Type1, index);
    CsPacket packet;
    if (amd_radeon::cs_parse_packet(ib, index, true, &packet) != CsError::Ok) [[unlikely]] {
      return refuse(VmCheckReason::Truncated, index);
    }
    if (packet.type == CsPacketType::Command) {
      const VmCheckResult r = check_type3(ib, packet);
      if (!r.ok()) [[unlikely]] return r;
    }
    index += packet.words;
  }
  return {};
}

uint32_t vm_dma_packet_words(const AmdEvergreenChip& chip, uint32_t header) {
  const uint32_t cmd = header >> 28, sub = (header >> 20) & 0xFF, count = header & dma::kMaxCount;
  const bool cayman = chip.cayman_path();
  switch (cmd) {
    case dma::kCmdWrite:
      if (sub == 0x00) return count + 3;
      if (sub == 0x08) return count + 7;
      return 0;
    case dma::kCmdCopy:
      switch (sub) {
        case 0x00: case 0x40: return 5;   // L2L dword / byte aligned
        case 0x08: case 0x4C: return 9;   // L2T / T2L, and in tile units
        case 0x41: return cayman ? 9 : 0;    // L2L partial
        case 0x44: return 7;                 // L2L broadcast
        case 0x48: case 0x4B: case 0x4F: return 10;   // L2T frame to field, broadcast, broadcast in tile units
        case 0x49: return cayman ? 12 : 0;   // L2T / T2L partial
        case 0x4D: return cayman ? 13 : 0;   // T2T partial
        default: return 0;
      }
    case dma::kCmdConstantFill: return 4;
    case dma::kCmdNop: return 1;
    default: return 0;
  }
}

VmCheckResult vm_check_dma_ib(const AmdEvergreenChip& chip, ArrayView<const uint32_t> ib) {
  uint32_t index = 0;
  while (index < ib.size()) {
    const uint32_t words = vm_dma_packet_words(chip, ib[index]);
    if (words == 0) [[unlikely]] return refuse(VmCheckReason::DmaPacket, index);
    if (words > ib.size() - index) [[unlikely]] return refuse(VmCheckReason::Truncated, index);
    index += words;
  }
  return {};
}

}  // namespace hardware::amd_evergreen
