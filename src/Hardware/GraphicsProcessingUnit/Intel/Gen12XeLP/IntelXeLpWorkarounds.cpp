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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_xelp {

using intel_mem::EngineClass;
using intel_mem::MemStatus;

namespace {

// FF_THREAD_MODE of the render engine. Section 16.2 names it (render base 0x2000 + 0xa0) but the register tables of section 5 do not, so it
// is not in the generated header.
constexpr uint32_t kFfThreadMode = 0x20a0;
constexpr uint32_t kFfThreadModeTessDopGateDisable = 1u << 19;

constexpr uint32_t bit(uint32_t n) { return 1u << n; }

XeLpWorkaround masked(uint32_t offset, uint32_t set, const char* name, bool steered = false, uint32_t clear = 0) {
  XeLpWorkaround w;
  w.offset = offset, w.set = set, w.clear = clear, w.verify = (set | clear) & 0xFFFFu, w.kind = WaKind::Masked, w.steered = steered, w.name = name;
  return w;
}

XeLpWorkaround rmw(uint32_t offset, uint32_t clear, uint32_t set, const char* name, bool steered = false, bool verified = true) {
  XeLpWorkaround w;
  w.offset = offset, w.clear = clear, w.set = set, w.verify = verified ? (clear | set) : 0u, w.kind = WaKind::ReadModifyWrite, w.steered = steered,
  w.name = name;
  return w;
}

XeLpWorkaround plain(uint32_t offset, uint32_t value, const char* name) {
  XeLpWorkaround w;
  w.offset = offset, w.clear = 0xFFFFFFFFu, w.set = value, w.verify = 0, w.kind = WaKind::Write, w.name = name;
  return w;
}

bool is_dg1(const XeLpIdentity& identity) { return identity.subplatform == Subplatform::Dg1; }

// The MOCS field value of 16.2 and 16.3: the index shifted left by one (bit 0 of each field is reserved).
uint32_t mocs_field(uint8_t index) { return (uint32_t{index} << 1) & 0x7Fu; }

// The MI_MATH encoding of the Structures companion: header (0x1A << 23) with the length (dwords - 2) and the ALU instructions.
namespace alu {
constexpr uint32_t kMiMath = 0x0D000000u;
constexpr uint32_t kLoad = 0x080, kAnd = 0x102, kOr = 0x103, kStore = 0x180;
constexpr uint32_t kSrcA = 0x20, kSrcB = 0x21, kAccu = 0x31;
constexpr uint32_t op(uint32_t opcode, uint32_t operand1 = 0, uint32_t operand2 = 0) { return (opcode << 20) | (operand1 << 10) | operand2; }
// R0 = (R0 & R1) | R2.
constexpr uint32_t kProgram[] = {
    op(kLoad, kSrcA, 0), op(kLoad, kSrcB, 1), op(kAnd), op(kStore, 0, kAccu),
    op(kLoad, kSrcA, 0), op(kLoad, kSrcB, 2), op(kOr), op(kStore, 0, kAccu),
};
constexpr uint32_t kProgramLength = sizeof(kProgram) / sizeof(kProgram[0]);
}  // namespace alu

constexpr uint32_t kGprWrites = 6;                                    // GPR0 to GPR2, low and high
constexpr uint32_t kLriDwords(uint32_t writes) { return 1 + 2 * writes; }
constexpr uint32_t kLrrDwords = 3;
constexpr uint32_t kRmwDwords = kLriDwords(kGprWrites) + kLrrDwords + 1 + alu::kProgramLength + kLrrDwords;

uint32_t gpr(uint32_t base, uint32_t n, bool high) { return base + reg::eng::kCsGpr + n * reg::eng::kCsGprStride + (high ? 4u : 0u); }

MemStatus read_entry(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr* mcr, const XeLpWorkaround& w, uint32_t* value) {
  if (w.steered) {
    if (mcr == nullptr) [[unlikely]] return MemStatus::BadArgument;
    return mcr->read(w.offset, value);
  }
  if (!uncore.read32(w.offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus write_entry(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr* mcr, const XeLpWorkaround& w, uint32_t value) {
  if (w.steered) {
    if (mcr == nullptr) [[unlikely]] return MemStatus::BadArgument;
    return mcr->write_multicast(w.offset, value);
  }
  if (!uncore.write32(w.offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

}  // namespace

bool XeLpWorkaroundList::add(const XeLpWorkaround& entry) {
  if (entry.kind == WaKind::Masked && ((entry.set | entry.clear) >> 16) != 0) [[unlikely]] return false;   // only bits 15:0 are maskable
  for (uint32_t i = 0; i < count_; ++i) {
    XeLpWorkaround& have = entries_[i];
    if (have.offset != entry.offset) continue;
    if (have.kind != entry.kind || have.steered != entry.steered || have.kind == WaKind::Write) [[unlikely]] return false;
    // A bit one entry sets and the other clears (outside its own set bits) is a contradiction.
    const uint32_t have_cleared = have.clear & ~have.set, entry_cleared = entry.clear & ~entry.set;
    if ((entry.set & have_cleared) != 0 || (entry_cleared & have.set) != 0) [[unlikely]] return false;
    have.clear |= entry.clear;
    have.set = (have.set & ~entry.clear) | entry.set;
    have.verify |= entry.verify;
    return true;
  }
  if (count_ >= kCapacity) [[unlikely]] return false;
  entries_[count_++] = entry;
  return true;
}

const XeLpWorkaround* XeLpWorkaroundList::find(uint32_t offset) const {
  for (uint32_t i = 0; i < count_; ++i)
    if (entries_[i].offset == offset) return &entries_[i];
  return nullptr;
}

bool gt_workarounds(const XeLpIdentity& identity, const XeLpTopology& topology, XeLpWorkaroundList* out) {
  if (out == nullptr || !identity.valid()) [[unlikely]] return false;
  XeLpWorkaroundList list;
  const intel_mem::IntelMemDevice device = mem_device(identity);
  // Wa_14011060649: every present even-numbered video decode box.
  for (uint32_t box = 0; box < 8; box += 2) {
    if (((topology.video >> box) & 1u) == 0) continue;
    uint32_t base = 0;
    if (!intel_mem::engine_base(device, EngineClass::Video, box, &base)) [[unlikely]] return false;
    if (!list.add(rmw(base + reg::eng::kVdboxCgctl3f10, 0, bit(22), "Wa_14011060649"))) [[unlikely]] return false;
  }
  if (!list.add(rmw(reg::kDfrRatioEnAndChicken, 0, bit(9), "Wa_14011059788", true))) [[unlikely]] return false;
  // Wa_14015795083: firmware may have locked MISCCPCTL, so the write is not verified.
  if (!list.add(rmw(reg::kMisccpctl, bit(1), 0, "Wa_14015795083", false, false))) [[unlikely]] return false;
  if (is_dg1(identity)) {
    if (!list.add(rmw(reg::kSubsliceUnitLevelClkgate2, 0, bit(9), "Wa_1409420604", true))) [[unlikely]] return false;
    if (!list.add(rmw(reg::kUnsliceUnitLevelClkgate2, 0, bit(19), "Wa_1408615072"))) [[unlikely]] return false;
  }
  *out = list;
  return true;
}

bool engine_workarounds(const XeLpIdentity& identity, EngineClass engine, uint32_t base, uint8_t uncached, XeLpWorkaroundList* out) {
  if (out == nullptr || !identity.valid() || uncached >= 64) [[unlikely]] return false;
  XeLpWorkaroundList list;
  const uint32_t mocs = mocs_field(uncached);
  // CMD_CCTL: read MOCS in bits 6:0, write MOCS in bits 13:7.
  if (!list.add(masked(base + reg::eng::kCmdCctl, mocs | (mocs << 7), "CMD_CCTL MOCS", false, 0x3FFFu))) [[unlikely]] return false;
  if (engine == EngineClass::Render) {
    const bool dg1 = is_dg1(identity);
    const XeLpFeatures f = features_of(identity);
    const bool psmi = identity.subplatform == Subplatform::TigerLake || identity.subplatform == Subplatform::RocketLake || f.alder_lake_p_family;
    const XeLpWorkaround entries[] = {
        rmw(reg::kGarbcntl, bit(7), 0, "GARBCNTL bus hash"),
        masked(reg::kSamplerMode, bit(0), "SAMPLER_MODE indirect-state override", true),
        masked(reg::kSamplerMode, bit(15), "Wa_1406941453", true),
        masked(reg::kCsDebugMode1, bit(1), "CS_DEBUG_MODE1 FF DOP gate"),
        masked(reg::kRowChicken2, bit(14), "Wa_1606931601", true),
        rmw(kFfThreadMode, 0, kFfThreadModeTessDopGateDisable, "FF_THREAD_MODE tessellation DOP gate"),
    };
    for (const XeLpWorkaround& w : entries)
      if (!list.add(w)) [[unlikely]] return false;
    if (!dg1) {
      if (!list.add(masked(reg::kRowChicken2, bit(8), "Wa_1409804808", true))) [[unlikely]] return false;
      if (!list.add(masked(reg::kRowChicken4, bit(9), "Wa_14010229206", true))) [[unlikely]] return false;
    }
    if (psmi && !list.add(masked(base + reg::eng::kRingPsmiCtl, bit(7) | bit(12), "Wa_1607297627"))) [[unlikely]] return false;
    if (!list.add(masked(reg::kFfSliceCsChicken1, bit(14), "FF_SLICE_CS_CHICKEN1 preemption"))) [[unlikely]] return false;
  }
  *out = list;
  return true;
}

bool context_workarounds(const XeLpIdentity& identity, EngineClass engine, uint32_t base, uint8_t uncached, XeLpWorkaroundList* out) {
  if (out == nullptr || !identity.valid() || uncached >= 64) [[unlikely]] return false;
  XeLpWorkaroundList list;
  if (engine == EngineClass::Copy) {
    const uint32_t mocs = mocs_field(uncached);
    // BLIT_CCTL: source MOCS bits 6:0, destination bits 14:8.
    if (!list.add(rmw(base + reg::eng::kBlitCctl, 0x7Fu | (0x7Fu << 8), mocs | (mocs << 8), "BLIT_CCTL MOCS"))) [[unlikely]] return false;
  } else if (engine == EngineClass::Render) {
    const bool dg1 = is_dg1(identity);
    if (!list.add(masked(reg::kCommonSliceChicken3, bit(9), "Wa_1409142259"))) [[unlikely]] return false;
    if (!list.add(masked(reg::kCsChicken1, 1u << 1, "GPGPU preemption thread group", false, 3u << 1))) [[unlikely]] return false;
    if (!list.add(plain(reg::kFfMode2, (224u << 24) | (4u << 16), "Wa_16011163337"))) [[unlikely]] return false;
    if (!dg1) {
      if (!list.add(masked(reg::kHizChicken, bit(13), "Wa_1806527549"))) [[unlikely]] return false;
      if (!list.add(masked(reg::kCommonSliceChicken4, bit(6), "Wa_1606376872"))) [[unlikely]] return false;
    }
    if (!list.add(rmw(reg::kWmChicken2, 0, bit(5), "WM_CHICKEN2 fast clear"))) [[unlikely]] return false;
    if (dg1) {
      if (!list.add(masked(reg::kCommonSliceChicken3, 0, "Wa_1409044764", false, bit(12)))) [[unlikely]] return false;
      if (!list.add(masked(reg::kHizChicken, bit(14), "Wa_22010493298"))) [[unlikely]] return false;
    }
  }
  *out = list;
  return true;
}

MemStatus apply_workarounds(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr* mcr, const XeLpWorkaroundList& list, uint32_t* failed) {
  uint32_t index = 0;
  for (const XeLpWorkaround& w : list.view()) {
    uint32_t value = w.write_value();
    MemStatus status = MemStatus::Ok;
    if (w.kind == WaKind::ReadModifyWrite) {
      uint32_t old = 0;
      status = read_entry(uncore, mcr, w, &old);
      if (status == MemStatus::Ok && old == 0xFFFFFFFFu) [[unlikely]] status = MemStatus::Dead;
      value = (old & ~w.clear) | w.set;
    }
    if (status == MemStatus::Ok) status = write_entry(uncore, mcr, w, value);
    if (status != MemStatus::Ok) [[unlikely]] {
      if (failed) *failed = index;
      return status;
    }
    ++index;
  }
  return MemStatus::Ok;
}

MemStatus verify_workarounds(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr* mcr, const XeLpWorkaroundList& list, uint32_t* failed) {
  uint32_t index = 0;
  for (const XeLpWorkaround& w : list.view()) {
    if (w.verify != 0) {
      uint32_t got = 0;
      MemStatus status = read_entry(uncore, mcr, w, &got);
      if (status == MemStatus::Ok && got == 0xFFFFFFFFu) [[unlikely]] status = MemStatus::Dead;
      if (status == MemStatus::Ok && (got & w.verify) != (w.set & w.verify)) [[unlikely]] status = MemStatus::Invalid;
      if (status != MemStatus::Ok) [[unlikely]] {
        if (failed) *failed = index;
        return status;
      }
    }
    ++index;
  }
  return MemStatus::Ok;
}

MemStatus apply_gt_workarounds(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr& mcr, const XeLpIdentity& identity, const XeLpTopology& topology) {
  MemStatus status = mcr.start();   // 16.1 first entry: the default steering of 6.3
  if (status != MemStatus::Ok) [[unlikely]] return status;
  XeLpWorkaroundList list;
  if (!gt_workarounds(identity, topology, &list)) [[unlikely]] return MemStatus::Invalid;
  status = apply_workarounds(uncore, &mcr, list);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  return verify_workarounds(uncore, &mcr, list);
}

uint32_t context_workaround_dwords(const XeLpWorkaroundList& list) {
  uint32_t immediate = 0, rmw_count = 0;
  for (const XeLpWorkaround& w : list.view()) {
    immediate += w.kind != WaKind::ReadModifyWrite;
    rmw_count += w.kind == WaKind::ReadModifyWrite;
  }
  uint32_t dwords = immediate ? kLriDwords(immediate) : 0u;
  if (rmw_count) dwords += rmw_count * kRmwDwords + kLriDwords(kGprWrites);
  return dwords;
}

MemStatus emit_context_workarounds(intel_mem::IntelMemCommandWriter& writer, const intel_mem::IntelMemCommands& commands, const XeLpWorkaroundList& list,
                                   uint32_t base) {
  if (!writer.room(context_workaround_dwords(list))) [[unlikely]] return MemStatus::NoSpace;
  intel_mem::RegisterWrite immediate[XeLpWorkaroundList::kCapacity];
  uint32_t immediate_count = 0;
  for (const XeLpWorkaround& w : list.view())
    if (w.kind != WaKind::ReadModifyWrite) immediate[immediate_count++] = {w.offset, w.write_value()};
  if (immediate_count) {
    const MemStatus s = commands.load_register_imm(writer, ArrayView<const intel_mem::RegisterWrite>(immediate, immediate_count));
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  bool any_rmw = false;
  for (const XeLpWorkaround& w : list.view()) {
    if (w.kind != WaKind::ReadModifyWrite) continue;
    any_rmw = true;
    const intel_mem::RegisterWrite operands[kGprWrites] = {
        {gpr(base, 0, false), 0}, {gpr(base, 0, true), 0}, {gpr(base, 1, false), ~w.clear},
        {gpr(base, 1, true), 0},  {gpr(base, 2, false), w.set}, {gpr(base, 2, true), 0},
    };
    MemStatus s = commands.load_register_imm(writer, ArrayView<const intel_mem::RegisterWrite>(operands));
    if (s == MemStatus::Ok) s = commands.load_register_reg(writer, w.offset, gpr(base, 0, false));
    if (s == MemStatus::Ok && !writer.emit(alu::kMiMath | (alu::kProgramLength - 1))) [[unlikely]] s = MemStatus::NoSpace;
    if (s == MemStatus::Ok && !writer.emit(ArrayView<const uint32_t>(alu::kProgram))) [[unlikely]] s = MemStatus::NoSpace;
    if (s == MemStatus::Ok) s = commands.load_register_reg(writer, gpr(base, 0, false), w.offset);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  if (any_rmw) {
    // The default image is recorded after these commands: leave the GPRs it saves at zero.
    const intel_mem::RegisterWrite zero[kGprWrites] = {
        {gpr(base, 0, false), 0}, {gpr(base, 0, true), 0}, {gpr(base, 1, false), 0},
        {gpr(base, 1, true), 0},  {gpr(base, 2, false), 0}, {gpr(base, 2, true), 0},
    };
    const MemStatus s = commands.load_register_imm(writer, ArrayView<const intel_mem::RegisterWrite>(zero));
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  return MemStatus::Ok;
}

XeLpWhitelist whitelist(EngineClass engine, uint32_t base) {
  XeLpWhitelist list;
  if (engine == EngineClass::Render) {
    list.slot[0] = 0x2348u | XeLpWhitelist::kReadOnly | XeLpWhitelist::kRange4;   // PS_INVOCATION_COUNT and the three after it
    list.slot[1] = reg::kCommonSliceChicken1 | XeLpWhitelist::kReadWrite;
    list.slot[2] = reg::kHizChicken | XeLpWhitelist::kReadWrite;
    list.slot[3] = reg::kCommonSliceChicken3 | XeLpWhitelist::kReadWrite;
    list.used = 4;
  } else {
    list.slot[0] = (base + reg::eng::kCtxTimestamp) | XeLpWhitelist::kReadOnly;
    list.used = 1;
  }
  for (uint32_t i = list.used; i < XeLpWhitelist::kSlots; ++i) list.slot[i] = base + reg::eng::kNopid;
  return list;
}

MemStatus write_whitelist(intel_mem::IntelMemUncore& uncore, uint32_t base, const XeLpWhitelist& list) {
  for (uint32_t i = 0; i < XeLpWhitelist::kSlots; ++i)
    if (!uncore.write32(base + reg::eng::kForceToNonpriv + i * reg::eng::kForceToNonprivStride, list.slot[i])) [[unlikely]] return MemStatus::NoWake;
  for (uint32_t i = 0; i < XeLpWhitelist::kSlots; ++i) {
    uint32_t got = 0;
    if (!uncore.read32(base + reg::eng::kForceToNonpriv + i * reg::eng::kForceToNonprivStride, &got)) [[unlikely]] return MemStatus::NoWake;
    if (got != list.slot[i]) [[unlikely]] return got == 0xFFFFFFFFu ? MemStatus::Dead : MemStatus::Invalid;
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_xelp
