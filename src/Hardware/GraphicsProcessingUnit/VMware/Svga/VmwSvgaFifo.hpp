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

// The SVGA II command FIFO (Svga.md 5.4, 7.1 step 14.4, 10.2): the ring of FIFO memory bytes [MIN, MAX) that the guest fills from NEXT_CMD and the
// device drains up to STOP.
//
//   configure()  the set-up of 7.1 step 14.4, CONFIG_DONE included, with the read-back check.
//   write()      one or more whole commands: reserve (waiting for space), copy, publish, ping. In place only with SVGA_FIFO_CAP_RESERVE (or for one
//                dword); otherwise the bytes are published one dword at a time, so the device never sees a partly written command, also when the
//                command wraps from MAX to MIN.
//   ping()       the doorbell: FIFO BUSY 0 -> 1 by compare-and-exchange, SVGA_REG_SYNC only if it was 0.
//   (Waiting for the device to go idle, SYNC then BUSY, is wait_device_idle() in VmwSvgaEnable.hpp: it is the same on SVGA3.)
//
// Waiting for space: the device is pinged with SVGA_SYNC_FIFOFULL, then either the waiter set with set_waiter() is asked to sleep until FIFO progress
// (the interrupt path, SVGA_IRQFLAG_FIFO_PROGRESS) or, without one, SVGA_REG_BUSY is read once (which lets the host process commands) and the space is
// checked again after a tick of the ITimeSource. After 3 seconds the device is taken to be locked up (Linux's limit).
//
// One writer at a time: write() and ping() take the FIFO's own lock, which is held around register accesses (the register file's lock is
// inner). Not for interrupt context.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFifoMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisterFile.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

// Sleeps until the device reports FIFO progress or `timeout_us` pass. True if progress was reported (the caller checks the space again either way).
class IVmwSvgaFifoWaiter {
 public:
  virtual bool wait_for_fifo_progress(uint64_t timeout_us) = 0;

 protected:
  constexpr IVmwSvgaFifoWaiter() = default;
  ~IVmwSvgaFifoWaiter() = default;
};

enum class FifoSetupStatus : uint8_t {
  Ok,
  NoMemory,        // no FIFO memory mapped, or SVGA_REG_MEM_SIZE larger than it
  TooSmall,        // MAX - MIN below 10 KiB, or MIN >= MAX after the set-up
  ReadBackWrong,   // MIN or MAX read back differ from what was written
};
const char* fifo_setup_status_name(FifoSetupStatus status);

enum class FifoStatus : uint8_t {
  Ok,
  NotConfigured,
  BadSize,       // not a multiple of 4, or empty
  TooLarge,      // can never fit: bytes >= MAX - MIN
  LockedUp,      // no space within 3 s
  Corrupt,       // NEXT_CMD or STOP outside the ring: the device or the memory is broken
};
const char* fifo_status_name(FifoStatus status);

class VmwSvgaFifo {
 public:
  static constexpr uint64_t kLockupTimeoutUs = 3'000'000;   // Svga.md 10.2 step 4, 15
  static constexpr uint64_t kPollTickUs = 1'000;             // one scheduler tick between space checks without interrupts
  static constexpr uint32_t kMinimumRingBytes = 10 * 1024;   // svga_interface.txt: MAX - MIN >= 10 KiB
  static constexpr uint32_t kMinimumMin = 4096;              // 7.1 step 14.4: MIN raised to at least one page

  VmwSvgaFifo(VmwSvgaRegisterFile& registers, IVmwSvgaFifoMemory& memory, driver::ITimeSource& time)
      : registers_(registers), memory_(memory), time_(time) {}
  VmwSvgaFifo(const VmwSvgaFifo&) = delete;
  VmwSvgaFifo& operator=(const VmwSvgaFifo&) = delete;

  // 7.1 step 14.4. `announce_3d`: the unit speaks the legacy 3D protocol and writes SVGA_FIFO_GUEST_3D_HWVERSION (when the register exists) before
  // CONFIG_DONE (Svga.md 5.4). Writes SVGA_REG_CONFIG_DONE = 1 at the end.
  [[nodiscard]] FifoSetupStatus configure(const VmwSvgaDeviceInfo& info, bool announce_3d);
  // Forgets the configuration (after CONFIG_DONE was restored at shutdown): write() fails from now on.
  void unconfigure();

  bool configured() const { return configured_; }
  uint32_t min() const { return min_; }
  uint32_t max() const { return max_; }
  uint32_t capabilities() const { return capabilities_; }
  bool has(uint32_t fifo_capability) const { return (capabilities_ & fifo_capability) != 0; }
  // A FIFO register exists only when MIN > 4 * its index (Svga.md 16).
  bool has_register(uint32_t index) const { return configured_ && min_ > index * 4; }

  // The host's 3D hardware version (3D_HWVERSION_REVISED with FIFO capability 0x100, else 3D_HWVERSION); 0: no 3D, or the register does not exist.
  uint32_t hardware_version();
  // SVGA_FIFO_FENCE, or 0 when the register does not exist.
  uint32_t fence();
  // The no-fence fallback of 10.4: the guest writes its own counter into SVGA_FIFO_FENCE once the FIFO is idle. False if the register does not exist.
  [[nodiscard]] bool store_fence(uint32_t value);
  // SVGA_FIFO_FENCE_GOAL, for the fence-goal wait of 10.4. False if the register does not exist.
  [[nodiscard]] bool store_fence_goal(uint32_t value);
  // FIFO cursor bypass 3 (12.5): CURSOR_ON, CURSOR_X, CURSOR_Y, then CURSOR_COUNT incremented. False without the capability or the registers.
  [[nodiscard]] bool set_cursor(uint32_t on, uint32_t x, uint32_t y);
  // SVGA_FIFO_PITCHLOCK (12.2 step 2.1). False without SVGA_FIFO_CAP_PITCHLOCK or the register.
  [[nodiscard]] bool store_pitchlock(uint32_t pitch);

  // Appends `command` (whole commands, a multiple of 4 bytes) and pings the device.
  [[nodiscard]] FifoStatus write(ConstByteView command);
  // The doorbell with a reason (SVGA_SYNC_GENERIC, SVGA_SYNC_FIFOFULL).
  void ping(uint32_t reason);

  void set_waiter(IVmwSvgaFifoWaiter* waiter) { waiter_ = waiter; }
  // How many times write() had to wait for space (for tests and statistics).
  uint32_t full_waits() const { return full_waits_; }

 private:
  enum class Fit : uint8_t { InPlace, TwoPieces, Full };
  Fit fits(uint32_t next, uint32_t stop, uint32_t bytes) const;
  void ping_locked(uint32_t reason);
  void publish(uint32_t next, ConstByteView command, bool in_place);
  uint32_t advance(uint32_t offset, uint32_t bytes) const {
    uint64_t n = uint64_t{offset} + bytes;
    if (n >= max_) n -= max_ - min_;
    return static_cast<uint32_t>(n);
  }

  VmwSvgaRegisterFile& registers_;
  IVmwSvgaFifoMemory& memory_;
  driver::ITimeSource& time_;
  IVmwSvgaFifoWaiter* waiter_ = nullptr;
  kernel::Mutex mutex_;
  bool configured_ = false;
  uint32_t min_ = 0, max_ = 0, capabilities_ = 0;
  uint32_t full_waits_ = 0;
};

}  // namespace hardware::vmw_svga
