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

// The index registers of a VMware SVGA device (docs/Hardware/VMware/Svga.md 6.1, 6.3), the same for both PCI personalities:
//
//   SVGA II (15AD:0405): an I/O BAR with the index port at +0, the value port at +1 and the IRQ status port at +8. Every register access is an index
//                        write followed by a value access, and two CPUs must not interleave theirs: one lock is held around each pair.
//   SVGA3   (15AD:0406): an MMIO BAR with register n at byte 4 n and the IRQ status in register 82. Single accesses need no lock.
//
// Sequences that select and then access (DEV_CAP, DISPLAY_ID then DISPLAY_*, CURSOR4_* then SUBMIT) take the same lock on both: Locked gives them the
// registers with it held. The IRQ status is reached without the lock (a single access on both personalities), so the interrupt routine may use it.
//
// Lock order: this is the innermost lock of the unit; nothing is called with it held.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::vmw_svga {

enum class Personality : uint8_t {
  Svga2,   // 15AD:0405: I/O ports, FIFO
  Svga3,   // 15AD:0406: MMIO, command buffers only
};

inline constexpr uint16_t kPciVendor = 0x15AD;
inline constexpr uint16_t kPciDeviceSvga2 = 0x0405;
inline constexpr uint16_t kPciDeviceSvga3 = 0x0406;

class VmwSvgaRegisterFile {
 public:
  // `space` is the SVGA II I/O BAR (at least 9 ports, the IRQ status port included) or the SVGA3 register BAR (at least 4 * 85 bytes).
  VmwSvgaRegisterFile(Personality personality, driver::IRegisterSpace& space) : personality_(personality), space_(space) {}
  VmwSvgaRegisterFile(const VmwSvgaRegisterFile&) = delete;
  VmwSvgaRegisterFile& operator=(const VmwSvgaRegisterFile&) = delete;

  Personality personality() const { return personality_; }
  // Whether `space` is large enough for every register the unit uses (checked once by the caller before the first access).
  [[nodiscard]] bool space_fits() const;

  uint32_t read(uint32_t index);
  void write(uint32_t index, uint32_t value);
  // SVGA_REG_DEV_CAP: select `index`, read the value back, under the lock (6.3).
  uint32_t read_dev_cap(uint32_t index);

  // The interrupt status (SVGA II port BAR0 + 8, SVGA3 register 82): read pending flags, and acknowledge by writing them back. No lock: safe in the
  // fast interrupt routine.
  uint32_t irq_status();
  void acknowledge_irq(uint32_t flags);

  // The registers with the lock held, for a sequence the device reads as a group.
  class Locked {
   public:
    explicit Locked(VmwSvgaRegisterFile& file) : file_(file) { file_.mutex_.lock(); }
    ~Locked() { file_.mutex_.unlock(); }
    Locked(const Locked&) = delete;
    Locked& operator=(const Locked&) = delete;
    uint32_t read(uint32_t index) { return file_.raw_read(index); }
    void write(uint32_t index, uint32_t value) { file_.raw_write(index, value); }

   private:
    VmwSvgaRegisterFile& file_;
  };

 private:
  uint32_t raw_read(uint32_t index);
  void raw_write(uint32_t index, uint32_t value);

  Personality personality_;
  driver::IRegisterSpace& space_;
  kernel::Mutex mutex_;
};

// I/O-port offsets inside the SVGA II BAR0 (Svga.Registers.md, "Port offsets").
inline constexpr uint32_t kIndexPort = 0, kValuePort = 1, kBiosPort = 2, kIrqStatusPort = 8;
inline constexpr uint64_t kPortSpaceBytes = 16;

}  // namespace hardware::vmw_svga
