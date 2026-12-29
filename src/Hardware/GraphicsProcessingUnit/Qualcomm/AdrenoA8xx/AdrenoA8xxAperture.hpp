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

// The pipe and slice aperture of host register accesses (docs/Hardware/Qualcomm/AdrenoA8xx.md section 6, "Pipe and slice aperture").
//
// Many CP and front-end registers exist once per pipe and some once per slice at the same offset; CP_APERTURE_CNTL_HOST chooses which copy a host
// access reaches. The aperture is shared state, so every access through it is a select-access-clear under one lock:
//
//   AdrenoA8xxAperture::Scope scope(aperture);    // takes the lock
//   scope.select(Pipe::Br);                       // PIPEID = BR, SLICEID 0, USESLICEID 0 (unsliced register through a pipe)
//   scope.write(reg::gpu::kCpProtectCntlPipe, v);
//   // ~Scope: back to the global view (pipe NONE), then the lock is released
//
// The selections follow KGSL's table of section 6: select() for unsliced registers through a pipe (SLICEID 0), select_for_read() for the power-up
// list reads and fault status (SLICEID = the first enabled slice), select_slice() for one slice's copy (USESLICEID 1), and the global view with the
// first enabled slice in SLICEID (decision: the document notes that slice 0 may be fused off and that the first enabled slice is safe whichever way
// the hardware treats SLICEID while USESLICEID is 0; with slice 0 enabled it is Linux's 0).
//
// The last value written is cached and an unchanged value is not written again (Linux). power_lost() forgets it: the register resets with GX.
// Every aperture write is followed by a full barrier before the selected register is touched (KGSL).
//
// Locking: a kernel::Mutex. The unit's fast interrupt routine never uses the aperture (it reads and clears RBBM_INT_0_STATUS only); the per-pipe
// fault registers are read by the deferred half, in a thread, under this lock. The lock is not recursive: never open a second Scope inside one.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsInit.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::adreno_a8xx {

// The CP_APERTURE_CNTL_HOST / _GMU / _CD value (section 5, "Field layouts used by the kernel"), from the generated shared field layout.
constexpr uint32_t aperture_value(Pipe pipe, uint32_t slice, bool use_slice, uint32_t cluster = 0, uint32_t context = 0) {
  return reg::kApertureContextid3d.place(context) | reg::kApertureClusterid.place(cluster) |
         reg::kAperturePipeid.place(static_cast<uint32_t>(pipe)) | reg::kApertureSliceid.place(slice) |
         (use_slice ? reg::kApertureUsesliceid : 0u);
}
// The pipe of AdrenoCommandStream's numbering (CpPipe: BR, BV, LPAC, AQE0, AQE1, DDE0, DDE1) as an A8xx pipe id.
constexpr Pipe pipe_of(adreno_cs::CpPipe pipe) { return static_cast<Pipe>(static_cast<uint32_t>(pipe) + 1u); }

class AdrenoA8xxAperture {
 public:
  explicit AdrenoA8xxAperture(driver::IRegisterSpace& gpu) : gpu_(gpu) {}
  AdrenoA8xxAperture(const AdrenoA8xxAperture&) = delete;
  AdrenoA8xxAperture& operator=(const AdrenoA8xxAperture&) = delete;

  // The enabled-slice mask once it is known (after GMU boot); until then slice 0 is taken as the first slice. A mask of 0 is refused.
  [[nodiscard]] bool set_slice_mask(uint32_t mask);
  uint32_t slice_mask() const { return slice_mask_; }
  uint32_t first_slice() const { return first_slice_; }
  // GX lost power: the register is back at its reset value, the cached value is not to be trusted (KGSL resets it at every hardware init).
  void power_lost();
  // The value last written (for tests and dumps). kUnknown after power_lost().
  static constexpr uint32_t kUnknown = 0xffffffffu;
  uint32_t cached() const { return cached_; }
  uint32_t writes() const { return writes_; }
  // The GPU block without the lock, for the registers that are not reached through the aperture (the RBBM interrupt registers the fast interrupt
  // routine reads and clears while a thread may hold a pipe selection). Never use it for a CP or front-end register.
  driver::IRegisterSpace& unbanked() { return gpu_; }

  class Scope final : public adreno_cs::IPipeAperture {
   public:
    explicit Scope(AdrenoA8xxAperture& aperture);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

    // Unsliced register through `pipe` (non-context lists, protect, UBWC, IB pointers).
    void select(Pipe pipe);
    // Pipe and the first enabled slice in SLICEID, USESLICEID 0 (power-up list reads, fault status reads).
    void select_for_read(Pipe pipe);
    // One slice's copy of a per-slice register (USESLICEID 1). False (nothing written) for a slice that is not enabled.
    [[nodiscard]] bool select_slice(Pipe pipe, uint32_t slice);
    // The state capture's selections (section 15, "GPU state capture"): an unsliced register group of `cluster` (bits 11:8) and `context`
    // (CONTEXTID3D, bits 5:4) through `pipe` (SLICEID 0, USESLICEID 0), and one slice's copy of such a group (USESLICEID 1; false, nothing
    // written, for a slice that is not enabled).
    void select_cluster(Pipe pipe, uint32_t cluster, uint32_t context);
    [[nodiscard]] bool select_slice_cluster(Pipe pipe, uint32_t slice, uint32_t cluster, uint32_t context);
    // The global view (pipe NONE, first enabled slice).
    void clear();
    // Someone wrote CP_APERTURE_CNTL_HOST behind this object's back while the scope held the lock (AdrenoGmu's power-up-list fill selects the
    // pipes itself): the cached value is forgotten, so the next selection is written for certain.
    void forget() { a_.cached_ = kUnknown; }
    // adreno_cs::IPipeAperture: lets the command-stream unit's sequences (protect, APRIV) select pipes inside this scope.
    void select(adreno_cs::CpPipe pipe) override { select(pipe_of(pipe)); }

    uint32_t read(uint32_t reg) { return a_.gpu_.read32(uint64_t{reg} * 4); }
    void write(uint32_t reg, uint32_t value) { a_.gpu_.write32(uint64_t{reg} * 4, value); }
    // Two dwords, low first (the 64-bit registers of the register database).
    void write64(uint32_t reg, uint64_t value) {
      write(reg, static_cast<uint32_t>(value));
      write(reg + 1, static_cast<uint32_t>(value >> 32));
    }
    driver::IRegisterSpace& space() { return a_.gpu_; }

   private:
    AdrenoA8xxAperture& a_;
  };

 private:
  void set(uint32_t value);
  driver::IRegisterSpace& gpu_;
  kernel::Mutex lock_;
  uint32_t cached_ = kUnknown;
  uint32_t slice_mask_ = 1, first_slice_ = 0;
  uint32_t writes_ = 0;
};

}  // namespace hardware::adreno_a8xx
