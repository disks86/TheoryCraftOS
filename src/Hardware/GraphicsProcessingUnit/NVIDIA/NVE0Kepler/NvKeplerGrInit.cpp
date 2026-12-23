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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerRegisters.hpp"

namespace hardware::nv_kepler {

namespace {

constexpr uint32_t kGoIdleBundle = 0xe100;
constexpr uint32_t kException = 0xc0000000u;

// Waits until (register & mask) == 0 within 2 s. DeviceLost for an all-ones read.
NvKeplerStatus wait_clear(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t offset, uint32_t mask) {
  uint32_t last = 0;
  if (bar0.poll32(offset, mask, 0, time, kNvKeplerWaitUs, kNvKeplerPollIntervalUs, &last)) return NvKeplerStatus::Ok;
  return last == 0xffffffffu ? NvKeplerStatus::DeviceLost : NvKeplerStatus::Timeout;
}

}  // namespace

void nvk_gr_load_mmio(driver::IRegisterSpace& bar0, ArrayView<const NvKeplerMmioPack> packs) {
  for (const NvKeplerMmioPack& pack : packs)
    for (const NvKeplerMmioRow& row : pack.rows)
      for (uint32_t i = 0; i < row.count; ++i) bar0.write32(row.address + i * row.pitch, row.value);
}

NvKeplerStatus nvk_gr_wait_idle(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t gr_engine) {
  const uint64_t deadline = time.now_us() + kNvKeplerWaitUs;
  for (;;) {
    const uint32_t status = bar0.read32(reg::kGrStatus);   // refreshes the FIFO engine status
    if (status == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
    if ((bar0.read32(reg::kPmcEnable) & reg::kEnablePgraph) == 0) return NvKeplerStatus::Ok;
    const bool busy = (bar0.read32(reg::kGrBusy) & 1u) != 0;
    const bool switching = (bar0.read32(reg::kFifoEngineStatus + gr_engine * 8) & reg::kEngineStatusCtxswInProgress) != 0;
    if (!busy && !switching) return NvKeplerStatus::Ok;
    if (time.now_us() >= deadline) [[unlikely]] return NvKeplerStatus::Timeout;
    time.delay_us(kNvKeplerPollIntervalUs);
  }
}

namespace {

NvKeplerStatus icmd_rows(driver::IRegisterSpace& bar0, driver::ITimeSource& time, ArrayView<const NvKeplerMmioPack> packs, uint32_t gr_engine) {
  bool first = true;
  uint32_t data = 0;
  for (const NvKeplerMmioPack& pack : packs) {
    for (const NvKeplerMmioRow& row : pack.rows) {
      if (first || row.value != data) {
        bar0.write32(reg::kGrIcmdData, row.value);
        data = row.value;
        first = false;
      }
      for (uint32_t i = 0; i < row.count; ++i) {
        const uint32_t method = row.address + i * row.pitch;
        bar0.write32(reg::kGrIcmdAddress, method);
        if ((method & 0xffff) == kGoIdleBundle) {
          const NvKeplerStatus status = nvk_gr_wait_idle(bar0, time, gr_engine);
          if (status != NvKeplerStatus::Ok) [[unlikely]] return status;
        }
        const NvKeplerStatus status = wait_clear(bar0, time, reg::kGrStatus, reg::kGrStatusIcmdBusy);
        if (status != NvKeplerStatus::Ok) [[unlikely]] return status;
      }
    }
  }
  return NvKeplerStatus::Ok;
}

}  // namespace

NvKeplerStatus nvk_gr_icmd_load(driver::IRegisterSpace& bar0, driver::ITimeSource& time, ArrayView<const NvKeplerMmioPack> packs,
                                uint32_t gr_engine) {
  bar0.write32(reg::kGrIcmdControl, 0x80000000u);
  const NvKeplerStatus status = icmd_rows(bar0, time, packs, gr_engine);
  bar0.write32(reg::kGrIcmdControl, 0);
  return status;
}

void nvk_gr_mthd_load(driver::IRegisterSpace& bar0, ArrayView<const NvKeplerMethodPack> packs) {
  bool first = true;
  uint32_t data = 0;
  for (const NvKeplerMethodPack& pack : packs) {
    for (const NvKeplerMmioRow& row : pack.rows) {
      if (first || row.value != data) {
        bar0.write32(reg::kGrMthdData, row.value);
        data = row.value;
        first = false;
      }
      for (uint32_t i = 0; i < row.count; ++i)
        bar0.write32(reg::kGrMthdAddress, 0x80000000u | pack.class_id | ((row.address + i * row.pitch) << 14));
    }
  }
}

NvKeplerStatus nvk_gr_zbc_color(driver::IRegisterSpace& bar0, uint32_t index, uint32_t format, ArrayView<const uint32_t> ds,
                                ArrayView<const uint32_t> l2) {
  if (index == 0 || index > 15 || ds.size() != 4 || l2.size() != 4) [[unlikely]] return NvKeplerStatus::BadArgument;
  if (format != 0)
    for (uint32_t i = 0; i < 4; ++i) bar0.write32(reg::kGrZbcColorDs + i * 4, ds[i]);
  bar0.write32(reg::kGrZbcColorFormat, format);
  bar0.write32(reg::kGrZbcIndex, index);
  bar0.write32(reg::kGrZbcTrigger, 4);
  return nvk_ltc_zbc_color(bar0, index, l2);
}

NvKeplerStatus nvk_gr_zbc_depth(driver::IRegisterSpace& bar0, uint32_t index, uint32_t format, uint32_t value) {
  if (index == 0 || index > 15) [[unlikely]] return NvKeplerStatus::BadArgument;
  bar0.write32(reg::kGrZbcDepth, value);
  bar0.write32(reg::kGrZbcDepthFormat, format);
  bar0.write32(reg::kGrZbcIndex, index);
  bar0.write32(reg::kGrZbcTrigger, 5);
  return nvk_ltc_zbc_depth(bar0, index, value);
}

NvKeplerStatus nvk_gr_zbc_init(driver::IRegisterSpace& bar0) {
  static constexpr uint32_t kZero[4] = {0, 0, 0, 0};
  static constexpr uint32_t kOneF[4] = {0x3f800000u, 0x3f800000u, 0x3f800000u, 0x3f800000u};
  static constexpr uint32_t kOnes[4] = {0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu};
  struct Color {
    uint32_t format;
    const uint32_t* ds;
    const uint32_t* l2;
  };
  static constexpr Color kColors[4] = {{1, kZero, kZero}, {2, kOneF, kOnes}, {4, kZero, kZero}, {4, kOneF, kOneF}};
  for (uint32_t n = 1; n <= 15; ++n) {
    const Color c = n <= 4 ? kColors[n - 1] : Color{0, kZero, kZero};
    const NvKeplerStatus s = nvk_gr_zbc_color(bar0, n, c.format, ArrayView<const uint32_t>(c.ds, 4), ArrayView<const uint32_t>(c.l2, 4));
    if (s != NvKeplerStatus::Ok) [[unlikely]] return s;
  }
  for (uint32_t n = 1; n <= 15; ++n) {
    const uint32_t format = n <= 2 ? 1 : 0;
    const uint32_t value = n == 2 ? 0x3f800000u : 0;
    const NvKeplerStatus s = nvk_gr_zbc_depth(bar0, n, format, value);
    if (s != NvKeplerStatus::Ok) [[unlikely]] return s;
  }
  return NvKeplerStatus::Ok;
}

NvKeplerStatus nvk_gr_init(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip, const NvKeplerGrTopology& t,
                           const NvKeplerGrInitConfig& config) {
  constexpr uint64_t kScratchLimit = uint64_t{1} << 40;
  if (((config.mmu_write_scratch | config.mmu_read_scratch) & 0xff) != 0 || config.mmu_write_scratch >= kScratchLimit ||
      config.mmu_read_scratch >= kScratchLimit || t.gpcs == 0 || t.tpc_total == 0) [[unlikely]]
    return NvKeplerStatus::BadArgument;
  // 1.
  (void)bar0.update32(reg::kGrFifoAccess, reg::kGrFifoAccessOn, 0);
  // 2. The GPC MMU, copied from the FB MMU.
  bar0.write32(0x418880, bar0.read32(reg::kMmuControl) & 0x00000001u);
  bar0.write32(0x4188a4, 0x03000000u);
  bar0.write32(0x418888, 0);
  bar0.write32(0x41888c, 0);
  bar0.write32(0x418890, 0);
  bar0.write32(0x418894, 0);
  bar0.write32(0x4188b4, static_cast<uint32_t>(config.mmu_write_scratch >> 8));
  bar0.write32(0x4188b8, static_cast<uint32_t>(config.mmu_read_scratch >> 8));
  // 3, 4.
  nvk_gr_load_mmio(bar0, chip.packs.init);
  NvKeplerStatus status = nvk_gr_wait_idle(bar0, time, config.gr_engine);
  if (status != NvKeplerStatus::Ok) [[unlikely]] return status;
  // 5.
  if (config.clock_gating) nvk_gr_load_mmio(bar0, chip.packs.blcg);
  // 6, 7.
  bar0.write32(nvk_gpc(0, 0x3018), 0x00000001u);
  nvk_gr_zcull_init(bar0, t);
  // 8, 9.
  bar0.write32(nvk_gpc_bcast(0x08ac), bar0.read32(reg::kFbMmuActiveLtcs));
  const uint32_t fbps = bar0.read32(reg::kPrivRingRopStations) & 0xf;
  (void)bar0.update32(0x408850, 0xf, fbps);
  (void)bar0.update32(0x408958, 0xf, fbps);
  // 10.
  bar0.write32(reg::kGrFifoAccess, reg::kGrFifoAccessOn);
  bar0.write32(reg::kGrIntr, 0xffffffffu);
  bar0.write32(reg::kGrIntrEn, 0xffffffffu);
  bar0.write32(0x400124, 0x00000002u);
  // 11.
  if (chip.fecs_exception_gk104) {
    bar0.write32(0x409ffc, 0);
    bar0.write32(reg::kGrFecsExceptionEnable, 0x00003e3eu);
  }
  bar0.write32(reg::kGrFecsExceptionConfig, config.nvidia_firmware ? chip.fecs_exception_config : chip.fecs_exception_config_fuc);
  // 12 - 14.
  static constexpr uint32_t kFrontEnd[] = {0x404000, 0x404600, 0x408030, 0x406018, 0x404490};
  for (const uint32_t at : kFrontEnd) bar0.write32(at, kException);
  bar0.write32(0x407020, 0x40000000u);
  bar0.write32(0x405840, kException);
  bar0.write32(0x405844, 0x00ffffffu);
  // 15.
  (void)bar0.update32(0x419cc0, 0x8, 0x8);
  for (uint32_t g = 0; g < t.gpcs; ++g)
    for (uint32_t tpc = 0; tpc < t.tpcs[g]; ++tpc) bar0.write32(nvk_tpc(g, tpc, 0x48c), kException);
  // 16.
  if (chip.sm_tweak == NvKeplerSmTweak::SetBit12) {
    (void)bar0.update32(0x419eb4, 0x00001000u, 0x00001000u);
  } else if (chip.sm_tweak == NvKeplerSmTweak::PulseBits12To15) {
    for (uint32_t bit = 12; bit <= 15; ++bit) (void)bar0.update32(0x419eb4, 1u << bit, 1u << bit);
    for (uint32_t bit = 12; bit <= 15; ++bit) (void)bar0.update32(0x419eb4, 1u << bit, 0);
  }
  // 17.
  for (uint32_t g = 0; g < t.gpcs; ++g)
    for (uint32_t p = 0; p < t.ppcs_per_gpc; ++p)
      if (t.ppc_mask[g][p] != 0) bar0.write32(nvk_ppc(g, p, 0x038), kException);
  // 18.
  for (uint32_t g = 0; g < t.gpcs; ++g) {
    bar0.write32(nvk_gpc(g, 0x0420), kException);
    bar0.write32(nvk_gpc(g, 0x0900), kException);
    bar0.write32(nvk_gpc(g, 0x1028), kException);
    bar0.write32(nvk_gpc(g, 0x0824), kException);
    for (uint32_t tpc = 0; tpc < t.tpcs[g]; ++tpc) {
      bar0.write32(nvk_tpc(g, tpc, 0x508), 0xffffffffu);
      bar0.write32(nvk_tpc(g, tpc, 0x50c), 0xffffffffu);
      bar0.write32(nvk_tpc(g, tpc, 0x224), kException);
      bar0.write32(nvk_tpc(g, tpc, 0x084), kException);
      bar0.write32(nvk_tpc(g, tpc, 0x644), 0x001ffffeu);
      bar0.write32(nvk_tpc(g, tpc, 0x64c), 0x0000000fu);
    }
    bar0.write32(nvk_gpc(g, 0x2c90), 0xffffffffu);
    bar0.write32(nvk_gpc(g, 0x2c94), 0xffffffffu);
  }
  // 19.
  for (uint32_t r = 0; r < t.rops; ++r) {
    bar0.write32(nvk_rop(r, 0x144), 0x40000000u);
    bar0.write32(nvk_rop(r, 0x070), 0x40000000u);
    bar0.write32(nvk_rop(r, 0x204), 0xffffffffu);
    bar0.write32(nvk_rop(r, 0x208), 0xffffffffu);
  }
  // 20 - 22.
  static constexpr uint32_t kTrapEnables[] = {0x400108, 0x400138, 0x400118, 0x400130, 0x40011c, 0x400134};
  for (const uint32_t at : kTrapEnables) bar0.write32(at, 0xffffffffu);
  bar0.write32(0x400054, 0x34ce3464u);
  // 23.
  return nvk_gr_zbc_init(bar0);
}

NvKeplerStatus nvk_gr_golden_prepare(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  bar0.write32(reg::kGrCtxswControl, 0x12);
  NvKeplerStatus status = wait_clear(bar0, time, reg::kGrCtxswControl, 0x10);
  if (status != NvKeplerStatus::Ok) [[unlikely]] return status;
  bar0.write32(reg::kGrFecsReset, 0x70);
  time.delay_us(10);
  (void)bar0.update32(reg::kGrFecsReset, 0x700, 0x700);
  time.delay_us(10);
  (void)bar0.read32(reg::kGrFecsReset);
  bar0.write32(reg::kGrCtxswControl, 0x10);
  status = wait_clear(bar0, time, reg::kGrCtxswControl, 0x10);
  if (status != NvKeplerStatus::Ok) [[unlikely]] return status;
  bar0.write32(reg::kGrSccRamInit, 1);
  return NvKeplerStatus::Ok;
}

NvKeplerStatus nvk_gr_golden_state(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip,
                                   const NvKeplerGrTopology& t, const NvKeplerGrBuffers& buffers, uint32_t gr_engine) {
  if (chip.mc_unk260) bar0.write32(reg::kPmcUnk260, 0);
  // 7.1.
  const NvKeplerGrPacks& packs = chip.packs;
  const ArrayView<const NvKeplerMmioPack> lists[] = {packs.hub, packs.gpc_0, packs.zcull, packs.gpc_1, packs.tpc, packs.ppc};
  for (const ArrayView<const NvKeplerMmioPack>& list : lists) nvk_gr_load_mmio(bar0, list);
  // 7.2.
  NvKeplerStatus status = nvk_gr_wait_idle(bar0, time, gr_engine);
  if (status != NvKeplerStatus::Ok) [[unlikely]] {
    if (chip.mc_unk260) bar0.write32(reg::kPmcUnk260, 1);
    return status;
  }
  const uint32_t idle_timeout = bar0.read32(reg::kGrCtxswIdleTimeout);
  bar0.write32(reg::kGrCtxswIdleTimeout, 0);
  // 7.3.
  NvKeplerDirectWriter direct(bar0);
  status = nvk_gr_write_buffers(direct, bar0, chip, t, buffers);
  if (status == NvKeplerStatus::Ok) {
    // 7.4.
    (void)bar0.update32(0x418c6c, 0x00000001u, 0x00000001u);
    (void)bar0.update32(0x41980c, 0x00000010u, 0x00000010u);
    (void)bar0.update32(0x41be08, 0x00000004u, 0x00000004u);
    (void)bar0.update32(0x4064c0, 0x80000000u, 0x80000000u);
    (void)bar0.update32(0x405800, 0x08000000u, 0x08000000u);
    (void)bar0.update32(0x419c00, 0x00000008u, 0x00000008u);
    // 7.5.
    nvk_gr_floorsweep(bar0, chip, t);
    // 7.6.
    status = nvk_gr_wait_idle(bar0, time, gr_engine);
    if (status == NvKeplerStatus::Ok) status = nvk_gr_icmd_load(bar0, time, packs.icmd, gr_engine);
  }
  bar0.write32(reg::kGrCtxswIdleTimeout, idle_timeout);
  if (status == NvKeplerStatus::Ok) nvk_gr_mthd_load(bar0, packs.mthd);
  // 7.7.
  if (chip.mc_unk260) bar0.write32(reg::kPmcUnk260, 1);
  if (status != NvKeplerStatus::Ok) [[unlikely]] return status;
  if (chip.golden_419eb0_bit12) (void)bar0.update32(0x419eb0, 0x00001000u, 0x00001000u);
  return nvk_gr_wait_idle(bar0, time, gr_engine);
}

}  // namespace hardware::nv_kepler
