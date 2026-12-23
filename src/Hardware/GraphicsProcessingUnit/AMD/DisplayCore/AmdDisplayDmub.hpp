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

// The DMCUB display microcontroller of DCN 2.1 and later (docs/Hardware/AMD/DisplayCore.md sections 8.1, 8.2 and 10): reset, load and
// start, the GPINT doorbell, the inbox1 command ring, the outbox1 notification ring, the inbox0 hardware lock and the bounding-box copy.
// The buffer the firmware runs in is the caller's (VRAM or GTT, mapped for the CPU): it gives the CPU view and the GPU address, laid out
// by amd_display_dmub_layout(). Thread-safe: one mutex covers the ring state and the doorbells.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmubImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

enum class DmubStatus : uint8_t {
  Ok,
  NotSupported,      // CC_DC_PIPE_DIS.DC_DMCUB_ENABLE = 0, or the version has no DMCUB
  MissingRegister,   // a register the step needs is not in this version's table (or its segment is unknown)
  BadArgument,       // a buffer that does not match the layout, a command of the wrong size
  Timeout,           // the firmware did not answer in time
  Hung,              // DMCUB_INBOX1_RPTR read beyond the ring
  NotStarted,        // the ring is used before start() succeeded
  Full,              // the ring has no room for the commands
};

// dmub_fw_boot_status bits (DMCUB_SCRATCH0).
inline constexpr uint32_t kDmubBootDalFirmware = 1u << 0;
inline constexpr uint32_t kDmubBootMailboxReady = 1u << 1;
inline constexpr uint32_t kDmubBootOptimizedInitDone = 1u << 2;
inline constexpr uint32_t kDmubBootRestoreRequired = 1u << 3;
inline constexpr uint32_t kDmubBootDetectionRequired = 1u << 6;
inline constexpr uint32_t kDmubBootHwPowerInitDone = 1u << 7;

// dmub_fw_boot_options bits (DMCUB_SCRATCH14).
inline constexpr uint32_t kDmubOptionSkipPhyInitPanelSequence = 1u << 5;
inline constexpr uint32_t kDmubOptionZ10Disable = 1u << 6;
inline constexpr uint32_t kDmubOptionEnableDpia = 1u << 7;
inline constexpr uint32_t kDmubOptionDpiaSupported = 1u << 9;
inline constexpr uint32_t kDmubOptionSelMuxPhyCdToFg = 1u << 10;
inline constexpr uint32_t kDmubOptionPowerOptimization = 1u << 11;
inline constexpr uint32_t kDmubOptionUsb4CmVersion = 1u << 14;
inline constexpr uint32_t kDmubOptionIpsDisableShift = 20;   // 3 bits
inline constexpr uint32_t kDmubOptionIpsSequentialOno = 1u << 23;
inline constexpr uint32_t kDmubOptionLowerHbr3PhySsc = 1u << 25;
inline constexpr uint32_t kDmubOptionOverrideHbr3PllVco = 1u << 26;
inline constexpr uint32_t kDmubOptionDisableDpiaBwAllocation = 1u << 27;

// GPINT commands used here (dmub_gpint_command).
inline constexpr uint16_t kDmubGpintGetFwVersion = 1;
inline constexpr uint16_t kDmubGpintStopFw = 2;
inline constexpr uint16_t kDmubGpintBbCopy = 96;
inline constexpr uint16_t kDmubGpintSetBbAddrWord3 = 97;
inline constexpr uint16_t kDmubGpintSetBbAddrWord0 = 100;
inline constexpr uint32_t kDmubStopFwResponse = 0xDEADDEAD;

// Command header fields (struct dmub_cmd_header) and the types used here (dmub_cmd_type, dmub_out_cmd_type).
inline constexpr uint32_t kDmubCommandBytes = 64;
inline constexpr uint8_t kDmubCmdHwLock = 69;
inline constexpr uint8_t kDmubCmdOutbox1Enable = 71;
inline constexpr uint8_t kDmubOutNull = 0;
inline constexpr uint8_t kDmubOutDpAuxReply = 1;
inline constexpr uint8_t kDmubOutDpHpdNotify = 2;
[[nodiscard]] constexpr uint32_t dmub_command_header(uint8_t type, uint8_t sub_type, uint8_t payload_bytes, bool multi_cmd_pending = false) {
  return uint32_t(type) | uint32_t(sub_type) << 8 | uint32_t(multi_cmd_pending) << 17 | uint32_t(payload_bytes & 0x3F) << 24;
}

