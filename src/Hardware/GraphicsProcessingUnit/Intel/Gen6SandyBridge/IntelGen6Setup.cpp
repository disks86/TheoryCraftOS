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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Setup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_gen6 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kRcsMiMode = reg::kRcsBase + reg::kRingMiMode;
constexpr uint32_t kRcsInstpm = reg::kRcsBase + reg::kRingInstpm;
using WellHold = intel_mem::IntelMemWellHold;   // 7.3: forcewake held for the whole of the section

}  // namespace

MemStatus IntelGen6Setup::read(uint32_t offset, uint32_t* value) {
  if (!uncore_.read32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  if (*value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

MemStatus IntelGen6Setup::write(uint32_t offset, uint32_t value) {
  if (!uncore_.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- step 1

MemStatus IntelGen6Setup::clock_gating(SetupReport* report) {
  WellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  uint32_t ucgctl1 = 0;
  MemStatus st = read(reg::kGen6Ucgctl1, &ucgctl1);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = write(reg::kGen6Ucgctl1, ucgctl1 | wa::kUcgctl1BlbUnit | wa::kUcgctl1CsUnit);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = write(reg::kGen6Ucgctl2, wa::kUcgctl2RcpbUnit | wa::kUcgctl2RccUnit);   // written whole, not OR-ed
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t sskpd = 0;
  st = read(reg::kMchSskpd, &sskpd);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (report) {
    report->sskpd = sskpd;
    report->memory_latency_ok = (sskpd & wa::kSskpdWm0Mask) == wa::kSskpdWm0Expected;
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- step 2

MemStatus IntelGen6Setup::render_workarounds() {
  WellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  MemStatus st = masked_set(kRcsMiMode, wa::kMiModeAsyncFlipPerfDisable);                                         // 2.1
  if (st == MemStatus::Ok) st = masked_set(reg::kGfxMode, wa::kGfxModeExplicitTlbInvalidate);                    // 2.2
  if (st == MemStatus::Ok) st = masked_set(reg::kX3dChicken, wa::k3dChickenHizMsaaDisable);                      // 2.3
  if (st == MemStatus::Ok)
    st = masked_set(reg::kX3dChicken3, wa::k3dChicken3FastClipCullDisable | wa::k3dChicken3PipelinedAttributeFetchDisable);   // 2.4
  if (st == MemStatus::Ok) st = write(reg::kGtMode, wa::kGtModeValue);                                           // 2.5
  if (st == MemStatus::Ok) st = masked_clear(reg::kCacheMode0, wa::kCacheMode0LraEviction);                     // 2.6
  if (st == MemStatus::Ok) st = masked_set(kRcsMiMode, wa::kMiModeVsTimerDispatch);                              // 2.7
  return st;
}

// ---------------------------------------------------------------- step 3

MemStatus IntelGen6Setup::context_workarounds() {
  WellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  MemStatus st = masked_set(kRcsInstpm, wa::kInstpmForceOrdering);
  if (st == MemStatus::Ok) st = masked_clear(reg::kCacheMode0, wa::kCacheMode0RenderFlushEnable);
  return st;
}

MemStatus emit_context_workarounds(intel_mem::IntelMemCommandWriter& w) {
  if (!w.room(kContextWorkaroundDwords)) [[unlikely]] return MemStatus::NoSpace;
  const intel_mem::IntelMemCommands mi(600);
  const intel_mem::RegisterWrite writes[2] = {
      {kRcsInstpm, (uint32_t{wa::kInstpmForceOrdering} << 16) | wa::kInstpmForceOrdering},
      {reg::kCacheMode0, uint32_t{wa::kCacheMode0RenderFlushEnable} << 16},
  };
  MemStatus st = mi.noop(w);
  if (st == MemStatus::Ok) st = mi.load_register_imm(w, ArrayView<const intel_mem::RegisterWrite>(writes, 2));   // 6 dwords: a whole qword
  return st;
}

// ---------------------------------------------------------------- step 4

MemStatus IntelGen6Setup::swizzle(bool keep_firmware, SetupReport* report) {
  WellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  intel_mem::SwizzleModes modes;
  MemStatus st = intel_mem::detect_swizzle(uncore_, keep_firmware, &modes);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (report) report->swizzle = modes;
  if (modes.x == intel_mem::Swizzle::None) return MemStatus::Ok;
  // detect_swizzle has made DISP_ARB_CTL bit 13 agree; the GT's two enables follow.
  uint32_t tilectl = 0;
  st = read(reg::kTilectl, &tilectl);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = write(reg::kTilectl, tilectl | wa::kTilectlSwizzle);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return masked_set(reg::kArbMode, wa::kArbModeSwizzle);
}

// ---------------------------------------------------------------- step 5

MemStatus IntelGen6Setup::per_process_gtt() {
  WellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  struct Update {
    uint32_t offset, bits;
  };
  constexpr Update kUpdates[] = {
      {reg::kGacEcoBits, wa::kGacEcoPpgttEnable | wa::kGacEcoPpgttCacheWb},
      {reg::kGabCtl, wa::kGabCtlContinueAfterFault},
      {reg::kGamEcochk, wa::kGamEcochkSnbBit | wa::kGamEcochkPpgttCacheWb},
  };
  for (const Update& u : kUpdates) {
    uint32_t value = 0;
    MemStatus st = read(u.offset, &value);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    st = write(u.offset, value | u.bits);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return masked_set(reg::kGfxMode, wa::kGfxModePpgttEnable);
}

// ---------------------------------------------------------------- all of it

MemStatus IntelGen6Setup::apply(const SetupOptions& options, SetupReport* report) {
  SetupReport local;
  SetupReport& r = report ? *report : local;
  WellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  MemStatus st = clock_gating(&r);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = render_workarounds();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = context_workarounds();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = swizzle(options.keep_firmware_swizzle, &r);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (options.per_process_gtt) {
    st = per_process_gtt();
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- 18 item 7

MemStatus IntelGen6Setup::verify(const SetupOptions& options, const SetupReport& report, uint32_t* mismatches) {
  if (!mismatches) [[unlikely]] return MemStatus::BadArgument;
  *mismatches = 0;
  WellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  struct Check {
    uint32_t offset;
    uint32_t set;     // bits that must read 1
    uint32_t clear;   // bits that must read 0
    uint32_t bit;
    bool when;
  };
  const bool swz = report.swizzling();
  const bool ppgtt = options.per_process_gtt;
  const Check checks[] = {
      {reg::kGen6Ucgctl1, wa::kUcgctl1BlbUnit | wa::kUcgctl1CsUnit, 0, kVerifyUcgctl1, true},
      {reg::kGen6Ucgctl2, wa::kUcgctl2RcpbUnit | wa::kUcgctl2RccUnit, ~(wa::kUcgctl2RcpbUnit | wa::kUcgctl2RccUnit), kVerifyUcgctl2, true},
      {kRcsMiMode, uint32_t{wa::kMiModeAsyncFlipPerfDisable} | wa::kMiModeVsTimerDispatch, 0, kVerifyMiMode, true},
      {reg::kGfxMode, uint32_t{wa::kGfxModeExplicitTlbInvalidate} | (ppgtt ? wa::kGfxModePpgttEnable : 0u), 0, kVerifyGfxMode, true},
      {reg::kX3dChicken, wa::k3dChickenHizMsaaDisable, 0, kVerify3dChicken, true},
      {reg::kX3dChicken3, uint32_t{wa::k3dChicken3FastClipCullDisable} | wa::k3dChicken3PipelinedAttributeFetchDisable, 0, kVerify3dChicken3, true},
      {reg::kGtMode, wa::kGtModeHash16x4, wa::kGtModeHash8x4, kVerifyGtMode, true},
      {reg::kCacheMode0, 0, uint32_t{wa::kCacheMode0LraEviction} | wa::kCacheMode0RenderFlushEnable, kVerifyCacheMode0, true},
      {kRcsInstpm, wa::kInstpmForceOrdering, 0, kVerifyInstpm, true},
      {reg::kArbMode, wa::kArbModeSwizzle, 0, kVerifyArbMode, swz},
      {reg::kTilectl, wa::kTilectlSwizzle, 0, kVerifyTilectl, swz},
      {reg::kDispArbCtl, intel_mem::kDispArbSwizzle, 0, kVerifyDispArbCtl, swz},
      {reg::kGacEcoBits, wa::kGacEcoPpgttEnable | wa::kGacEcoPpgttCacheWb, 0, kVerifyGacEco, ppgtt},
      {reg::kGabCtl, wa::kGabCtlContinueAfterFault, 0, kVerifyGabCtl, ppgtt},
      {reg::kGamEcochk, wa::kGamEcochkSnbBit | wa::kGamEcochkPpgttCacheWb, 0, kVerifyGamEcochk, ppgtt},
  };
  for (const Check& c : checks) {
    if (!c.when) continue;
    uint32_t value = 0;
    const MemStatus st = read(c.offset, &value);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    // A masked register reads its low half only (6.4), so the checks look at bits 15:0 of those; the others at the whole value.
    const bool bad = (value & c.set) != c.set || (value & c.clear) != 0;
    *mismatches |= bad ? c.bit : 0u;
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen6
