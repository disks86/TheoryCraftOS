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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrInterrupt.hpp"

namespace hardware::nv_fermi {
namespace {

constexpr uint32_t kStatusBits = 0x3fffffffu;   // a unit trap status without its enable/reset bits 31:30

// Reads a unit trap status and re-arms it (14.4: every unit trap register is re-armed by writing 0xc0000000).
uint32_t take_trap(driver::IRegisterSpace& bar0, uint32_t address, uint32_t mask) {
  const uint32_t value = bar0.read32(address) & mask;
  bar0.write32(address, reg::kTrapRearm);
  return value;
}

void tpc_trap(driver::IRegisterSpace& bar0, uint32_t g, uint32_t t, NvFermiTpcTrap* out) {
  const uint32_t status = bar0.read32(nvf_tpc_unit(g, t, 0x508));
  out->status = status;
  if (status & (1u << 0)) out->tex = take_trap(bar0, nvf_tpc_unit(g, t, 0x224), kStatusBits);
  if (status & (1u << 1)) {
    // MP: the warp error is cleared by writing 0, the global error by writing back the value read.
    out->mp = true;
    out->mp_warp_error = static_cast<uint16_t>(bar0.read32(nvf_tpc_unit(g, t, 0x648)) & 0xffffu);
    out->mp_global_error = bar0.read32(nvf_tpc_unit(g, t, 0x650));
    bar0.write32(nvf_tpc_unit(g, t, 0x648), 0);
    bar0.write32(nvf_tpc_unit(g, t, 0x650), out->mp_global_error);
  }
  if (status & (1u << 2)) out->poly = take_trap(bar0, nvf_tpc_unit(g, t, 0x084), kStatusBits);
  if (status & (1u << 3)) out->l1c = take_trap(bar0, nvf_tpc_unit(g, t, 0x48c), kStatusBits);
  if (status & (1u << 4)) out->mpc = take_trap(bar0, nvf_tpc_unit(g, t, 0x430), kStatusBits);
  out->unknown = status & ~0x1fu;
}

void gpc_trap(driver::IRegisterSpace& bar0, uint32_t g, uint8_t tpcs, NvFermiGpcTrap* out) {
  const uint32_t address = nvf_gpc_unit(g, 0x2c90);
  const uint32_t status = bar0.read32(address);
  out->status = status;
  if (status & (1u << 0)) {
    out->prop = bar0.read32(nvf_gpc_unit(g, 0x420)) & kStatusBits;
    const uint32_t xy = bar0.read32(nvf_gpc_unit(g, 0x434));
    out->prop_x = static_cast<uint16_t>(xy & 0xffffu);
    out->prop_y = static_cast<uint16_t>(xy >> 16);
    out->prop_format = static_cast<uint8_t>((bar0.read32(nvf_gpc_unit(g, 0x438)) >> 8) & 0x3fu);
    out->prop_storage_type = static_cast<uint8_t>(bar0.read32(nvf_gpc_unit(g, 0x43c)) & 0xffu);
    bar0.write32(nvf_gpc_unit(g, 0x420), reg::kTrapRearm);
    bar0.write32(address, 1u << 0);
  }
  if (status & (1u << 1)) {
    out->zcull = take_trap(bar0, nvf_gpc_unit(g, 0x900), kStatusBits);
    bar0.write32(address, 1u << 1);
  }
  if (status & (1u << 2)) {
    out->ccache = take_trap(bar0, nvf_gpc_unit(g, 0x1028), kStatusBits);
    bar0.write32(address, 1u << 2);
  }
  if (status & (1u << 3)) {
    out->esetup = take_trap(bar0, nvf_gpc_unit(g, 0x824), kStatusBits);
    bar0.write32(address, 1u << 3);
  }
  for (uint32_t t = 0; t < tpcs; ++t) {
    const uint32_t bit = 0x10000u << t;
    if (!(status & bit)) continue;
    tpc_trap(bar0, g, t, &out->tpc[t]);
    out->tpc_mask = static_cast<uint8_t>(out->tpc_mask | (1u << t));
    bar0.write32(address, bit);
  }
  const uint32_t handled = 0xfu | (uint32_t{out->tpc_mask} << 16);
  out->unknown = status & ~handled;
  if (out->unknown != 0) [[unlikely]] bar0.write32(address, out->unknown);
}

void trap_interrupt(driver::IRegisterSpace& bar0, const NvFermiGrTopology& topology, NvFermiGrTrapReport* out) {
  const uint32_t status = bar0.read32(reg::kGrTrap);
  out->status = status;
  uint32_t handled = 0;
  if (status & kNvfTrapDispatch) {
    out->dispatch = take_trap(bar0, reg::kTrapDispatch, kStatusBits);
    bar0.write32(reg::kGrTrap, kNvfTrapDispatch);
    handled |= kNvfTrapDispatch;
  }
  if (status & kNvfTrapM2mf) {
    out->m2mf = take_trap(bar0, reg::kTrapM2mf, kStatusBits);
    bar0.write32(reg::kGrTrap, kNvfTrapM2mf);
    handled |= kNvfTrapM2mf;
  }
  if (status & kNvfTrapCcache) {
    out->ccache = take_trap(bar0, reg::kTrapCcache, kStatusBits);
    bar0.write32(reg::kGrTrap, kNvfTrapCcache);
    handled |= kNvfTrapCcache;
  }
  if (status & kNvfTrapShader) {
    out->shader = take_trap(bar0, reg::kTrapShader, kStatusBits);
    out->shader_header = out->shader & 0x00ffffffu;
    out->shader_stage = static_cast<uint8_t>((out->shader >> 24) & 0x3fu);
    bar0.write32(reg::kGrTrap, kNvfTrapShader);
    handled |= kNvfTrapShader;
  }
  if (status & kNvfTrapUnk6) {
    out->unk6 = take_trap(bar0, reg::kTrapUnk6, kStatusBits);
    bar0.write32(reg::kGrTrap, kNvfTrapUnk6);
    handled |= kNvfTrapUnk6;
  }
  if (status & kNvfTrapMacro) {
    out->macro = bar0.read32(reg::kTrapMacro) & 0x1fffffffu;
    const uint32_t pc = bar0.read32(reg::kTrapMacroPc);
    out->macro_pc_valid = (pc & (1u << 28)) != 0;
    out->macro_pc = pc & 0x7ffu;
    out->macro_opcode = bar0.read32(reg::kTrapMacroOpcode);
    bar0.write32(reg::kTrapMacro, reg::kTrapRearm);
    bar0.write32(reg::kGrTrap, kNvfTrapMacro);
    handled |= kNvfTrapMacro;
  }
  if (status & kNvfTrapGpc) {
    const uint32_t mask = bar0.read32(reg::kGrGpcTrap);
    out->gpc_mask = mask;
    const uint32_t gpcs = topology.gpc_nr < kNvfMaxGpcs ? topology.gpc_nr : kNvfMaxGpcs;
    for (uint32_t g = 0; g < gpcs; ++g) {
      if (!(mask & (1u << g))) continue;
      const uint8_t tpcs = topology.tpc_nr[g] < kNvfMaxTpcsPerGpc ? topology.tpc_nr[g] : kNvfMaxTpcsPerGpc;
      gpc_trap(bar0, g, tpcs, &out->gpc[g]);
      bar0.write32(reg::kGrGpcTrap, 1u << g);
    }
    out->gpc_beyond = mask & ~((1u << gpcs) - 1u);
    if (out->gpc_beyond != 0) [[unlikely]] bar0.write32(reg::kGrGpcTrap, out->gpc_beyond);
    bar0.write32(reg::kGrTrap, kNvfTrapGpc);
    handled |= kNvfTrapGpc;
  }
  if (status & kNvfTrapRop) {
    const uint8_t rops = topology.rop_nr < kNvfMaxRops ? topology.rop_nr : kNvfMaxRops;
    out->rop_count = rops;
    for (uint32_t r = 0; r < rops; ++r) {
      out->rop[r].zrop = bar0.read32(nvf_rop_unit(r, 0x070));
      out->rop[r].crop = bar0.read32(nvf_rop_unit(r, 0x144));
      bar0.write32(nvf_rop_unit(r, 0x070), reg::kTrapRearm);
      bar0.write32(nvf_rop_unit(r, 0x144), reg::kTrapRearm);
    }
    bar0.write32(reg::kGrTrap, kNvfTrapRop);
    handled |= kNvfTrapRop;
  }
  // SKED (bit 8) and every other bit: no unit to decode on Fermi; written back so that the summary does not re-fire.
  out->unknown = status & ~handled;
  if (out->unknown != 0) [[unlikely]] bar0.write32(reg::kGrTrap, out->unknown);
}

void fecs_interrupt(driver::IRegisterSpace& bar0, NvFermiFirmwareKind firmware, NvFermiFecsReport* out) {
  const uint32_t status = bar0.read32(reg::kFecsIntr);
  out->status = status;
  uint32_t decoded = 0;
  if (firmware == NvFermiFirmwareKind::BuiltIn) {
    if (status & (1u << 0)) {
      out->firmware_error = true;
      out->error_code = bar0.read32(reg::kFecsFwError);
      if (out->error_code == kNvfFecsBadFirmwareMethod) {
        out->bad_firmware_method = true;
        out->method_class = bar0.read32(reg::kFecsFwClass);
        const uint32_t m = bar0.read32(reg::kFecsFwMethod);
        out->method = m & 0x3ffcu;
        out->method_subchannel = static_cast<uint8_t>((m >> 16) & 7u);
        out->method_data = bar0.read32(reg::kFecsFwData);
      }
      decoded |= 1u << 0;
    }
    if (status & (1u << 19)) {
      out->watchdog = true;
      decoded |= 1u << 19;
    }
  }
  out->other = status & ~decoded;
  if (status != 0) bar0.write32(reg::kFecsIntrAck, status);
}

struct Name {
  uint8_t code;
  const char* name;
};

constexpr Name kDataErrors[] = {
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
    "",
    "STACK_ERROR",
    "API_STACK_ERROR",
    "RET_EMPTY_STACK_ERROR",
    "PC_WRAP",
    "MISALIGNED_PC",
    "PC_OVERFLOW",
    "MISALIGNED_IMMC_ADDR",
    "MISALIGNED_REG",
    "ILLEGAL_INSTR_ENCODING",
    "ILLEGAL_SPH_INSTR_COMBO",
    "ILLEGAL_INSTR_PARAM",
    "INVALID_CONST_ADDR",
    "OOR_REG",
    "OOR_ADDR",
    "MISALIGNED_ADDR",
    "INVALID_ADDR_SPACE",
    "ILLEGAL_INSTR_PARAM2",
    "INVALID_CONST_ADDR_LDC",
    "GEOMETRY_SM_ERROR",
    "DIVERGENT",
    "WARP_EXIT",
};

constexpr Name kGlobalErrors[] = {
    {0, "SM_TO_SM_FAULT"}, {1, "L1_ERROR"},        {2, "MULTIPLE_WARP_ERRORS"}, {3, "PHYSICAL_STACK_OVERFLOW"}, {4, "BPT_INT"},
    {5, "BPT_PAUSE"},      {6, "SINGLE_STEP_COMPLETE"}, {29, "ECC_SEC_ERROR"},  {30, "ECC_DED_ERROR"},           {31, "TIMEOUT"},
};

constexpr Name kDispatchBits[] = {{0, "INJECTED_BUNDLE_ERROR"}, {1, "CLASS_SUBCH_MISMATCH"}, {2, "SUBCHSW_DURING_NOTIFY"}};
constexpr Name kM2mfBits[] = {{0, "PUSH_TOO_MUCH_DATA"}, {1, "PUSH_NOT_ENOUGH_DATA"}};
constexpr Name kCcacheBits[] = {{0, "INTR"}, {1, "LDCONST_OOB"}};
constexpr Name kUnk6Bits[] = {{0, "TEMP_TOO_SMALL"}};
constexpr Name kMacroBits[] = {{0, "TOO_FEW_PARAMS"}, {1, "TOO_MANY_PARAMS"}, {2, "ILLEGAL_OPCODE"}, {3, "DOUBLE_BRANCH"}, {4, "WATCHDOG"}};
constexpr Name kPropBits[] = {{1, "RT_PITCH_OVERRUN"},         {4, "RT_WIDTH_OVERRUN"},        {5, "RT_HEIGHT_OVERRUN"},
                              {7, "ZETA_STORAGE_TYPE_MISMATCH"}, {8, "RT_STORAGE_TYPE_MISMATCH"}, {10, "RT_LINEAR_MISMATCH"}};

const char* find(ArrayView<const Name> names, uint32_t code) {
  for (const Name& n : names) {
    if (n.code == code) return n.name;
  }
  return "";
}

}  // namespace

bool nvf_gr_interrupt(driver::IRegisterSpace& bar0, const NvFermiGrTopology& topology, NvFermiFirmwareKind firmware,
                      NvFermiGrReport* report) {
  *report = NvFermiGrReport{};
  const uint32_t status = bar0.read32(reg::kGrIntr);
  report->status = status;
  if (status == 0) return false;
  report->channel_instance = uint64_t{bar0.read32(reg::kGrChannelInstance) & 0x0fffffffu} << 12;
  const uint32_t trapped = bar0.read32(reg::kGrTrapMethod);
  report->method = trapped & 0x3ffcu;
  report->subchannel = static_cast<uint8_t>((trapped >> 16) & 7u);
  report->data = bar0.read32(reg::kGrTrapData);
  report->class_id = bar0.read32(reg::kGrSubchannelClass + uint32_t{report->subchannel} * 4u) & 0xffffu;
  uint32_t handled = 0;

  if (status & kNvfGrNotify) {
    report->notify = true;   // cycle statistics only
    bar0.write32(reg::kGrIntr, kNvfGrNotify);
    handled |= kNvfGrNotify;
  }
  if (status & kNvfGrComputeQuery) {
    report->compute_query = true;   // an NV50 name, not handled on Fermi: acknowledged
    bar0.write32(reg::kGrIntr, kNvfGrComputeQuery);
    handled |= kNvfGrComputeQuery;
  }
  if (status & kNvfGrIllegalMethod) {
    const uint32_t low = report->class_id & 0xffu;
    if ((low == 0x97 || low == 0xc0) && report->method == kNvfSwMethodShaderExceptions) {
      const uint32_t value = report->data != 0 ? 0xffffffffu : 0u;
      bar0.write32(reg::kGrShaderExceptions0, value);
      bar0.write32(reg::kGrShaderExceptions1, value);
      report->software_method = true;
    } else {
      report->illegal_method = true;
      report->channel_error = true;
    }
    bar0.write32(reg::kGrIntr, kNvfGrIllegalMethod);
    handled |= kNvfGrIllegalMethod;
  }
  if (status & kNvfGrIllegalClass) {
    report->illegal_class = true;
    report->channel_error = true;
    bar0.write32(reg::kGrIntr, kNvfGrIllegalClass);
    handled |= kNvfGrIllegalClass;
  }
  if (status & kNvfGrFecs) {
    report->fecs = true;
    fecs_interrupt(bar0, firmware, &report->fecs_report);
    bar0.write32(reg::kGrIntr, kNvfGrFecs);
    handled |= kNvfGrFecs;
  }
  if (status & kNvfGrDataError) {
    report->data_error = true;
    report->data_error_code = bar0.read32(reg::kGrDataErrorCode);
    report->channel_error = true;
    bar0.write32(reg::kGrIntr, kNvfGrDataError);
    handled |= kNvfGrDataError;
  }
  if (status & kNvfGrTrap) {
    report->trap = true;
    trap_interrupt(bar0, topology, &report->traps);
    report->channel_error = true;
    bar0.write32(reg::kGrIntr, kNvfGrTrap);
    handled |= kNvfGrTrap;
  }
  report->unknown = status & ~handled;
  if (report->unknown != 0) [[unlikely]] bar0.write32(reg::kGrIntr, report->unknown);
  bar0.write32(reg::kGrContinue, 0x00010001u);
  return true;
}

const char* nvf_gr_data_error_name(uint32_t code) { return code > 0xff ? "" : find(kDataErrors, code); }

const char* nvf_gr_warp_error_name(uint32_t code) {
  return code < sizeof(kWarpErrors) / sizeof(kWarpErrors[0]) ? kWarpErrors[code] : "";
}

const char* nvf_gr_global_error_name(uint32_t bit) { return find(kGlobalErrors, bit); }

const char* nvf_gr_trap_bit_name(NvFermiTrapUnit unit, uint32_t bit) {
  switch (unit) {
    case NvFermiTrapUnit::Dispatch: return find(kDispatchBits, bit);
    case NvFermiTrapUnit::M2mf: return find(kM2mfBits, bit);
    case NvFermiTrapUnit::Ccache: return find(kCcacheBits, bit);
    case NvFermiTrapUnit::Unk6: return find(kUnk6Bits, bit);
    case NvFermiTrapUnit::Macro: return find(kMacroBits, bit);
    case NvFermiTrapUnit::Prop: return find(kPropBits, bit);
  }
  return "";
}

}  // namespace hardware::nv_fermi