// The hardware lock (dmub_cmd_lock_hw_data / dmub_inbox0_cmd_lock_hw).
enum class DmubLockClient : uint8_t { Driver = 0, PsrSu = 1, Subvp = 3, Replay = 4, Fams2 = 5, CursorOffload = 6 };
struct DmubHwLock {
  DmubLockClient client = DmubLockClient::Driver;
  uint8_t otg = 0, opp = 0, dig = 0;
  bool lock_pipe = false, lock_cursor = false, lock_dig = false, triple_buffer = false;
  bool lock = true;              // false: unlock
  bool should_release = false;   // set on unlock
};
// The 64-byte DMUB_CMD__HW_LOCK ring command and the inbox0 lock word.
void dmub_build_hw_lock_command(const DmubHwLock& lock, ByteView command64);
[[nodiscard]] uint32_t dmub_inbox0_lock_word(const DmubHwLock& lock);

struct DmubStartParams {
  const AmdDisplayDmubImage* image = nullptr;
  const AmdDisplayDmubLayout* layout = nullptr;
  ByteView memory;                 // the CPU view of the buffer, layout->total_bytes long
  uint64_t gpu_address = 0;        // its GPU (MC) address, 256-byte aligned
  ConstByteView vbios;             // copied to window 3
  bool psp_loaded = true;          // the PSP loaded and authenticated inst_const (the normal case); false: backdoor load
  uint64_t fb_base = 0;            // for the CW0/CW1 translation of a backdoor load: MC address - fb_base + fb_offset
  uint64_t fb_offset = 0;
  uint32_t psp_version = 0;        // written to DMCUB_SCRATCH15 & 0x001100FF
  uint32_t boot_options = 0;       // DMCUB_SCRATCH14
  uint64_t boot_timeout_us = 100'000;
};

class AmdDisplayDmub {
 public:
  AmdDisplayDmub(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), version_(version) {}

  // Step 1 of 8.1: CC_DC_PIPE_DIS.DC_DMCUB_ENABLE.
  [[nodiscard]] DmubStatus check_supported();
  // Step 2: stop a running firmware (STOP_FW, best effort: the reset that follows does not depend on it) and hold the DMCUB in reset.
  [[nodiscard]] DmubStatus reset();
  // Steps 1 to 8: fill the buffer, reset, load (backdoor) or take the PSP's load, program the windows and mailboxes, release, and wait
  // for the boot status. On success the inbox1 ring is ready.
  [[nodiscard]] DmubStatus start(const DmubStartParams& params);
  bool started() const { return started_; }
  uint32_t boot_status() const { return boot_status_; }
  uint32_t feature_bits() const { return feature_bits_; }

  // 10.3: a GPINT doorbell. `response`, if given, gets DMCUB_SCRATCH7 after the acknowledgement.
  [[nodiscard]] DmubStatus gpint(uint16_t command, uint16_t param, uint64_t timeout_us, uint32_t* response = nullptr);
  // 10.3 step 3: read DMCUB_GPINT_DATAOUT and clear it (interrupt off, DATAOUT = 0, ACK pulsed 1 then 0, interrupt on again).
  [[nodiscard]] DmubStatus read_gpint_dataout(uint32_t* value);
  // Section 18 step 3: prove the GPINT path (GET_FW_VERSION, response from SCRATCH7) and the ring (one NULL command).
  [[nodiscard]] DmubStatus prove(uint32_t* firmware_version);
  // 8.1 bounding box (DCN 4.0.1, 4.2, 4.2.1, 6.0): the four address GPINTs (30 ms each) and BB_COPY (200 ms). Works before start().
  [[nodiscard]] DmubStatus copy_bounding_box(uint64_t buffer_gpu_address);

