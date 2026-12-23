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

// The names of the system registers (docs/Hardware/Nvidia/ShaderIsa.md 5.3, the envydis index-space table and the NV50 `mov $sr` list).
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSystemRegisters.hpp"

namespace hardware::nv_isa::sysreg {

namespace {

// The SM 2.x / 3.x column, indexed by register (nullptr: "-"). 0x50 and 0x52/0x53 depend on the model and are handled by the caller.
constexpr const char* kFermiKepler[0x54] = {
    "laneid", nullptr, "nphysid", "physid", "pm0", "pm1", "pm2", "pm3", "pm4", "pm5", "pm6", "pm7", nullptr, nullptr, nullptr, nullptr,
    "vtxcnt", "invoc", "ydir", "thread_kill", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    "tid", "tid.x", "tid.y", "tid.z", "launcharg", "ctaid.x", "ctaid.y", "ctaid.z", "ntid", "ntid.x", "ntid.y", "ntid.z", "gridid", "nctaid.x", "nctaid.y", "nctaid.z",
    "swinbase", "swinsz", "smemsz", "smembanks", "lwinbase", "lwinsz", "lpossz", "lnegstart", "lanemask_eq", "lanemask_lt", "lanemask_le", "lanemask_gt",
    "lanemask_ge", nullptr, nullptr, nullptr,
    "trapstat", nullptr, "warperr", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, "clockhi", nullptr, nullptr,
};

// The SM 5.x / 6.x column. Entries that exist only from SM 6.0 (0x0f, 0x2c-0x2f) and 0x3e are handled by the caller.
constexpr const char* kMaxwellPascal[0x64] = {
    "laneid", "clock", "virtcfg", "virtid", "pm0", "pm1", "pm2", "pm3", "pm4", "pm5", "pm6", "pm7", nullptr, nullptr, nullptr, nullptr,
    "prim_type", "invocation_id", "y_direction", "thread_kill", "shader_type", "directbewriteaddresslow", "directbewriteaddresshigh",
    "directbewriteenabled", "machine_id_0", "machine_id_1", "machine_id_2", "machine_id_3", "affinity", "invocation_info", "wscalefactor_xy",
    "wscalefactor_z",
    "tid", "tid.x", "tid.y", "tid.z", "cta_param", "ctaid.x", "ctaid.y", "ctaid.z", "ntid", "cirqueueincrminusone", "nlatc", nullptr, nullptr, nullptr,
    nullptr, nullptr,
    "swinlo", "swinsz", "smemsz", "smembanks", "lwinlo", "lwinsz", "lmemlosz", "lmemhioff", "eqmask", "ltmask", "lemask", "gtmask", "gemask", "regalloc",
    nullptr, nullptr,
    "globalerrorstatus", nullptr, "warperrorstatus", "warperrorstatusclear", nullptr, nullptr, nullptr, nullptr, "pm_hi0", "pm_hi1", "pm_hi2", "pm_hi3",
    "pm_hi4", "pm_hi5", "pm_hi6", "pm_hi7",
    "clocklo", "clockhi", "globaltimerlo", "globaltimerhi", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr,
    "hwtaskid", "circularqueueentryindex", "circularqueueentryaddresslow", "circularqueueentryaddresshigh",
};

// SM 6.0 and later only: 0x0f, 0x2c-0x2f.
constexpr const char* pascal_only(uint8_t index) {
  switch (index) {
    case kOrderingTicket: return "ordering_ticket";
    case 0x2c: return "sm_spa_version";
    case 0x2d: return "multipassshaderinfo";
    case 0x2e: return "lwinhi";
    case 0x2f: return "swinhi";
    default: return nullptr;
  }
}

// SM 7.0 and later: the registers of the NAK table.
constexpr const char* nak_name(uint8_t index) {
  switch (index) {
    case kLaneId: return "laneid";
    case kVirtCfg: return "virtcfg";
    case kVirtId: return "virtid";
    case kOrderingTicket: return "ordering_ticket";
    case kPrimType: return "prim_type";
    case kInvocationId: return "invocation_id";
    case kThreadKill: return "thread_kill";
    case kAffinity: return "affinity";
    case kInvocationInfo: return "invocation_info";
    case kCombinedTid: return "tid";
    case kTidX: return "tid.x";
    case kTidY: return "tid.y";
    case kTidZ: return "tid.z";
    case kCtaIdX: return "ctaid.x";
    case kCtaIdY: return "ctaid.y";
    case kCtaIdZ: return "ctaid.z";
    case kLaneMaskEq: return "lanemask_eq";
    case kLaneMaskLt: return "lanemask_lt";
    case kLaneMaskLe: return "lanemask_le";
    case kLaneMaskGt: return "lanemask_gt";
    case kLaneMaskGe: return "lanemask_ge";
    case kClockLo: return "clocklo";
    case kClockHi: return "clockhi";
    case kVariableRate: return "variable_rate";
    default: return nullptr;
  }
}

}  // namespace

const char* s2r_name(const Generation& generation, uint8_t index) {
  switch (generation.encoder) {
    case Encoder::Nv50:
      return nullptr;
    case Encoder::Sm20:
    case Encoder::Sm32:
      if (index == kClockLo) return generation.sm < 32 ? "clock" : "clocklo";   // gf100.c / gk110.c
      if (index == kGlobalTimerLo || index == kGlobalTimerHi) {
        if (generation.sm < 30) return nullptr;
        return index == kGlobalTimerLo ? "globaltimerlo" : "globaltimerhi";
      }
      return index < sizeof(kFermiKepler) / sizeof(kFermiKepler[0]) ? kFermiKepler[index] : nullptr;
    case Encoder::Sm50:
      if (const char* name = pascal_only(index); name != nullptr) return generation.sm >= 60 ? name : nullptr;
      if (index == 0x3e) return generation.sm >= 60 ? "barrieralloc" : "ctxaddr";
      return index < sizeof(kMaxwellPascal) / sizeof(kMaxwellPascal[0]) ? kMaxwellPascal[index] : nullptr;
    case Encoder::Sm70:
      return nak_name(index);
  }
  return nullptr;
}

const char* nv50_sr_name(const Generation& generation, uint8_t index) {
  if (generation.encoder != Encoder::Nv50) return nullptr;
  switch (index) {
    case kNv50PhysId: return "physid";
    case kNv50Clock: return "clock";
    case kNv50VStride: return "vstride";
    case kNv50Pm0: return "pm0";
    case kNv50Pm0 + 1: return "pm1";
    case kNv50Pm0 + 2: return "pm2";
    case kNv50Pm0 + 3: return "pm3";
    case kNv50SampleId: {
      // GT21x: GT215 0xa3, GT216 0xa5, GT218 0xa8, MCP89 0xaf (status file: the document names the chips, not their ids).
      const uint16_t c = generation.chipset;
      return c == 0xa3 || c == 0xa5 || c == 0xa8 || c == 0xaf ? "sampleid" : nullptr;
    }
    default: return nullptr;
  }
}

}  // namespace hardware::nv_isa::sysreg
