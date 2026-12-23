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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xConfig.hpp"

namespace hardware::amd_navi1x {
namespace {

constexpr uint32_t low_mask(uint32_t bits) { return bits >= 32 ? 0xFFFFFFFFu : (uint32_t{1} << bits) - 1; }

// The disabled backends of the selected array, from the fused and the user register.
uint32_t disabled_backends(AmdNavi1xGc& gc) {
  const uint32_t value = gc.read(reg::gc::kCcRbBackendDisable) | gc.read(reg::gc::kGcUserRbBackendDisable);
  return reg::gc::kCcRbBackendDisable_BackendDisable.take(value);
}
// The active WGPs of the selected array (7.7 step 2), limited to `wgps` bits.
uint32_t active_wgps(AmdNavi1xGc& gc, uint32_t wgps) {
  const uint32_t value = gc.read(reg::gc::kCcGcShaderArrayConfig) | gc.read(reg::gc::kGcUserShaderArrayConfig);
  return ~reg::gc::kCcGcShaderArrayConfig_InactiveWgps.take(value) & low_mask(wgps);
}

bool tcp_fixup_applies(Chip chip) { return chip != Chip::kCyanSkillfish; }

}  // namespace

AddrConfig decode_addr_config(uint32_t gb_addr_config) {
  AddrConfig config;
  config.raw = gb_addr_config;
  config.pipes = 1u << reg::gc::kGbAddrConfig_NumPipes.take(gb_addr_config);
  config.max_compressed_frags = 1u << reg::gc::kGbAddrConfig_MaxCompressedFrags.take(gb_addr_config);
  config.rb_per_se = 1u << reg::gc::kGbAddrConfig_NumRbPerSe.take(gb_addr_config);
  config.shader_engines = 1u << reg::gc::kGbAddrConfig_NumShaderEngines.take(gb_addr_config);
  config.pipe_interleave_bytes = 1u << (8 + reg::gc::kGbAddrConfig_PipeInterleaveSize.take(gb_addr_config));
  return config;
}

ScFifoSizes sc_fifo_sizes(Chip chip) {
  ScFifoSizes sizes;
  sizes.hiz_tile = chip == Chip::kCyanSkillfish ? 0x30 : 0;
  return sizes;
}

bool layout_from_gc_info(const ChipInfo& chip, GcLayout* out) {
  *out = GcLayout{};
  if (!chip.gc_info.known) return false;
  out->sa_per_se = chip.gc_info.sh_per_se;
  out->cu_per_sa = chip.gc_info.cu_per_sh;
  out->sc_per_sa = chip.gc_info.sc_per_sh;
  out->packers_per_sc = chip.gc_info.packer_per_sc;
  return true;
}

uint32_t log2_ceil(uint32_t value) {
  if (value <= 1) return 0;
  return 32u - static_cast<uint32_t>(__builtin_clz(value - 1));
}

uint32_t tile_steering_value(uint32_t shader_engines, uint32_t sa_per_se, uint32_t sc_per_sa, uint32_t rb_per_sa_active, uint32_t packers_per_sc) {
  const uint32_t num_sc = shader_engines * sa_per_se * sc_per_sa;
  const uint32_t rb_per_sc = sc_per_sa == 0 ? 0 : rb_per_sa_active / sc_per_sa;
  return log2_ceil(num_sc) << 12 | log2_ceil(rb_per_sc) << 16 | log2_ceil(packers_per_sc) << 20;
}

ConfigStatus read_constants(AmdNavi1xGc& gc, const ChipInfo& chip, const GcLayout& layout, GcConfig* out) {
  *out = GcConfig{};
  const uint32_t wgps = layout.cu_per_sa / 2;
  if (layout.sa_per_se == 0 || layout.sa_per_se > kMaxArraysPerSe || wgps == 0 || wgps > 16 || layout.sc_per_sa == 0 ||
      layout.packers_per_sc == 0) [[unlikely]] {
    return ConfigStatus::kBadLayout;
  }
  // Step 2 first, so that a bad configuration writes nothing.
  const uint32_t raw = chip.chip == Chip::kCyanSkillfish ? kCyanSkillfishGbAddrConfig : gc.read(reg::gc::kGbAddrConfig);
  const AddrConfig addr = decode_addr_config(raw);
  const uint32_t rb_per_sa = addr.rb_per_se / layout.sa_per_se;
  if (addr.shader_engines > kMaxShaderEngines || rb_per_sa == 0 || rb_per_sa > 8 ||
      addr.shader_engines * layout.sa_per_se * rb_per_sa > 32) [[unlikely]] {
    return ConfigStatus::kBadLayout;
  }
  // Step 1.
  (void)gc.update(kGrbmCntl, kGrbmCntl_ReadTimeout.mask(), kGrbmCntl_ReadTimeout.place(0xFF));
  out->addr = addr;
  out->fifo = sc_fifo_sizes(chip.chip);
  // Step 3, and the WGP bitmaps of 7.7 step 2 for the per-array compute-unit report.
  gc.with_instances([&](auto select) {
    for (uint32_t se = 0; se < addr.shader_engines; ++se) {
      for (uint32_t sa = 0; sa < layout.sa_per_se; ++sa) {
        select(static_cast<int32_t>(se), static_cast<int32_t>(sa), kAll);
        const uint32_t active = ~disabled_backends(gc) & low_mask(rb_per_sa);
        out->rb_bitmap |= active << ((se * layout.sa_per_se + sa) * rb_per_sa);
        const uint32_t wgp = active_wgps(gc, wgps);
        out->wgp_bitmap[se][sa] = wgp;
        uint32_t cus = 0;
        for (uint32_t k = 0; k < wgps; ++k) cus |= ((wgp >> k) & 1u) * (3u << (2 * k));
        out->cu_bitmap[se][sa] = cus;
        out->active_cus += static_cast<uint32_t>(__builtin_popcount(cus));
      }
    }
    // Step 4: the active-backend count of the array left selected, with the broadcast value.
    select(kAll, kAll, kAll);
    out->broadcast_active_rbs = static_cast<uint32_t>(__builtin_popcount(~disabled_backends(gc) & low_mask(rb_per_sa)));
  });
  out->active_rbs = static_cast<uint32_t>(__builtin_popcount(out->rb_bitmap));
  out->tile_steering = tile_steering_value(addr.shader_engines, layout.sa_per_se, layout.sc_per_sa, out->broadcast_active_rbs,
                                           layout.packers_per_sc);
  return ConfigStatus::kOk;
}

void program_vmid_apertures(AmdNavi1xGc& gc) {
  // Step 5: one graphics pipe per micro engine: all occlusion counters to pipe 0.
  (void)gc.update(kDbRingControl, kDbRingControl_CounterControl.mask(), kDbRingControl_CounterControl.place(1));
  // Step 6: VMID 0 and the graphics VMIDs 1-7; VMID 0 keeps its reset SH_MEM_BASES.
  for (uint32_t vmid = 0; vmid < kFirstComputeVmid; ++vmid) {
    gc.with_queue(0, 0, 0, vmid, [&] {
      gc.write(reg::gc::kShMemConfig, kShMemConfig);
      if (vmid != 0) gc.write(reg::gc::kShMemBases, kShMemBasesGraphics);
    });
  }
  // Step 7: the compute VMIDs, their GDS allocation, and the debugger trap (a global register, written once for VMIDs 8-15).
  for (uint32_t vmid = kFirstComputeVmid; vmid < 16; ++vmid) {
    gc.with_queue(0, 0, 0, vmid, [&] {
      gc.write(reg::gc::kShMemConfig, kShMemConfig);
      gc.write(reg::gc::kShMemBases, kShMemBasesCompute);
    });
  }
  const auto clear_gds = [&](uint32_t vmid) {
    gc.write(reg::gc::kGdsVmid0Base + 8 * vmid, 0);
    gc.write(reg::gc::kGdsVmid0Size + 8 * vmid, 0);
    gc.write(reg::gc::kGdsGwsVmid0 + 4 * vmid, 0);
    gc.write(reg::gc::kGdsOaVmid0 + 4 * vmid, 0);
  };
  for (uint32_t vmid = kFirstComputeVmid; vmid < 16; ++vmid) clear_gds(vmid);
  gc.write(reg::gc::kSpiGdbgTrapConfig,
           reg::gc::kSpiGdbgTrapConfig_VmidSel.place(0xFF00) | reg::gc::kSpiGdbgTrapConfig_TrapEn.place(1));
  gc.write(reg::gc::kSpiGdbgTrapMask, 0);
  gc.write(reg::gc::kSpiGdbgTrapData0, 0);
  gc.write(reg::gc::kSpiGdbgTrapData1, 0);
  // Step 8: no GDS, GWS or OA for VMIDs 1-15.
  for (uint32_t vmid = 1; vmid < 16; ++vmid) clear_gds(vmid);
}

TcpMasks tcp_harvest_masks(uint32_t active, uint32_t wgps_per_sa) {
  TcpMasks masks;
  for (uint32_t k = 0; k < wgps_per_sa; ++k) {
    const uint32_t off = ((active >> k) & 1u) ^ 1u;   // 1 for a fused-off WGP
    masks.refill |= off * (3u << (2 * k) | 1u << (2 * wgps_per_sa + k));
    masks.invalidate |= off * (3u << (2 * k) | 3u << (2 * (wgps_per_sa + k)));
  }
  return masks;
}

uint32_t tcp_invreq_value(uint32_t old_value, uint32_t invalidate, uint32_t wgps_per_sa) {
  return (old_value & ~low_mask(4 * wgps_per_sa)) | (invalidate & low_mask(4 * wgps_per_sa + 5));
}

uint32_t tcp_targets_value(uint32_t old_value, uint32_t refill, uint32_t wgps_per_sa) {
  return (old_value & ~low_mask(3 * wgps_per_sa)) | (refill & low_mask(3 * wgps_per_sa + 4));
}

ConfigStatus apply_tcp_harvest(AmdNavi1xGc& gc, const ChipInfo& chip, const GcLayout& layout, uint32_t shader_engines) {
  if (!tcp_fixup_applies(chip.chip)) return ConfigStatus::kOk;
  const uint32_t wgps = layout.cu_per_sa / 2;
  // The invalidate mask spans 4W bits plus five: W of at most 6 fits the 32-bit register.
  if (wgps == 0 || 4 * wgps + 5 > 32 || layout.sa_per_se == 0 || layout.sa_per_se > kMaxArraysPerSe || shader_engines == 0 ||
      shader_engines > kMaxShaderEngines) [[unlikely]] {
    return ConfigStatus::kBadLayout;
  }
  gc.with_instances([&](auto select) {
    for (uint32_t se = 0; se < shader_engines; ++se) {
      for (uint32_t sa = 0; sa < layout.sa_per_se; ++sa) {
        select(static_cast<int32_t>(se), static_cast<int32_t>(sa), kAll);
        const TcpMasks masks = tcp_harvest_masks(active_wgps(gc, wgps), wgps);
        gc.write(reg::gc::kUtcl1Utcl0InvreqDisable, tcp_invreq_value(gc.read(reg::gc::kUtcl1Utcl0InvreqDisable), masks.invalidate, wgps));
        gc.write(reg::gc::kGcrdSaTargetsDisable, tcp_targets_value(gc.read(reg::gc::kGcrdSaTargetsDisable), masks.refill, wgps));
      }
    }
  });
  return ConfigStatus::kOk;
}

}  // namespace hardware::amd_navi1x
