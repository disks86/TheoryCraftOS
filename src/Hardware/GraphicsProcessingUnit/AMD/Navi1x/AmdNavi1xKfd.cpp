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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xKfd.hpp"

namespace hardware::amd_navi1x {

namespace {
constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kVmids = 16;
constexpr uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
}  // namespace

KfdDeviceInfo kfd_device_info(Chip chip, uint32_t mec_firmware_version) {
  KfdDeviceInfo info;
  info.gfx_target_version = chip_info(chip).kfd_target_version;
  info.needs_pci_atomics = mec_firmware_version < kKfdNoAtomicMecVersion;
  info.compute_on_vf = chip == Chip::kNavi12;
  info.watch_points = kKfdWatchPoints;
  return info;
}

Optional<amd_core::KfdNodeSizes> kfd_queue_sizes(Chip chip, uint32_t active_cus, uint32_t page_bytes) {
  if (active_cus == 0) [[unlikely]] return {};
  const ChipInfo& c = chip_info(chip);
  amd_core::KfdNodeShape shape;
  shape.gfx_target_version = c.kfd_target_version;
  shape.cu_per_xcc = active_cus;
  shape.array_count = c.gc_info.shader_engines * c.gc_info.sh_per_se;
  shape.simd_arrays_per_engine = c.gc_info.sh_per_se;
  shape.lds_size_kb = c.gc_info.lds_kib;
  shape.page_bytes = page_bytes;
  Optional<amd_core::KfdNodeSizes> sizes = amd_core::kfd_node_sizes(shape);
  if (!sizes.has_value() || !sizes->cwsr) [[unlikely]] return {};
  return sizes;
}

bool program_trap_handler(AmdNavi1xGc& gc, uint32_t vmid, uint64_t tba) {
  if (vmid == 0 || vmid >= kVmids || (tba & 0xFFFu) != 0 || tba >= kAddressLimit || kAddressLimit - tba < kTrapBufferBytes) [[unlikely]] {
    return false;
  }
  const uint64_t tma = trap_tma(tba);
  gc.with_queue(0, 0, 0, vmid, [&] {
    gc.write(kSqShaderTbaLo, lo32(tba >> 8));
    gc.write(kSqShaderTbaHi, lo32(tba >> 40) | kSqShaderTbaHiTrapEn);
    gc.write(kSqShaderTmaLo, lo32(tma >> 8));
    gc.write(kSqShaderTmaHi, lo32(tma >> 40));
  });
  return true;
}

// --- debugger -------------------------------------------------------------------------------------------------------------------------

void AmdNavi1xDebugger::stall_locked(uint32_t vmid, bool on) {
  // STALL_VMID [16:1] = 1 << vmid; the register is read 110 times so that the write takes effect before the caller goes on.
  gc_.write(dbg::kSpiGdbgWaveCntl, on ? (1u << vmid) << 1 : 0u);
  if (!on) return;
  for (uint32_t i = 0; i < dbg::kStallSettleReads; ++i) (void)gc_.read(dbg::kSpiGdbgWaveCntl);
}

DebugStatus AmdNavi1xDebugger::stall(uint32_t vmid, bool on) {
  if (vmid >= kVmids) [[unlikely]] return DebugStatus::kBadArgument;
  kernel::ScopedMutex guard(lock_);
  stall_locked(vmid, on);
  return DebugStatus::kOk;
}

DebugStatus AmdNavi1xDebugger::enable_trap(uint32_t vmid, bool restore) {
  if (vmid >= kVmids) [[unlikely]] return DebugStatus::kBadArgument;
  kernel::ScopedMutex guard(lock_);
  stall_locked(vmid, true);
  if (restore) {
    gc_.write(dbg::kSpiGdbgTrapConfig,
              reg::gc::kSpiGdbgTrapConfig_VmidSel.place(1u << vmid) | reg::gc::kSpiGdbgTrapConfig_TrapEn.place(1));
    gc_.write(dbg::kSpiGdbgTrapData0, 0);
    gc_.write(dbg::kSpiGdbgTrapData1, 0);
  } else {
    gc_.write(dbg::kSpiGdbgTrapMask, 0);
  }
  stall_locked(vmid, false);
  return DebugStatus::kOk;
}

DebugStatus AmdNavi1xDebugger::disable_trap(uint32_t vmid) {
  if (vmid >= kVmids) [[unlikely]] return DebugStatus::kBadArgument;
  kernel::ScopedMutex guard(lock_);
  stall_locked(vmid, true);
  gc_.write(dbg::kSpiGdbgTrapMask, 0);
  stall_locked(vmid, false);
  return DebugStatus::kOk;
}

DebugStatus AmdNavi1xDebugger::override_exceptions(uint32_t vmid, uint32_t mode, uint32_t requested, uint32_t request_mask,
                                                   uint32_t* previous) {
  if (vmid >= kVmids || mode > dbg::kOverrideReplace) [[unlikely]] return DebugStatus::kBadArgument;
  if (mode != dbg::kOverrideOr || ((requested | request_mask) & ~dbg::kAddressWatchException) != 0) [[unlikely]] {
    return DebugStatus::kUnsupported;
  }
  kernel::ScopedMutex guard(lock_);
  const uint32_t saved = gc_.read(dbg::kSpiGdbgWaveCntl);
  stall_locked(vmid, true);
  const uint32_t old = gc_.read(dbg::kSpiGdbgTrapMask) & dbg::kExcpEnMask;
  const uint32_t excp = ((requested & request_mask) | (old & ~request_mask)) & dbg::kExcpEnMask;
  gc_.write(dbg::kSpiGdbgTrapMask, excp);   // REPLACE = 0: the OR mode, the only one accepted above
  // The saved stall state goes back (a stall set by the launch-mode request stays set).
  gc_.write(dbg::kSpiGdbgWaveCntl, saved);
  if (previous != nullptr) *previous = old;
  return DebugStatus::kOk;
}

DebugStatus AmdNavi1xDebugger::set_launch_mode(uint32_t vmid, uint32_t mode) {
  if (vmid >= kVmids || mode > 3) [[unlikely]] return DebugStatus::kBadArgument;
  kernel::ScopedMutex guard(lock_);
  stall_locked(vmid, true);
  const uint32_t value = mode == 0 ? 0u : (1u << vmid) | mode << dbg::kWaveCntl2ModeShift;
  gc_.write(dbg::kSpiGdbgWaveCntl2, value);
  stall_locked(vmid, false);
  return DebugStatus::kOk;
}

DebugStatus AmdNavi1xDebugger::set_watch(uint32_t id, uint32_t vmid, uint64_t address, uint64_t mask, uint32_t mode) {
  if (id >= kKfdWatchPoints || vmid >= kVmids || mode > 3 || address >= kAddressLimit || mask >= kAddressLimit) [[unlikely]] {
    return DebugStatus::kBadArgument;
  }
  const uint32_t common = vmid << dbg::kWatchVmidShift | mode << dbg::kWatchModeShift;
  const uint32_t tcp_cntl = common | (lo32(mask >> dbg::kTcpMaskShift) & dbg::kTcpMaskBits);
  const uint32_t sq_cntl = common | (lo32(mask >> dbg::kSqMaskShift) & dbg::kSqMaskBits);
  const uint32_t high = lo32(address >> 32) & 0xFFFFu, low = lo32(address);
  kernel::ScopedMutex guard(lock_);
  // CNTL without VALID, the address, then CNTL with VALID, in both copies.
  gc_.write(tcp_watch(id, 2), tcp_cntl);
  gc_.write(sq_watch(id, 2), sq_cntl);
  gc_.write(tcp_watch(id, 0), high);
  gc_.write(sq_watch(id, 0), high);
  gc_.write(tcp_watch(id, 1), low);
  gc_.write(sq_watch(id, 1), low);
  gc_.write(tcp_watch(id, 2), tcp_cntl | dbg::kWatchValid);
  gc_.write(sq_watch(id, 2), sq_cntl | dbg::kWatchValid);
  return DebugStatus::kOk;
}

DebugStatus AmdNavi1xDebugger::clear_watch(uint32_t id) {
  if (id >= kKfdWatchPoints) [[unlikely]] return DebugStatus::kBadArgument;
  kernel::ScopedMutex guard(lock_);
  gc_.write(tcp_watch(id, 2), 0);
  gc_.write(sq_watch(id, 2), 0);
  return DebugStatus::kOk;
}

}  // namespace hardware::amd_navi1x
