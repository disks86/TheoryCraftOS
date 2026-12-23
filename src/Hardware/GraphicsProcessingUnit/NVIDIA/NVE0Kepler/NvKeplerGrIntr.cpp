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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrIntr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerRegisters.hpp"

namespace hardware::nv_kepler {

namespace {

constexpr uint32_t kClear = 0xc0000000u;

struct Code {
  uint8_t code;
  const char* name;
};

constexpr Code kDataErrors[] = {
    {0x03, "INVALID_OPERATION"}, {0x04, "INVALID_VALUE"}, {0x05, "INVALID_ENUM"}, {0x08, "INVALID_OBJECT"},
    {0x09, "READ_ONLY_OBJECT"}, {0x0a, "SUPERVISOR_OBJECT"}, {0x0b, "INVALID_ADDRESS_ALIGNMENT"}, {0x0c, "INVALID_BITFIELD"},
    {0x0d, "BEGIN_END_ACTIVE"}, {0x0e, "SEMANTIC_COLOR_BACK_OVER_LIMIT"}, {0x0f, "VIEWPORT_ID_NEEDS_GP"}, {0x10, "RT_DOUBLE_BIND"},
    {0x11, "RT_TYPES_MISMATCH"}, {0x12, "RT_LINEAR_WITH_ZETA"}, {0x15, "FP_TOO_FEW_REGS"}, {0x16, "ZETA_FORMAT_CSAA_MISMATCH"},
    {0x17, "RT_LINEAR_WITH_MSAA"}, {0x18, "FP_INTERPOLANT_START_OVER_LIMIT"}, {0x19, "SEMANTIC_LAYER_OVER_LIMIT"},
    {0x1a, "RT_INVALID_ALIGNMENT"}, {0x1b, "SAMPLER_OVER_LIMIT"}, {0x1c, "TEXTURE_OVER_LIMIT"}, {0x1e, "GP_TOO_MANY_OUTPUTS"},
    {0x1f, "RT_BPP128_WITH_MS8"}, {0x21, "Z_OUT_OF_BOUNDS"}, {0x23, "XY_OUT_OF_BOUNDS"}, {0x24, "VP_ZERO_INPUTS"},
    {0x27, "CP_MORE_PARAMS_THAN_SHARED"}, {0x28, "CP_NO_REG_SPACE_STRIPED"}, {0x29, "CP_NO_REG_SPACE_PACKED"},
    {0x2a, "CP_NOT_ENOUGH_WARPS"}, {0x2b, "CP_BLOCK_SIZE_MISMATCH"}, {0x2c, "CP_NOT_ENOUGH_LOCAL_WARPS"},
    {0x2d, "CP_NOT_ENOUGH_STACK_WARPS"}, {0x2e, "CP_NO_BLOCKDIM_LATCH"}, {0x31, "ENG2D_FORMAT_MISMATCH"},
    {0x3f, "PRIMITIVE_ID_NEEDS_GP"}, {0x44, "SEMANTIC_VIEWPORT_OVER_LIMIT"}, {0x45, "SEMANTIC_COLOR_FRONT_OVER_LIMIT"},
    {0x46, "LAYER_ID_NEEDS_GP"}, {0x47, "SEMANTIC_CLIP_OVER_LIMIT"}, {0x48, "SEMANTIC_PTSZ_OVER_LIMIT"},
};

constexpr const char* kWarpErrors[] = {
    nullptr, "STACK_ERROR", "API_STACK_ERROR", "RET_EMPTY_STACK_ERROR", "PC_WRAP", "MISALIGNED_PC", "PC_OVERFLOW",
    "MISALIGNED_IMMC_ADDR", "MISALIGNED_REG", "ILLEGAL_INSTR_ENCODING", "ILLEGAL_SPH_INSTR_COMBO", "ILLEGAL_INSTR_PARAM",
    "INVALID_CONST_ADDR", "OOR_REG", "OOR_ADDR", "MISALIGNED_ADDR", "INVALID_ADDR_SPACE", "ILLEGAL_INSTR_PARAM2",
    "INVALID_CONST_ADDR_LDC", "GEOMETRY_SM_ERROR", "DIVERGENT", "WARP_EXIT",
};

// The front-end trap units of 14.4 that are cleared through one status register.
struct FrontEnd {
  uint32_t bit, status, clear, mask;
};
constexpr FrontEnd kFrontEnds[] = {
    {kGrTrapDispatch, 0x404000, kClear, 0x3fffffff}, {kGrTrapM2mf, 0x404600, kClear, 0xffffffff},
    {kGrTrapCcache, 0x408030, kClear, 0xffffffff},   {kGrTrapShader, 0x405840, kClear, 0xffffffff},
    {kGrTrapUnk6, 0x40601c, kClear, 0xffffffff},     {kGrTrapMacro, 0x404490, kClear, 0xffffffff},
    {kGrTrapSked, 0x407020, 0x40000000, 0x3fffffff},
};

// The TPC sub-units with one clear register (bit of TPC 0x508, register); bit 1 is the SM.
struct TpcUnit {
  uint8_t bit;
  uint32_t offset;
};
constexpr TpcUnit kTpcUnits[] = {{0, 0x224}, {2, 0x084}, {3, 0x48c}, {4, 0x430}};

NvKeplerGrEvent* add(NvKeplerGrIntr* out, NvKeplerGrEventKind kind) {
  if (out->count >= kNvKeplerMaxGrEvents) [[unlikely]] {
    out->truncated = true;
    return nullptr;
  }
  NvKeplerGrEvent* e = &out->events[out->count++];
  *e = NvKeplerGrEvent{};
  e->kind = kind;
  return e;
}

void record(NvKeplerGrIntr* out, NvKeplerGrEventKind kind, uint8_t gpc, uint8_t tpc, uint8_t unit, uint32_t status, uint32_t d0 = 0,
            uint32_t d1 = 0, uint32_t d2 = 0) {
  NvKeplerGrEvent* e = add(out, kind);
  if (!e) [[unlikely]] return;
  e->gpc = gpc;
  e->tpc = tpc;
  e->unit = unit;
  e->status = status;
  e->detail[0] = d0;
  e->detail[1] = d1;
  e->detail[2] = d2;
}

void tpc_trap(driver::IRegisterSpace& bar0, uint32_t g, uint32_t t, NvKeplerGrIntr* out) {
  const uint32_t status = bar0.read32(nvk_tpc(g, t, 0x508));
  for (const TpcUnit& u : kTpcUnits) {
    if ((status & (1u << u.bit)) == 0) continue;
    record(out, NvKeplerGrEventKind::TpcTrap, static_cast<uint8_t>(g), static_cast<uint8_t>(t), u.bit, bar0.read32(nvk_tpc(g, t, u.offset)));
    bar0.write32(nvk_tpc(g, t, u.offset), kClear);
  }
  if (status & 0x2) {
    const uint32_t warp = bar0.read32(nvk_tpc(g, t, 0x648)) & 0xffff;
    const uint32_t global = bar0.read32(nvk_tpc(g, t, 0x650));
    record(out, NvKeplerGrEventKind::SmTrap, static_cast<uint8_t>(g), static_cast<uint8_t>(t), 1, warp, global);
    bar0.write32(nvk_tpc(g, t, 0x648), 0);
    bar0.write32(nvk_tpc(g, t, 0x650), global);
  }
}

void gpc_trap(driver::IRegisterSpace& bar0, const NvKeplerGrTopology& topology, uint32_t g, NvKeplerGrIntr* out) {
  const uint32_t status = bar0.read32(nvk_gpc(g, 0x2c90));
  uint32_t known = 0;
  if (status & 0x1) {
    const uint32_t rop = bar0.read32(nvk_gpc(g, 0x420)) & 0x3fffffff;
    record(out, NvKeplerGrEventKind::GpcTrap, static_cast<uint8_t>(g), 0, 0, rop, bar0.read32(nvk_gpc(g, 0x434)),
           bar0.read32(nvk_gpc(g, 0x438)), bar0.read32(nvk_gpc(g, 0x43c)));
    bar0.write32(nvk_gpc(g, 0x420), kClear);
    bar0.write32(nvk_gpc(g, 0x2c90), 0x1);
    known |= 0x1;
  }
  static constexpr uint32_t kUnits[3] = {0x900, 0x1028, 0x824};
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t bit = 2u << i;
    if ((status & bit) == 0) continue;
    record(out, NvKeplerGrEventKind::GpcTrap, static_cast<uint8_t>(g), 0, static_cast<uint8_t>(i + 1), bar0.read32(nvk_gpc(g, kUnits[i])));
    bar0.write32(nvk_gpc(g, kUnits[i]), kClear);
    bar0.write32(nvk_gpc(g, 0x2c90), bit);
    known |= bit;
  }
  for (uint32_t t = 0; t < topology.tpcs[g] && t < 16; ++t) {
    const uint32_t bit = 1u << (16 + t);
    if ((status & bit) == 0) continue;
    tpc_trap(bar0, g, t, out);
    bar0.write32(nvk_gpc(g, 0x2c90), bit);
    known |= bit;
  }
  if (status & ~known) {
    record(out, NvKeplerGrEventKind::Unknown, static_cast<uint8_t>(g), 0, 2, status & ~known);
    bar0.write32(nvk_gpc(g, 0x2c90), status & ~known);
  }
}

void traps(driver::IRegisterSpace& bar0, const NvKeplerGrTopology& topology, NvKeplerGrIntr* out) {
  uint32_t trap = bar0.read32(reg::kGrTrap);
  for (const FrontEnd& u : kFrontEnds) {
    if ((trap & u.bit) == 0) continue;
    const uint32_t status = bar0.read32(u.status) & u.mask;
    const uint32_t pc = u.bit == kGrTrapMacro ? bar0.read32(0x404494) : 0;
    const uint32_t opcode = u.bit == kGrTrapMacro ? bar0.read32(0x40449c) : 0;
    record(out, NvKeplerGrEventKind::FrontEndTrap, 0, 0, static_cast<uint8_t>(__builtin_ctz(u.bit)), status, pc, opcode);
    bar0.write32(u.status, u.clear);
    bar0.write32(reg::kGrTrap, u.bit);
    trap &= ~u.bit;
  }
  if (trap & kGrTrapGpc) {
    const uint32_t gpcs = bar0.read32(reg::kGrTrapGpc);
    for (uint32_t g = 0; g < topology.gpcs; ++g) {
      if ((gpcs & (1u << g)) == 0) continue;
      gpc_trap(bar0, topology, g, out);
      bar0.write32(reg::kGrTrapGpc, 1u << g);
    }
    bar0.write32(reg::kGrTrap, kGrTrapGpc);
    trap &= ~kGrTrapGpc;
  }
  if (trap & kGrTrapRop) {
    for (uint32_t r = 0; r < topology.rops; ++r) {
      const uint32_t zrop = bar0.read32(nvk_rop(r, 0x070));
      const uint32_t crop = bar0.read32(nvk_rop(r, 0x144));
      record(out, NvKeplerGrEventKind::RopTrap, 0, 0, static_cast<uint8_t>(r), zrop, crop);
      bar0.write32(nvk_rop(r, 0x070), kClear);
      bar0.write32(nvk_rop(r, 0x144), kClear);
    }
    bar0.write32(reg::kGrTrap, kGrTrapRop);
    trap &= ~kGrTrapRop;
  }
  if (trap) {
    record(out, NvKeplerGrEventKind::Unknown, 0, 0, 1, trap);
    bar0.write32(reg::kGrTrap, trap);
  }
}

void fecs(driver::IRegisterSpace& bar0, bool nvidia_firmware, NvKeplerGrIntr* out) {
  const uint32_t status = bar0.read32(reg::kGrFecsExceptionStatus);
  uint32_t code = 0, klass = 0, method = 0, data = 0;
  if (!nvidia_firmware && (status & 0x1)) {
    code = bar0.read32(reg::kGrFecsMailboxStatus);
    if (code == 3) {
      klass = bar0.read32(reg::kGrFecsMethodClass);
      method = bar0.read32(reg::kGrFecsMethodAddress);
      data = bar0.read32(reg::kGrFecsMethodData);
    }
  }
  if (!nvidia_firmware && (status & 0x00080000u)) out->fecs_watchdog = true;
  out->fecs_method_data = data;
  record(out, NvKeplerGrEventKind::Fecs, 0, 0, 0, status, code, klass, method);
  bar0.write32(reg::kGrFecsExceptionAck, status);
}

}  // namespace

