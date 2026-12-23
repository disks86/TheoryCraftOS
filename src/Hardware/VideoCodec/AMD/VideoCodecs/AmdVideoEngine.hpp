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

// What every bring-up sequence of the AMD video unit stands on (docs/Hardware/AMD/VideoCodecs.md sections 4.1 and 6):
//
// - AmdVideoRegisters: the registers of one engine instance by their generated name (reg::Reg). On SI/CIK/VI the dword offsets index the
//   GPU's register BAR directly; on SOC15 and later the caller passes the instance's IP base per segment (from IP discovery) and the byte
//   offset is (base[segment] + dword) x 4. An access that would leave the space, or that names a segment without a base, is not made: a
//   read answers all-ones, a write is dropped, and fault() turns true, which every sequence checks before it reports success.
// - AmdVideoPlatform: what the GPU family unit owns around the engine: the UVD context index space (UVD_CTX_INDEX/DATA, serialized by the
//   family unit with its other indirect spaces), SRBM_SOFT_RESET.SOFT_RESET_UVD, the SMC's UVD power-gating status, SRBM_STATUS2.VCE_BUSY
//   and GRBM_GFX_INDEX (shared with graphics, so the family unit holds its lock from select_vce_pipe() to restore_vce_pipe()).
// - the bounded register waits the sequences use, every one through the ITimeSource the unit was given.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRegisters.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video {

// The result of a bring-up, stop or power sequence.
enum class EngineStatus : uint8_t {
  Ok,
  BadConfig,          // the configuration cannot be programmed (size, alignment, address range, missing register): nothing was written
  RegisterFault,      // a register the sequence needed lies outside the space or its segment has no base (fault())
  FirmwareTimeout,    // the firmware validation (UVD 3.1 key, VCE 1.0 signature) did not finish in time
  FirmwareRejected,   // the validation finished without PASS
  BootTimeout,        // the VCPU / ECPU never reported its firmware running after every reset attempt
  Busy,               // a stop found the engine still working and left it running (VCE 1.0/2.0)
  Unsupported,        // the document lacks a fact the sequence needs (status file, open gaps)
  PowerTimeout,       // a power-gating status (PGFSM, IPX DLDO, DPG pause) never reached the requested state
  LoadFailed,         // the PSP refused a load the sequence asked of it (DPG SRAM image)
};
const char* engine_status_name(EngineStatus status);

class AmdVideoRegisters {
 public:
  // `bases`: the IP base (in dwords) of each segment for SOC15 parts; empty for SI/CIK/VI, whose offsets are absolute.
  explicit AmdVideoRegisters(driver::IRegisterSpace& space, ArrayView<const uint32_t> bases = {}) : space_(space), bases_(bases) {}

  [[nodiscard]] bool byte_offset(reg::Reg r, uint64_t* out) const;
  // The register `delta` dwords away from `r` (delta may be negative: JPEG 4.0.3 / 5.0.x reach the copies of their JRBC0 and JMI0
  // registers for ring k at JRBC0 + 0x40 x k - 0xc80, which lies below segment 1's base). The absolute dword base[segment] + dword + delta
  // is re-expressed against a segment whose base does not exceed it. False when the result would be negative or the segment has no base.
  [[nodiscard]] bool displaced(reg::Reg r, int32_t delta, reg::Reg* out) const;
  uint32_t read(reg::Reg r);
  void write(reg::Reg r, uint32_t value);
  // (old & ~mask) | (value & mask); returns the old value.
  uint32_t update(reg::Reg r, uint32_t mask, uint32_t value);
  void set_bits(reg::Reg r, uint32_t bits) { (void)update(r, bits, bits); }
  void clear_bits(reg::Reg r, uint32_t bits) { (void)update(r, bits, 0); }
  // A register given only by its dword offset (in segment 0), for the few registers that no header names (0x3D49, quirk 21).
  uint32_t read_dword(uint32_t dword) { return read(reg::Reg{dword, 0, false}); }
  void write_dword(uint32_t dword, uint32_t value) { write(reg::Reg{dword, 0, false}, value); }

  bool fault() const { return fault_; }
  void clear_fault() { fault_ = false; }
  driver::IRegisterSpace& space() { return space_; }

 private:
  driver::IRegisterSpace& space_;
  ArrayView<const uint32_t> bases_;
  bool fault_ = false;
};

class AmdVideoPlatform {
 public:
  // UVD context space of SI/CIK/VI (index masked with 0x1FF by the implementation).
  virtual uint32_t uvd_context_read(uint32_t index) = 0;
  virtual void uvd_context_write(uint32_t index, uint32_t value) = 0;
  // SRBM_SOFT_RESET.SOFT_RESET_UVD (SI/CIK/VI): true asserts the reset of the whole UVD block, false releases it.
  virtual void uvd_block_reset(bool assert) = 0;
  // CIK: CURRENT_PG_STATUS.UVD_PG_STATUS from the SMC index space: true while UVD is power-gated.
  virtual bool uvd_power_gated() = 0;
  // SRBM_STATUS2.VCE_BUSY (CIK and SI): true while the VCE block reports busy.
  virtual bool vce_busy() = 0;
  // GRBM_GFX_INDEX.VCE_INSTANCE = pipe with SE and SH broadcast set; the family unit takes its GRBM lock here. False: the pipe cannot be
  // selected (nothing is locked then).
  [[nodiscard]] virtual bool select_vce_pipe(uint32_t pipe) = 0;
  // GRBM_GFX_INDEX back to its broadcast default, and the lock released.
  virtual void restore_vce_pipe() = 0;

 protected:
  AmdVideoPlatform() = default;
  ~AmdVideoPlatform() = default;
};

// The GPU's doorbell aperture (4.2), mapped by the family unit: one 32-bit write to the dword `index` of the aperture. The indices come
// from the catalog's doorbell tables (bare metal or SR-IOV).
class AmdVideoDoorbells {
 public:
  virtual void write32(uint32_t index, uint32_t value) = 0;

 protected:
  AmdVideoDoorbells() = default;
  ~AmdVideoDoorbells() = default;
};

// Reads `r` up to `reads` times with `interval_us` between two reads; true as soon as (value & mask) == want. No wait after the last read.
// An all-ones read is no answer: every status these waits read has reserved bits, so all-ones means a device that is powered off or gone.
[[nodiscard]] bool wait_equal(AmdVideoRegisters& regs, driver::ITimeSource& time, reg::Reg r, uint32_t mask, uint32_t want, uint32_t reads,
                              uint32_t interval_us);
// The same, true as soon as any bit of `mask` reads set.
[[nodiscard]] bool wait_any(AmdVideoRegisters& regs, driver::ITimeSource& time, reg::Reg r, uint32_t mask, uint32_t reads, uint32_t interval_us);

// log2 of a ring size in bytes, for RB_BUFSZ: the size must be a power of two from 256 bytes (16 x the 16-dword alignment) to 8 MiB (the
// pointer registers hold dword offsets in bits 22:4, so a larger ring could not be addressed).
[[nodiscard]] bool ring_order(uint32_t ring_bytes, uint32_t* order);

}  // namespace hardware::amd_video
