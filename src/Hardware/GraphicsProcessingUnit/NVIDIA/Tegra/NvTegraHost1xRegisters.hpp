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

// The host1x register layout of each hardware revision (docs/Hardware/Nvidia/Tegra.md 5.1, 5.2). All offsets are bytes; all registers are 32 bits.
//
// Where the registers are:
// - HW01-HW05: one aperture. Channel i at i * 0x4000; the sync block at the SoC's sync_offset. Sync offsets below already include sync_offset.
// - HW06+: "vm" holds the channels (i * 0x100) and the sync registers; "hypervisor" the protection and stream-ID tables; HW08+ "common" the MLOCKs.
//
//   const NvTegraHost1xLayout layout = host1x_layout(*soc);
//   main.write32(layout.channel_offset(3) + layout.ch_dmactrl, kDmaCtrlDmaStop);
//   main.write32(layout.syncpt(id), value);
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kNoRegister = 0xFFFFFFFFu;

// DMACTRL (5.1).
inline constexpr uint32_t kDmaCtrlDmaStop = 1u << 0, kDmaCtrlDmaGetRst = 1u << 1, kDmaCtrlDmaInitGet = 1u << 2;
// CHANNELCTRL (HW04/05) KERNEL_FILTER_GBUFFER.
inline constexpr uint32_t kChannelCtrlKernelFilterGbuffer = 1u << 2;
// SYNCPT_CH_APP: CH, bits 13:8; 0x3f means "no channel" (5.2).
inline constexpr uint32_t kChAppShift = 8, kChAppMask = 0x3Fu << 8, kChAppNone = 0x3Fu << 8;
// SYNCPT_PROT_EN.CH_EN.
inline constexpr uint32_t kSyncptProtEnChEn = 1u << 1;
// HW08+ VM tables (4.1).
inline constexpr uint32_t kVmStreamIdTable = 0x1004, kVmStreamIdEntries = 128, kVmClassIdTable = 0x1404, kVmClassIdEntries = 25, kVmMmioTable = 0x1504,
                          kVmMmioEntries = 25;
// The stream ID that bypasses the SMMU (9.1).
inline constexpr uint32_t kStreamIdBypass = 0x7F;
// MLOCK_OWNER(n) on HW01-05 (5.2): CH_OWNS bit 0, CPU_OWNS bit 1, the owning channel in bits 11:8.
inline constexpr uint32_t kMlockOwnerChOwns = 1u << 0, kMlockOwnerCpuOwns = 1u << 1, kMlockOwnerChidShift = 8, kMlockOwnerChidMask = 0xFu << 8;
// CFPEEK_CTRL (HW01-05): ENA bit 31; ADDR and CHANNR widths per revision (NvTegraHost1xLayout).
inline constexpr uint32_t kCfPeekEnable = 1u << 31, kCfPeekChannelShift = 16;
// CBSTAT(ch): CBOFFSET bits 15:0, CBCLASS bits 25:16.
inline constexpr uint32_t kCbStatOffsetMask = 0xFFFF, kCbStatClassShift = 16, kCbStatClassMask = 0x3FF;
// CF_SETUP(ch): BASE from bit 0, LIMIT from bit 16 (9 bits wide on HW01, 10 from HW02).
inline constexpr uint32_t kCfSetupLimitShift = 16;
// HW06 channel INTRMASK value written before MLOCK_TIMEOUT (5.2), and the timeout: host1x kHz x 16 ms.
inline constexpr uint32_t kChannelIntrMaskMlockTimeout = 1, kMlockTimeoutMs = 16;