bool nvk_gr_software_method(driver::IRegisterSpace& bar0, uint32_t class_id, uint32_t method, uint32_t data) {
  const uint32_t low = class_id & 0xff;
  // The same offset in the 3D (0xa097/0xa197) and compute (0xa0c0/0xa1c0) classes.
  static_assert(mthd::a097::kSetShaderExceptions == mthd::a0c0::kSetShaderExceptions);
  if ((low != (mthd::a097::kClass & 0xff) && low != (mthd::a0c0::kClass & 0xff)) || method != mthd::a097::kSetShaderExceptions) return false;
  const uint32_t value = data != 0 ? 0xffffffffu : 0;
  bar0.write32(0x419e44, value);
  bar0.write32(0x419e4c, value);
  return true;
}

NvKeplerStatus nvk_gr_intr(driver::IRegisterSpace& bar0, const NvKeplerGrTopology& topology, bool nvidia_firmware, NvKeplerGrIntr* out) {
  if (!out) [[unlikely]] return NvKeplerStatus::BadArgument;
  *out = NvKeplerGrIntr{};
  const uint32_t stat = bar0.read32(reg::kGrIntr);
  if (stat == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
  out->status = stat;
  if (stat == 0) return NvKeplerStatus::Ok;
  const uint32_t trapped = bar0.read32(reg::kGrTrappedAddress);
  out->subchannel = (trapped >> 16) & 7;
  out->method = trapped & 0x3ffc;
  out->data = bar0.read32(reg::kGrTrappedData);
  out->class_id = out->subchannel < 4 ? bar0.read32(reg::kGrSubchannelClass + out->subchannel * 4) : 0;
  out->instance = bar0.read32(reg::kGrCurrentChannel) & 0x0fffffff;
  uint32_t left = stat;
  if (left & kGrIntrNotify) {
    bar0.write32(reg::kGrIntr, kGrIntrNotify);
    left &= ~kGrIntrNotify;
  }
  if (left & kGrIntrIllegalMthd) {
    out->software_method = nvk_gr_software_method(bar0, out->class_id, out->method, out->data);
    if (!out->software_method) record(out, NvKeplerGrEventKind::IllegalMethod, 0, 0, 0, out->method, out->class_id, out->data);
    bar0.write32(reg::kGrIntr, kGrIntrIllegalMthd);
    left &= ~kGrIntrIllegalMthd;
  }
  if (left & kGrIntrIllegalClass) {
    record(out, NvKeplerGrEventKind::IllegalClass, 0, 0, 0, out->class_id, out->method, out->data);
    bar0.write32(reg::kGrIntr, kGrIntrIllegalClass);
    left &= ~kGrIntrIllegalClass;
  }
  if (left & kGrIntrFecs) {
    fecs(bar0, nvidia_firmware, out);
    bar0.write32(reg::kGrIntr, kGrIntrFecs);
    left &= ~kGrIntrFecs;
  }
  if (left & kGrIntrDataError) {
    record(out, NvKeplerGrEventKind::DataError, 0, 0, 0, bar0.read32(reg::kGrDataError));
    bar0.write32(reg::kGrIntr, kGrIntrDataError);
    left &= ~kGrIntrDataError;
  }
  if (left & kGrIntrTrap) {
    traps(bar0, topology, out);
    bar0.write32(reg::kGrIntr, kGrIntrTrap);
    left &= ~kGrIntrTrap;
  }
  if (left) {
    // Bits 14.4 gives no handler for: reported and acknowledged, so that they cannot hold the line.
    record(out, NvKeplerGrEventKind::Unknown, 0, 0, 0, left);
    bar0.write32(reg::kGrIntr, left);
  }
  bar0.write32(reg::kGrFifoAccess, reg::kGrFifoAccessOn);
  return NvKeplerStatus::Ok;
}

const char* nvk_gr_data_error_name(uint32_t code) {
  for (const Code& c : kDataErrors)
    if (c.code == code) return c.name;
  return nullptr;
}

const char* nvk_sm_warp_error_name(uint32_t code) {
  return code < sizeof(kWarpErrors) / sizeof(kWarpErrors[0]) ? kWarpErrors[code] : nullptr;
}

const char* nvk_sm_global_error_name(uint32_t bit) {
  switch (bit) {
    case 0x1: return "SM_TO_SM_FAULT";
    case 0x2: return "L1_ERROR";
    case 0x4: return "MULTIPLE_WARP_ERRORS";
    case 0x8: return "PHYSICAL_STACK_OVERFLOW";
    case 0x10: return "BPT_INT";
    case 0x20: return "BPT_PAUSE";
    case 0x40: return "SINGLE_STEP_COMPLETE";
    case 0x20000000: return "ECC_SEC_ERROR";
    case 0x40000000: return "ECC_DED_ERROR";
    case 0x80000000: return "TIMEOUT";
    default: return nullptr;
  }
}

const char* nvk_gr_trap_name(uint32_t bit) {
  switch (bit) {
    case kGrTrapDispatch: return "DISPATCH";
    case kGrTrapM2mf: return "M2MF";
    case kGrTrapCcache: return "CCACHE";
    case kGrTrapShader: return "SHADER";
    case kGrTrapUnk6: return "UNK6";
    case kGrTrapMacro: return "MACRO";
    case kGrTrapSked: return "SKED";
    case kGrTrapGpc: return "GPC";
    case kGrTrapRop: return "ROP";
    default: return nullptr;
  }
}

}  // namespace hardware::nv_kepler
