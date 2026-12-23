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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi3x {

namespace gc = reg::gc;

bool AmdNavi3xGc::reachable(reg::Reg r) const {
  const uint64_t byte = uint64_t{reg::gc_dword(r)} * 4;
  return r.index != 0xFFFFFFFF && byte <= mmio_.length() && mmio_.length() - byte >= 4;
}

uint32_t AmdNavi3xGc::read(reg::Reg r) {
  if (!reachable(r)) [[unlikely]] {
    faulted_ = true;
    return 0xFFFFFFFF;
  }
  return mmio_.read32(reg::gc_byte(r));
}

void AmdNavi3xGc::write(reg::Reg r, uint32_t value) {
  if (!reachable(r)) [[unlikely]] {
    faulted_ = true;
    return;
  }
  mmio_.write32(reg::gc_byte(r), value);
}

uint32_t AmdNavi3xGc::update(reg::Reg r, uint32_t mask, uint32_t value) {
  const uint32_t old = read(r);
  write(r, (old & ~mask) | (value & mask));
  return old;
}

void AmdNavi3xGc::select_queue(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) {
  using C = gc::GrbmGfxCntl;
  write<C>(C::kPipeid.place(pipe) | C::kMeid.place(me) | C::kVmid.place(vmid) | C::kQueueid.place(queue));
}

void AmdNavi3xGc::select_se(uint32_t se, uint32_t sa, uint32_t instance) {
  using I = gc::GrbmGfxIndex;
  write<I>(I::kSeIndex.place(se) | I::kSaIndex.place(sa) | I::kInstanceIndex.place(instance));
}

void AmdNavi3xGc::select_broadcast() { write<gc::GrbmGfxIndex>(kBroadcastAll); }

AddrConfig decode_addr_config(uint32_t value) {
  using A = gc::GbAddrConfig;
  AddrConfig c;
  c.raw = value;
  c.pipes = 1u << A::kNumPipes.take(value);
  c.packers = 1u << A::kNumPkrs.take(value);
  c.max_compressed_frags = 1u << A::kMaxCompressedFrags.take(value);
  c.rb_per_se = 1u << A::kNumRbPerSe.take(value);
  c.shader_engines = 1u << A::kNumShaderEngines.take(value);
  c.pipe_interleave_bytes = 1u << (8 + A::kPipeInterleaveSize.take(value));
  return c;
}

FixedConfig fixed_config(bool apu) {
  FixedConfig c;
  c.sc_hiz_tile_fifo_size = apu ? 0x80 : 0;
  c.sc_earlyz_tile_fifo_size = apu ? 0x300 : 0x4C0;
  return c;
}

namespace {

constexpr uint64_t low_bits64(uint32_t n) { return n >= 64 ? ~uint64_t{0} : (uint64_t{1} << n) - 1; }
constexpr uint32_t low_bits32(uint32_t n) { return n >= 32 ? ~uint32_t{0} : (uint32_t{1} << n) - 1; }

}  // namespace

bool read_active_units(AmdNavi3xGc& gc, const GcLimits& limits, ActiveUnits* out) {
  const uint32_t ses = limits.max_shader_engines, sas = limits.max_sh_per_se;
  if (ses == 0 || ses > kMaxShaderEngines || sas == 0 || sas > kMaxShPerSe) [[unlikely]] return false;
  if (limits.max_backends_per_se == 0 || uint64_t{limits.max_backends_per_se} * ses > 64) [[unlikely]] return false;
  if (limits.max_cu_per_sh > 32) [[unlikely]] return false;
  ActiveUnits units;

  // Render backends: the OR of both BACKEND_DISABLE fields; active within max_backends_per_se x max_shader_engines bits.
  using Rb = gc::CcRbBackendDisable;
  using UserRb = gc::GcUserRbBackendDisable;
  const uint32_t rb_disabled = Rb::kBackendDisable.take(gc.read<Rb>()) | UserRb::kBackendDisable.take(gc.read<UserRb>());
  units.rb_mask = low_bits64(limits.max_backends_per_se * ses) & ~uint64_t{rb_disabled};

  // Shader arrays, and no render backends on an SE whose arrays are all disabled.
  using Sa = gc::CcGcSaUnitDisable;
  using UserSa = gc::GcUserSaUnitDisable;
  const uint32_t sa_disabled = Sa::kSaDisable.take(gc.read<Sa>()) | UserSa::kSaDisable.take(gc.read<UserSa>());
  units.sa_mask = low_bits32(sas * ses) & ~sa_disabled;
  for (uint32_t se = 0; se < ses; ++se) {
    const uint32_t se_arrays = (units.sa_mask >> (se * sas)) & low_bits32(sas);
    if (se_arrays == 0) units.rb_mask &= ~(low_bits64(limits.max_backends_per_se) << (se * limits.max_backends_per_se));
  }
  units.rb_count = static_cast<uint32_t>(__builtin_popcountll(units.rb_mask));

  // WGPs per (SE, SA), 2 CUs each.
  using Wgp = gc::CcGcShaderArrayConfig;
  using UserWgp = gc::GcUserShaderArrayConfig;
  const uint32_t wgps_per_sa = limits.max_cu_per_sh / 2;
  for (uint32_t se = 0; se < ses; ++se) {
    for (uint32_t sa = 0; sa < sas; ++sa) {
      gc.select_se(se, sa, 0);
      const uint32_t disabled = Wgp::kInactiveWgps.take(gc.read<Wgp>()) | UserWgp::kInactiveWgps.take(gc.read<UserWgp>());
      const bool array_active = ((units.sa_mask >> (se * sas + sa)) & 1) != 0;
      const uint32_t active = array_active ? low_bits32(wgps_per_sa) & ~disabled : 0;
      units.wgp_mask[se][sa] = active;
      uint32_t cus = 0;
      for (uint32_t w = 0; w < wgps_per_sa; ++w) cus |= ((active >> w) & 1) * (3u << (2 * w));
      units.cu_bitmap[se % 4][(se / 4) * 2 + sa] = cus;
      units.cu_count += static_cast<uint32_t>(__builtin_popcount(cus));
    }
  }
  gc.select_broadcast();
  if (gc.faulted()) [[unlikely]] return false;
  *out = units;
  return true;
}

bool program_constants(AmdNavi3xGc& gc, const GcLimits& limits, uint32_t gfx_pipes, ConstantsResult* out) {
  ConstantsResult result;
  // 1. The GRBM read timeout.
  gc.set_field<gc::GrbmCntl>(gc::GrbmCntl::kReadTimeout, 0xFF);
  // 2. The unit masks.
  if (!read_active_units(gc, limits, &result.units)) [[unlikely]] return false;
  // 3. TA_CNTL2.TRUNCATE_COORD_MODE.
  result.truncate_coord_mode = gc::TaCntl2::kTruncateCoordMode.take(gc.read<gc::TaCntl2>()) != 0;
  // 4. DB_RING_CONTROL.COUNTER_CONTROL.
  gc.set_field<gc::DbRingControl>(gc::DbRingControl::kCounterControl, gfx_pipes == 2 ? 0 : 1);
  // 5. SH_MEM_CONFIG for every VMID, SH_MEM_BASES for VMIDs 1 to 15.
  for (uint32_t vmid = 0; vmid < kVmidCount; ++vmid) {
    gc.select_queue(0, 0, 0, vmid);
    gc.write<gc::ShMemConfig>(kShMemConfig);
    if (vmid != 0) gc.write<gc::ShMemBases>(kShMemBasesGraphics);
  }
  gc.select_none();
  // 6. The compute VMIDs 8 to 15, with the trap handler enabled.
  for (uint32_t vmid = kFirstComputeVmid; vmid < kVmidCount; ++vmid) {
    gc.select_queue(0, 0, 0, vmid);
    gc.write<gc::ShMemConfig>(kShMemConfig);
    gc.write<gc::ShMemBases>(kShMemBasesCompute);
    gc.set_field<gc::SpiGdbgPerVmidCntl>(gc::SpiGdbgPerVmidCntl::kTrapEn, 1);
  }
  gc.select_none();
  // 7. GDS, GWS and OA of VMIDs 1 to 15 to 0 (VMID 0 keeps its access for the firmware's save and restore).
  for (uint32_t vmid = 1; vmid < kVmidCount; ++vmid) {
    gc.write(AmdNavi3xGc::offset(gc.at<gc::GdsVmid0Base>(), 2 * vmid), 0);
    gc.write(AmdNavi3xGc::offset(gc.at<gc::GdsVmid0Size>(), 2 * vmid), 0);
    gc.write(AmdNavi3xGc::offset(gc.at<gc::GdsGwsVmid0>(), vmid), 0);
    gc.write(AmdNavi3xGc::offset(gc.at<gc::GdsOaVmid0>(), vmid), 0);
  }
  // 8. The L2 channel harvest.
  using Tcc = gc::CgtsTccDisable;
  const uint32_t tcc = gc.read<Tcc>() | gc.read<gc::CgtsUserTccDisable>();
  result.tcc_disabled = Tcc::kTccDisable.take(tcc) | (Tcc::kHiTccDisable.take(tcc) << 16);
  if (gc.faulted()) [[unlikely]] return false;
  *out = result;
  return true;
}

namespace {

uint32_t apply_list(AmdNavi3xGc& gc, ArrayView<const tables::Golden> list) {
  const uint32_t header = static_cast<uint32_t>(gc.header());
  uint32_t count = 0;
  for (const tables::Golden& g : list) {
    const reg::Reg r = g.at[header];
    if (g.mask == 0xFFFFFFFF) gc.write(r, g.value);
    else (void)gc.update(r, g.mask, g.value);
    ++count;
  }
  return count;
}

}  // namespace

bool apply_golden(AmdNavi3xGc& gc, amd_core::IpVersion version, bool sriov, uint32_t* written) {
  if (version.major != 11) [[unlikely]] return false;
  uint32_t count = 0;
  if (!sriov) {
    const uint32_t base = version.base();
    if (base == amd_core::ip_version(11, 0, 1) || base == amd_core::ip_version(11, 0, 4)) count += apply_list(gc, tables::kGoldenGc1101);
    count += apply_list(gc, tables::kGoldenGc110);
  }
  if (written) *written = count;
  return !gc.faulted();
}

}  // namespace hardware::amd_navi3x