struct NvTegraHost1xLayout {
  NvTegraHost1xRevision revision = NvTegraHost1xRevision::Hw01;
  // --- channel registers, relative to the channel's window
  uint32_t channel_stride = 0;
  uint32_t ch_fifo_status = 0;       // FIFOSTAT (HW01-05) or CMDFIFO_STAT (HW06+)
  uint32_t ch_fifo_empty = 0;        // its "command FIFO empty" bit
  uint32_t ch_dmastart = 0, ch_dmaput = 0, ch_dmaget = 0, ch_dmaend = 0, ch_dmactrl = 0;
  bool ch_high_halves = false;       // HW06+: DMASTART_HI etc. at +4
  uint32_t ch_channelctrl = kNoRegister;      // HW04/05
  uint32_t ch_cmdproc_stop = kNoRegister;     // HW06+: write 1
  uint32_t ch_teardown = kNoRegister;         // HW06+: write 1
  uint32_t ch_smmu_streamid = kNoRegister;    // HW06+
  uint32_t ch_cmdp_offset = kNoRegister, ch_cmdp_class = kNoRegister, ch_channelstat = kNoRegister;   // HW06+ (hang dumps)
  uint32_t ch_intrmask = kNoRegister, ch_mlock_timeout = kNoRegister;   // HW06 (Tegra186): the per-channel MLOCK timeout
  // --- sync registers, relative to the main aperture (HW01-05) or "vm" (HW06+)
  uint32_t syncpt_base = 0;           // SYNCPT(id) = syncpt_base + 4 id
  uint32_t int_thresh_base = 0;
  uint32_t cpu_incr_base = 0;         // per 32 syncpoints
  uint32_t int_status_base = 0, int_enable_base = 0, int_disable_base = 0;   // per 32 syncpoints
  uint32_t base_registers = kNoRegister;     // SYNCPT_BASE(n)
  uint32_t ch_app_base = kNoRegister;        // HW06+
  uint32_t intr_dest_base = kNoRegister;     // HW08+
  uint32_t usec_clk = kNoRegister, ctxsw_timeout_cfg = kNoRegister, ip_busy_timeout = kNoRegister;   // HW01-05
  uint32_t sync_cmdproc_stop = kNoRegister, sync_ch_teardown = kNoRegister;   // HW01-05: a bit per channel
  uint32_t mlock_base = kNoRegister;         // HW01-05 MLOCK(n): a read of 0 acquired it for the CPU, a write of 0 releases it
  uint32_t mlock_owner_base = kNoRegister;   // HW01-05 MLOCK_OWNER(n)
  uint32_t cf_setup_base = kNoRegister, cbread_base = kNoRegister, cbstat_base = kNoRegister;   // HW01-05, per channel
  uint32_t cfpeek_ctrl = kNoRegister, cfpeek_read = kNoRegister, cfpeek_ptrs = kNoRegister;   // HW01-05
  uint32_t cf_field_mask = 0;                // CF_SETUP BASE/LIMIT and CFPEEK ADDR width: 0x1ff (HW01) or 0x3ff
  uint32_t cfpeek_channel_mask = 0;          // CFPEEK CHANNR width: 0x7 (HW01) or 0xf
  // --- hypervisor registers (HW06+)
  uint32_t syncpt_prot_en = kNoRegister;
  uint32_t kernel_filter_gbuffer = kNoRegister;   // CH_KERNEL_FILTER_GBUFFER(n): a bit per channel, word n = channel / 32
  // --- method field positions (5.3)
  uint32_t incr_cond_shift = 8;
  uint32_t incr_index_mask = 0xFF;

  uint32_t channel_offset(uint32_t channel) const { return channel * channel_stride; }
  uint32_t syncpt(uint32_t id) const { return syncpt_base + 4 * id; }
  uint32_t int_thresh(uint32_t id) const { return int_thresh_base + 4 * id; }
  uint32_t cpu_incr(uint32_t word) const { return cpu_incr_base + 4 * word; }
  uint32_t int_status(uint32_t word) const { return int_status_base + 4 * word; }
  uint32_t int_enable(uint32_t word) const { return int_enable_base + 4 * word; }
  uint32_t int_disable(uint32_t word) const { return int_disable_base + 4 * word; }
  uint32_t syncpt_base_register(uint32_t base) const { return base_registers + 4 * base; }
  uint32_t ch_app(uint32_t id) const { return ch_app_base + 4 * id; }
  uint32_t intr_dest(uint32_t id) const { return intr_dest_base + 4 * id; }
  uint32_t filter_word(uint32_t channel) const { return kernel_filter_gbuffer + 4 * (channel / 32); }
  uint32_t mlock(uint32_t n) const { return mlock_base + 4 * n; }
  uint32_t mlock_owner(uint32_t n) const { return mlock_owner_base + 4 * n; }
  uint32_t cf_setup(uint32_t channel) const { return cf_setup_base + 4 * channel; }
  uint32_t cbread(uint32_t channel) const { return cbread_base + 4 * channel; }
  uint32_t cbstat(uint32_t channel) const { return cbstat_base + 4 * channel; }
};

