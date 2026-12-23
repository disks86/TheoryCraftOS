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

// GC register access (Navi3x.md sections 5 and 6) and the parts of GC hardware init that only read and write registers (7.3 steps 4 and
// 9, 7.6): the GB_ADDR_CONFIG decode, the fixed configuration values, the render-backend / shader-array / WGP masks with the CU bitmap,
// the TCC harvest, and the "constants" step (read timeout, SH_MEM apertures per VMID, the compute VMIDs, the GDS VMID registers).
//
// Locking: GRBM_GFX_CNTL and GRBM_GFX_INDEX bank other registers for every core that touches GC. AmdNavi3xGc does not lock: whoever owns
// the GC (the device's bring-up thread, or the holder of its GC lock) calls these functions, and every function that selects a bank
// selects 0 / broadcast again before it returns, also on its failure paths.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRegisters.hpp"

namespace hardware::amd_navi3x {

// GC registers in the register BAR, through the header of the chip in hand. An access past the BAR reads all-ones and is not written; it
// is remembered in `faulted()` (MmioRegisterSpace would stop the OS on it).
class AmdNavi3xGc {
 public:
  AmdNavi3xGc(driver::IRegisterSpace& mmio, reg::GcHeader header) : mmio_(mmio), header_(header) {}

  reg::GcHeader header() const { return header_; }
  driver::IRegisterSpace& mmio() { return mmio_; }

  uint32_t read(reg::Reg r);
  void write(reg::Reg r, uint32_t value);
  // Read-modify-write of the bits in `mask`; returns the old value.
  uint32_t update(reg::Reg r, uint32_t mask, uint32_t value);
  // A register at `index` dwords past `r` (per-VMID and per-engine families with a stride).
  static constexpr reg::Reg offset(reg::Reg r, uint32_t dwords) { return reg::Reg{r.segment, r.index + dwords}; }

  template <class R> reg::Reg at() const { return R::at(header_); }
  template <class R> uint32_t read() { return read(R::at(header_)); }
  template <class R> void write(uint32_t value) { write(R::at(header_), value); }
  template <class R> uint32_t update(uint32_t mask, uint32_t value) { return update(R::at(header_), mask, value); }
  template <class R> void set_field(driver::RegisterField field, uint32_t value) {
    (void)update(R::at(header_), static_cast<uint32_t>(field.mask()), static_cast<uint32_t>(field.place(value)));
  }

  // GRBM_GFX_CNTL: (ME, pipe, queue, VMID); select_queue(0, 0, 0, 0) is "select 0".
  void select_queue(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);
  void select_none() { select_queue(0, 0, 0, 0); }
  // GRBM_GFX_INDEX: one SE / SA / instance, or every one (0xE0000000).
  void select_se(uint32_t se, uint32_t sa, uint32_t instance);
  void select_broadcast();
  static constexpr uint32_t kBroadcastAll = 0xE0000000;

  bool faulted() const { return faulted_; }

 private:
  [[nodiscard]] bool reachable(reg::Reg r) const;

  driver::IRegisterSpace& mmio_;
  reg::GcHeader header_;
  bool faulted_ = false;
};

// --- 7.3 step 4 ----------------------------------------------------------------------------------------------------------------------
struct AddrConfig {
  uint32_t raw = 0;
  uint32_t pipes = 0, packers = 0, max_compressed_frags = 0, rb_per_se = 0, shader_engines = 0, pipe_interleave_bytes = 0;
};
AddrConfig decode_addr_config(uint32_t gb_addr_config);

struct FixedConfig {
  uint32_t hw_contexts = 8;
  uint32_t sc_prim_fifo_size_frontend = 0x20, sc_prim_fifo_size_backend = 0x100;
  uint32_t sc_hiz_tile_fifo_size = 0, sc_earlyz_tile_fifo_size = 0;
};
FixedConfig fixed_config(bool apu);

// --- 7.6 -----------------------------------------------------------------------------------------------------------------------------
// The limits of the `gc_info` table of IP discovery. The register layout has room for 4 SEs and 2 SAs per SE (section 3); the CU bitmap
// reported to user space is indexed [se % 4][(se / 4) * 2 + sa], so up to 8 SEs fit it.
struct GcLimits {
  uint32_t max_shader_engines = 0, max_sh_per_se = 0, max_backends_per_se = 0, max_cu_per_sh = 0;
};
inline constexpr uint32_t kMaxShaderEngines = 8, kMaxShPerSe = 2;

struct ActiveUnits {
  uint64_t rb_mask = 0;          // active render backends, max_backends_per_se bits per SE
  uint32_t rb_count = 0;
  uint32_t sa_mask = 0;          // active shader arrays, max_sh_per_se bits per SE
  uint32_t wgp_mask[kMaxShaderEngines][kMaxShPerSe] = {};   // active WGPs of each (SE, SA)
  uint32_t cu_bitmap[4][4] = {};                             // 2 CUs per active WGP, indexed as user space reads it
  uint32_t cu_count = 0;
};
// Reads the disable registers (the WGP ones with each SE and SA selected; broadcast again afterwards). False when the limits do not fit
// the masks (more than 8 SEs, 2 SAs per SE, 64 render backends or 32 CUs per SA) or when a register was out of reach.
[[nodiscard]] bool read_active_units(AmdNavi3xGc& gc, const GcLimits& limits, ActiveUnits* out);

// --- 7.3 step 9 ----------------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kShMemConfig = 0x0000C00C;       // ADDRESS_MODE 0 (64-bit) | ALIGNMENT_MODE 3 (unaligned) | INITIAL_INST_PREFETCH 3
inline constexpr uint32_t kShMemBasesGraphics = 0x20001000;   // SHARED_BASE 0x2000, PRIVATE_BASE 0x1000 (VMIDs 1 to 15)
inline constexpr uint32_t kShMemBasesCompute = 0x00010002;    // SHARED_BASE 1, PRIVATE_BASE 2 (KFD VMIDs 8 to 15)
inline constexpr uint32_t kFirstComputeVmid = 8, kVmidCount = 16;

struct ConstantsResult {
  ActiveUnits units;
  bool truncate_coord_mode = false;   // TA_CNTL2.TRUNCATE_COORD_MODE (user space asks for it)
  uint32_t tcc_disabled = 0;          // TCC_DISABLE | HI_TCC_DISABLE << 16 of CGTS_TCC_DISABLE | CGTS_USER_TCC_DISABLE
};
// The whole of step 9 in its order. `gfx_pipes` is the number of gfx pipes in use (DB_RING_CONTROL.COUNTER_CONTROL = 0 for 2, else 1).
[[nodiscard]] bool program_constants(AmdNavi3xGc& gc, const GcLimits& limits, uint32_t gfx_pipes, ConstantsResult* out);

// --- 7.3 step 7, 16.1 ---------------------------------------------------------------------------------------------------------------
// The golden settings: on GC 11.0.1 and 11.0.4 first the gc_11_0_1 list, then on every GC 11 part the gc_11_0 list (16.1, which the unit
// follows where the companion says gc_11_0 applies to "every other" GC: see the status file). Each is a read-modify-write, or a plain write
// where the mask is 0xFFFFFFFF; the register index is the one of the chip's header. Nothing is written under SR-IOV. `written` (optional)
// counts the registers written. False for a version that is not GC 11, or when a register was out of reach.
[[nodiscard]] bool apply_golden(AmdNavi3xGc& gc, amd_core::IpVersion version, bool sriov, uint32_t* written = nullptr);

}  // namespace hardware::amd_navi3x
