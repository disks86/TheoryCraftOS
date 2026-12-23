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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrIntr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {
namespace {

constexpr uint32_t kGrIntr = 0x400100, kGrTrapStatus = 0x400108, kGrDataErrorCode = 0x400110, kGrGpcTraps = 0x400118;
constexpr uint32_t kGrIntrEnable = 0x40013c, kGrFifoAccess = 0x400500, kGrFifoAccessOn = 0x00010001;
constexpr uint32_t kGrTrappedAddress = 0x400704, kGrTrappedData = 0x400708, kGrSubchannelClass = 0x404200;
constexpr uint32_t kFecsCurrentContext = 0x409b00, kFecsIntrStatus = 0x409c18, kFecsIntrAck = 0x409c20;
constexpr uint32_t kFecsErrorCode = 0x409814, kFecsMethodClass = 0x409808, kFecsMethodAddress = 0x40980c, kFecsMethodData = 0x409810;
constexpr uint32_t kShaderExceptionWarp = 0x419e44, kShaderExceptionGlobal = 0x419e4c;
constexpr uint32_t kTrapClear = 0xc0000000u;

// The single-register trap units (NVE0Kepler.md 14.4): bit, status register, value that clears it.
struct TrapUnit {
  uint32_t bit;
  uint32_t status;
  uint32_t clear;
};
constexpr TrapUnit kTrapUnits[7] = {{kGrTrapDispatch, 0x404000, kTrapClear}, {kGrTrapM2mf, 0x404600, kTrapClear},
                                    {kGrTrapCcache, 0x408030, kTrapClear},   {kGrTrapShader, 0x405840, kTrapClear},
                                    {kGrTrapUnk6, 0x40601c, kTrapClear},     {kGrTrapMacro, 0x404490, kTrapClear},
                                    {kGrTrapSked, 0x407020, 0x40000000u}};
constexpr uint32_t kMacroPc = 0x404494, kMacroOpcode = 0x40449c;

// GPC units of GPC(g, 0x2c90) bits 0-3, cleared with 0xc0000000; TPC units of TPC(g, t, 0x508) other than SM (bit 1).
constexpr uint32_t kGpcUnits[4] = {0x420, 0x900, 0x1028, 0x824};
constexpr uint32_t kTpcUnits[5] = {0x224, 0, 0x084, 0x48c, 0x430};
constexpr uint32_t kGpcTrapStatus = 0x2c90, kTpcTrapStatus = 0x508, kSmWarpError = 0x648, kSmGlobalError = 0x650;

constexpr const char* kWarpErrors[0x16] = {nullptr,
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
                                           "WARP_EXIT"};

void tpc_trap(driver::IRegisterSpace& bar0, uint32_t g, uint32_t t, NvMaxwellGrReport* r) {
  const uint32_t status = bar0.read32(reg::tpc_unit(g, t, kTpcTrapStatus));
  if (nvmaxwell_check_read(status) != NvMaxwellStatus::Ok) [[unlikely]] return;
  for (uint32_t u = 0; u < 5; ++u) {
    if (((status >> u) & 1) == 0) continue;
    if (u == 1) {
      // The SM: warp error (cleared with 0) and global error (written back).
      const uint32_t warp = bar0.read32(reg::tpc_unit(g, t, kSmWarpError));
      const uint32_t global = bar0.read32(reg::tpc_unit(g, t, kSmGlobalError));
      if (r->sm_count < 8) r->sm[r->sm_count] = {static_cast<uint8_t>(g), static_cast<uint8_t>(t), static_cast<uint16_t>(warp & 0xffff), global};
      r->sm_count += 1;
      bar0.write32(reg::tpc_unit(g, t, kSmWarpError), 0);
      bar0.write32(reg::tpc_unit(g, t, kSmGlobalError), global);
    } else {
      (void)bar0.read32(reg::tpc_unit(g, t, kTpcUnits[u]));
      bar0.write32(reg::tpc_unit(g, t, kTpcUnits[u]), kTrapClear);
    }
  }
}

void gpc_trap(const NvMaxwellGrTopology& topo, driver::IRegisterSpace& bar0, uint32_t g, NvMaxwellGrReport* r) {
  const uint32_t status = bar0.read32(reg::gpc_unit(g, kGpcTrapStatus));
  if (nvmaxwell_check_read(status) != NvMaxwellStatus::Ok) [[unlikely]] return;
  r->gpc_status[g] = status;
  for (uint32_t u = 0; u < 4; ++u) {
    if (((status >> u) & 1) == 0) continue;
    (void)bar0.read32(reg::gpc_unit(g, kGpcUnits[u]));
    if (u == 0) {
      // GPC ROP details (0x434 / 0x438 / 0x43c), read with the status.
      (void)bar0.read32(reg::gpc_unit(g, 0x434));
      (void)bar0.read32(reg::gpc_unit(g, 0x438));
      (void)bar0.read32(reg::gpc_unit(g, 0x43c));
    }
    bar0.write32(reg::gpc_unit(g, kGpcUnits[u]), kTrapClear);
  }
  const uint32_t tpcs = topo.tpc_nr[g] < kMaxTpcsPerGpc ? topo.tpc_nr[g] : kMaxTpcsPerGpc;
  for (uint32_t t = 0; t < tpcs; ++t) {
    if (((status >> (16 + t)) & 1) == 0) continue;
    tpc_trap(bar0, g, t, r);
  }
  bar0.write32(reg::gpc_unit(g, kGpcTrapStatus), status);
}

void trap(const NvMaxwellGrTopology& topo, driver::IRegisterSpace& bar0, NvMaxwellGrReport* r) {
  const uint32_t status = bar0.read32(kGrTrapStatus);
  if (nvmaxwell_check_read(status) != NvMaxwellStatus::Ok) [[unlikely]] return;
  r->trap = status;
  for (uint32_t i = 0; i < 7; ++i) {
    const TrapUnit& u = kTrapUnits[i];
    if ((status & u.bit) == 0) continue;
    r->trap_status[i] = bar0.read32(u.status);
    if (u.bit == kGrTrapMacro) {
      r->trap_status[7] = bar0.read32(kMacroPc);
      r->trap_status[8] = bar0.read32(kMacroOpcode);
    }
    bar0.write32(u.status, u.clear);
    bar0.write32(kGrTrapStatus, u.bit);
  }
  if (status & kGrTrapGpc) {
    const uint32_t gpcs = bar0.read32(kGrGpcTraps);
    if (nvmaxwell_check_read(gpcs) == NvMaxwellStatus::Ok) {
      r->gpc_traps = gpcs;
      const uint32_t count = topo.gpc_nr < kMaxGpcs ? topo.gpc_nr : kMaxGpcs;
      for (uint32_t g = 0; g < count; ++g) {
        if (((gpcs >> g) & 1) == 0) continue;
        gpc_trap(topo, bar0, g, r);
        bar0.write32(kGrGpcTraps, 1u << g);
      }
    }
    bar0.write32(kGrTrapStatus, kGrTrapGpc);
  }
  if (status & kGrTrapRop) {
    for (uint32_t u = 0; u < topo.rop_nr; ++u) {
      const uint32_t zrop = bar0.read32(reg::rop_unit(u, 0x070));
      const uint32_t crop = bar0.read32(reg::rop_unit(u, 0x144));
      if (r->rop_status[0] == 0 && r->rop_status[1] == 0 && ((zrop | crop) & 0x3fffffffu) != 0) {
        r->rop_status[0] = zrop;
        r->rop_status[1] = crop;
      }
      bar0.write32(reg::rop_unit(u, 0x070), kTrapClear);
      bar0.write32(reg::rop_unit(u, 0x144), kTrapClear);
    }
    bar0.write32(kGrTrapStatus, kGrTrapRop);
  }
}

}  // namespace

const char* nvmaxwell_gr_intr_name(uint32_t bit) {
  switch (bit) {
    case 0: return "NOTIFY";
    case 4: return "ILLEGAL_MTHD";
    case 5: return "ILLEGAL_CLASS";
    case 19: return "FECS";
    case 20: return "DATA_ERROR";
    case 21: return "TRAP";
    default: return nullptr;
  }
}

const char* nvmaxwell_sm_warp_error_name(uint32_t code) { return code < 0x16 && kWarpErrors[code] ? kWarpErrors[code] : "UNKNOWN"; }

const char* nvmaxwell_sm_global_error_name(uint32_t bit) {
  switch (bit) {
    case 0: return "SM_TO_SM_FAULT";
    case 1: return "L1_ERROR";
    case 2: return "MULTIPLE_WARP_ERRORS";
    case 3: return "PHYSICAL_STACK_OVERFLOW";
    case 4: return "BPT_INT";
    case 5: return "BPT_PAUSE";
    case 6: return "SINGLE_STEP_COMPLETE";
    case 29: return "ECC_SEC_ERROR";
    case 30: return "ECC_DED_ERROR";
    case 31: return "TIMEOUT";
    default: return "UNKNOWN";
  }
}

const char* nvmaxwell_fecs_error_name(uint32_t code) {
  switch (code) {
    case 1: return "BAD_COMMAND";
    case 2: return "COMMAND_QUEUE_OVERFLOW";
    case 3: return "BAD_FIRMWARE_METHOD";
    default: return "UNKNOWN";
  }
}

void nvmaxwell_gr_intr(const NvMaxwellChip& chip, const NvMaxwellGrTopology& topology, bool nouveau_firmware, driver::IRegisterSpace& bar0,
                       INvMaxwellGrEvents* events, NvMaxwellGrReport* report) {
  (void)chip;
  NvMaxwellGrReport r;
  const uint32_t status = bar0.read32(kGrIntr);
  r.read = nvmaxwell_check_read(status);
  if (r.read != NvMaxwellStatus::Ok) [[unlikely]] {
    if (report) *report = r;
    return;
  }
  r.status = status;
  r.instance = uint64_t{bar0.read32(kFecsCurrentContext) & 0x0fffffffu} << 12;
  const uint32_t trapped = bar0.read32(kGrTrappedAddress);
  r.subchannel = (trapped >> 16) & 7;
  r.method = trapped & 0x3ffc;
  r.data = bar0.read32(kGrTrappedData);
  r.data_error = bar0.read32(kGrDataErrorCode);
  r.klass = bar0.read32(kGrSubchannelClass + 4 * r.subchannel) & 0xffff;
  uint32_t pending = status;
  auto done = [&](uint32_t bit) {
    bar0.write32(kGrIntr, bit);
    r.handled |= bit;
    pending &= ~bit;
  };
  if (pending & kGrIntrNotify) done(kGrIntrNotify);
  if (pending & kGrIntrIllegalMethod) {
    const uint32_t low = r.klass & 0xff;
    if (r.method == kSetShaderExceptions && (low == 0x97 || low == 0xc0)) {
      // 11.6: the warp and global exception report masks all on, or all off.
      const uint32_t value = r.data != 0 ? 0xffffffffu : 0u;
      bar0.write32(kShaderExceptionWarp, value);
      bar0.write32(kShaderExceptionGlobal, value);
      r.shader_exceptions = true;
    } else if (events && events->software_method(r.instance, r.klass, r.subchannel, r.method, r.data)) {
      r.software_method = true;
    } else {
      r.illegal_method = true;   // reported only; the channel is not killed (NVE0Kepler.md 14.4)
    }
    done(kGrIntrIllegalMethod);
  }
  if (pending & kGrIntrIllegalClass) done(kGrIntrIllegalClass);
  if (pending & kGrIntrFecs) {
    r.fecs_status = bar0.read32(kFecsIntrStatus);
    if (nvmaxwell_check_read(r.fecs_status) == NvMaxwellStatus::Ok) {
      if (nouveau_firmware && (r.fecs_status & 1u)) {
        r.fecs_code = bar0.read32(kFecsErrorCode);
        if (r.fecs_code == 3) {
          r.fecs_method_class = bar0.read32(kFecsMethodClass);
          r.fecs_method = bar0.read32(kFecsMethodAddress);
          r.fecs_method_data = bar0.read32(kFecsMethodData);
        }
      }
      bar0.write32(kFecsIntrAck, r.fecs_status);
    }
    done(kGrIntrFecs);
  }
  if (pending & kGrIntrDataError) done(kGrIntrDataError);
  if (pending & kGrIntrTrap) {
    trap(topology, bar0, &r);
    done(kGrIntrTrap);
  }
  if (pending != 0) [[unlikely]] {
    bar0.write32(kGrIntr, pending);
    const uint32_t enable = bar0.read32(kGrIntrEnable);
    bar0.write32(kGrIntrEnable, enable & ~pending);
    r.unknown = pending;
  }
  bar0.write32(kGrFifoAccess, kGrFifoAccessOn);   // 14.2: let PGRAPH continue
  if (report) *report = r;
}

}  // namespace hardware::nv_maxwell