// The layout of `soc`'s host1x.
constexpr NvTegraHost1xLayout host1x_layout(const NvTegraSocInfo& soc) {
  using R = NvTegraHost1xRevision;
  NvTegraHost1xLayout l;
  l.revision = soc.revision;
  if (soc.revision < R::Hw06) {
    l.channel_stride = 0x4000;
    l.ch_fifo_status = 0x00;
    l.ch_fifo_empty = soc.revision == R::Hw01 ? 1u << 10 : 1u << 11;
    l.ch_dmastart = 0x14;
    l.ch_dmaput = 0x18;
    l.ch_dmaget = 0x1c;
    l.ch_dmaend = 0x20;
    l.ch_dmactrl = 0x24;
    if (soc.revision >= R::Hw04) l.ch_channelctrl = 0x98;
    const uint32_t s = soc.sync_offset;
    const bool moved = soc.revision >= R::Hw04;   // hw_host1x04_sync.h / hw_host1x05_sync.h
    l.int_status_base = s + (moved ? 0xe80 : 0x040);
    l.int_disable_base = s + (moved ? 0xf00 : 0x060);
    l.int_enable_base = s + (moved ? 0xf20 : 0x068);
    l.cpu_incr_base = s + (moved ? 0xf60 : 0x700);
    l.syncpt_base = s + (moved ? 0xf80 : 0x400);
    l.int_thresh_base = s + (moved ? 0x1380 : 0x500);
    l.base_registers = s + 0x600;
    l.sync_cmdproc_stop = s + 0x0ac;
    l.sync_ch_teardown = s + 0x0b0;
    l.usec_clk = s + 0x1a4;
    l.ctxsw_timeout_cfg = s + 0x1a8;
    l.ip_busy_timeout = s + 0x1bc;
    // MLOCK and MLOCK_OWNER keep their HW01 offsets on HW04/05 (5.2; HW05's MLOCK(n) is the HW04 one: status file gap).
    l.mlock_base = s + 0x2c0;
    l.mlock_owner_base = s + 0x340;
    l.cf_setup_base = s + (moved ? 0xc00 : 0x080);
    l.cbread_base = s + (moved ? 0xc80 : 0x720);
    l.cbstat_base = s + (moved ? 0xcc0 : 0x758);
    l.cfpeek_ctrl = s + 0x74c;
    l.cfpeek_read = s + 0x750;
    l.cfpeek_ptrs = s + 0x754;
    l.cf_field_mask = soc.revision == R::Hw01 ? 0x1FF : 0x3FF;
    l.cfpeek_channel_mask = soc.revision == R::Hw01 ? 0x7 : 0xF;
    l.incr_cond_shift = 8;
    l.incr_index_mask = 0xFF;
    return l;
  }
  l.channel_stride = 0x100;
  l.ch_dmastart = 0x00;
  l.ch_dmaput = 0x08;
  l.ch_dmaget = 0x10;
  l.ch_dmaend = 0x18;
  l.ch_high_halves = true;
  l.ch_dmactrl = 0x20;
  l.ch_fifo_status = 0x24;
  l.ch_fifo_empty = 1u << 13;
  l.ch_cmdproc_stop = 0x48;
  l.ch_teardown = 0x4c;
  l.ch_smmu_streamid = 0x84;
  l.ch_cmdp_offset = 0x30;
  l.ch_cmdp_class = 0x34;
  l.ch_channelstat = 0x38;
  if (soc.revision == R::Hw06) {
    l.ch_intrmask = 0x80;
    l.ch_mlock_timeout = 0x88;
  }
  l.cpu_incr_base = 0x6400;
  l.syncpt_base = 0x8080;
  if (soc.revision < R::Hw08) {
    l.int_status_base = 0x6464;
    l.int_enable_base = 0x652c;
    l.int_disable_base = 0x6590;
    l.int_thresh_base = soc.revision == R::Hw06 ? 0x8a00 : 0x9980;
    l.ch_app_base = soc.revision == R::Hw06 ? 0x9384 : 0xa604;
    if (soc.syncpoint_bases != 0) l.base_registers = 0x8000;
    // HW07 uses the HW06 hypervisor offsets (status file, "HW07 hypervisor offsets").
    l.syncpt_prot_en = 0x1ac4;
    l.kernel_filter_gbuffer = 0x2020;
  } else {
    l.int_status_base = 0x6600;
    l.intr_dest_base = 0x6684;
    l.int_enable_base = 0x770c;
    l.int_disable_base = 0x7790;
    l.int_thresh_base = 0xa088;
    l.ch_app_base = 0xb090;
    l.syncpt_prot_en = soc.revision == R::Hw08 ? 0x1724 : 0x172c;
    l.kernel_filter_gbuffer = soc.revision == R::Hw08 ? 0x1710 : 0x1718;
  }
  l.incr_cond_shift = 10;
  l.incr_index_mask = 0x3FF;
  return l;
}

// HW08+ "common" aperture: the MLOCK register of an engine class (5.2); kNoRegister when the engine has none there. Writing 0 releases it.
constexpr uint32_t common_mlock_register(NvTegraHost1xRevision revision, uint32_t engine_class) {
  if (revision == NvTegraHost1xRevision::Hw10) return engine_class == host1x_class::kVic ? 0x4060 : kNoRegister;
  if (revision != NvTegraHost1xRevision::Hw08) return kNoRegister;
  switch (engine_class) {
    case host1x_class::kOfa: return 0x4050;
    case host1x_class::kNvJpg1: return 0x4070;
    case host1x_class::kVic: return 0x4078;
    case host1x_class::kNvEnc: return 0x407c;
    case host1x_class::kNvDec: return 0x4080;
    case host1x_class::kNvJpg: return 0x4084;
    default: return kNoRegister;
  }
}

// The extent of each window a revision needs (the device tree's ranges must be at least this long).
constexpr uint64_t host1x_main_bytes(const NvTegraSocInfo& soc) {
  const NvTegraHost1xLayout l = host1x_layout(soc);
  uint64_t end = uint64_t{soc.channels} * l.channel_stride;
  const uint64_t sync_end = uint64_t{l.int_thresh_base} + 4u * soc.syncpoints;
  const uint64_t app_end = l.ch_app_base == kNoRegister ? 0 : uint64_t{l.ch_app_base} + 4u * soc.syncpoints;
  if (sync_end > end) end = sync_end;
  if (app_end > end) end = app_end;
  return end;
}

}  // namespace hardware::nv_tegra
