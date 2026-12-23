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

// A client CCB of a PowerVR Rogue queue (docs/Hardware/Imagination/PowerVrRogue.md section 10, "Client CCBs"): a byte ring of 2^15 bytes and its
// control block rogue_fwif_cccb_ctl, both firmware objects (uncached).
//
//   - The host sets write_offset = read_offset = 0 and wrap_mask = size - 1 at creation and never stores write_offset again: its own copy reaches the
//     firmware only through the KICK command's client_woff_update.
//   - Each command is a 40-byte header (cmd_type, cmd_size = payload rounded up to 8, ext_job_ref, int_job_ref, 24 zero bytes of workload-estimation
//     data) and the payload, zero-padded to 8 bytes.
//   - Before a command, if the bytes left before the end of the ring are fewer than the command plus 40, a PADDING command (type 221) whose cmd_size
//     covers the rest of the ring is written and the command goes to offset 0. The ring therefore always has room for a padding header at its end.
//   - Free space is (read - write + size - 1) & (size - 1). A job (its commands with any padding) is written whole or not at all: NoSpace while the
//     firmware has not read far enough, Invalid if it could never fit (more than half the ring with its 40-byte margin).
//   - The commands are cleaned to memory before the host publishes the new offset (the caller's KICK follows a write barrier).
//
// Not synchronized: the queue that owns it serializes its submissions.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFirmwareMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::pvr_rogue {

inline constexpr uint32_t kCccbLog2 = 15;
inline constexpr uint32_t kCccbBytes = 1u << kCccbLog2;
inline constexpr uint32_t kCccbHeaderBytes = 40;   // rogue_fwif_ccb_cmd_header
inline constexpr uint32_t kMaxUfosPerCommand = 64;

struct CccbCommand {
  uint32_t type = 0;
  uint32_t ext_job_ref = 0;
  uint32_t int_job_ref = 0;
  ConstByteView payload;
};

// The ring bytes of one command (header and payload rounded up to 8).
constexpr uint64_t cccb_command_bytes(uint64_t payload) { return kCccbHeaderBytes + ((payload + 7) & ~uint64_t{7}); }
constexpr uint32_t cccb_free_bytes(uint32_t read, uint32_t write, uint32_t size) { return (read - write + size - 1) & (size - 1); }

class PvrRogueCccb {
 public:
  PvrRogueCccb() = default;
  PvrRogueCccb(const PvrRogueCccb&) = delete;
  PvrRogueCccb& operator=(const PvrRogueCccb&) = delete;

  [[nodiscard]] GpuStatus create(PvrRogueFirmwareHeap& heap);
  void destroy();
  bool ready() const { return ring_.valid(); }

  uint32_t ctl_fw_address() const { return ctl_.fw_address(); }
  uint32_t ring_fw_address() const { return ring_.fw_address(); }
  uint32_t wrap_mask() const { return kCccbBytes - 1; }
  // The host's write offset (what the next KICK publishes).
  uint32_t write_offset() const { return write_; }
  // The firmware's read offset in the control block.
  uint32_t read_offset() const;
  uint32_t free_bytes() const { return cccb_free_bytes(read_offset() & wrap_mask(), write_, kCccbBytes); }

  // The ring bytes the commands take from the current write offset, padding included; 0 if a command's payload is too large or the job could never
  // fit (job + 40 > half the ring).
  uint64_t job_bytes(ArrayView<const CccbCommand> commands) const { return job_bytes_at(write_, commands, nullptr); }
  // The same from ring offset `at` (several jobs of one submission are measured one after another); `end` (optional) receives the offset after them.
  static uint64_t job_bytes_at(uint32_t at, ArrayView<const CccbCommand> commands, uint32_t* end);
  // Writes the job's commands; on NoSpace or Invalid nothing is written.
  [[nodiscard]] GpuStatus write_job(ArrayView<const CccbCommand> commands);

  // Takes back commands written since `offset` that no KICK has published (the firmware reads only up to the offset a KICK gives it).
  void rewind(uint32_t offset) { write_ = offset & (kCccbBytes - 1); }

  // After a hard reset (section 15): the firmware's offsets are lost with the objects' contents; the ring starts empty again.
  void reset();

  // For the tests: the control block and ring objects.
  const PvrRogueFwObject& ctl() const { return ctl_; }
  const PvrRogueFwObject& ring() const { return ring_; }

 private:
  void write_command(uint32_t type, uint32_t ext_ref, uint32_t int_ref, ConstByteView payload, uint32_t payload_bytes);

  PvrRogueFwObject ctl_;
  PvrRogueFwObject ring_;
  uint32_t write_ = 0;
};

}  // namespace hardware::pvr_rogue