  // 10.1: queue commands (a multiple of 64 bytes), ring the doorbell, and wait until the firmware consumed them all. `reply`, if not
  // empty, gets the last command's slot as the firmware left it (64 bytes).
  [[nodiscard]] DmubStatus execute(ConstByteView commands, ByteView reply = {}, uint64_t timeout_us = 100'000);
  // Queue commands and ring the doorbell without waiting for them (Sequences 5.4 allow idle).
  [[nodiscard]] DmubStatus post(ConstByteView commands);
  // Wait until the firmware consumed every queued command (the ring drained).
  [[nodiscard]] DmubStatus wait_idle(uint64_t timeout_us);
  // After an IPS2 power-down (Sequences 5.4): write the driver's ring position back to DMCUB_INBOX1_RPTR and _WPTR.
  [[nodiscard]] DmubStatus resync_inbox();
  // Sequences 5.4 step 5: poll until DMCUB_CNTL.DMCUB_ENABLE = 1 and DMCUB_SCRATCH0 shows (DAL firmware, hardware power init done and
  // mailbox ready) or (other firmware and mailbox ready). Timeout past the limit.
  [[nodiscard]] DmubStatus wait_powered(uint64_t timeout_us, uint64_t interval_us = 1);
  // 15.6 after a GPU reset: DMCUB_SCRATCH0 reads 0, the firmware is gone and start() must run again (the driver's ring state is
  // dropped: started() is false afterwards). False while the boot status is still there; MissingRegister without SCRATCH0.
  [[nodiscard]] DmubStatus check_reset(bool* lost);
  // 15.6 hang detection: whether the firmware consumed anything over `window_us` while commands are pending (`stalled` true when the
  // inbox1 read pointer did not move and is behind the write pointer; false when the ring is empty or the pointer moved).
  [[nodiscard]] DmubStatus check_inbox_progress(uint64_t window_us, bool* stalled);
  // The shared-state window (REGION6, DCN 3.5+) of the buffer start() used; empty before start() or without one.
  [[nodiscard]] ByteView shared_state() const { return shared_state_; }

  // 10.2: take the notifications the firmware wrote since the last call, up to `out.size() / 64`, and move DMCUB_OUTBOX1_RPTR past
  // them. `count` gets the number copied.
  [[nodiscard]] DmubStatus read_outbox1(ByteView out, uint32_t* count);
  // 10.4: the hardware lock. Through the inbox0 register path when the firmware has inbox0_lock_split, else the ring command.
  [[nodiscard]] DmubStatus hw_lock(const DmubHwLock& lock);

 private:
  [[nodiscard]] bool write(AmdDisplayReg reg, uint32_t instance, uint32_t value) { return registers_.write(reg, instance, value); }
  [[nodiscard]] DmubStatus gpint_locked(uint16_t command, uint16_t param, uint64_t timeout_us, uint32_t* response);
  [[nodiscard]] DmubStatus reset_locked();
  [[nodiscard]] DmubStatus program_window(uint32_t window, uint64_t memory_address, uint32_t dmcub_base, uint32_t size, bool minus_one);
  [[nodiscard]] DmubStatus program_region(uint32_t region, uint64_t memory_address, uint32_t size);
  [[nodiscard]] bool set_soft_reset(uint32_t value);
  [[nodiscard]] bool has_region6() const;
  [[nodiscard]] DmubStatus queue_locked(ConstByteView commands, uint32_t* wptr);
  [[nodiscard]] DmubStatus wait_rptr_locked(uint32_t wptr, uint64_t timeout_us);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDisplayVersion version_;
  kernel::Mutex mutex_;
  ByteView inbox_;    // 8 KiB inbox1 ring in the mailbox window
  ByteView outbox_;   // 8 KiB outbox1 ring
  ByteView shared_state_;
  uint32_t inbox_wptr_ = 0;
  uint32_t outbox_rptr_ = 0;
  uint32_t boot_status_ = 0;
  uint32_t feature_bits_ = 0;
  bool started_ = false;
};

}  // namespace hardware::amd_display
