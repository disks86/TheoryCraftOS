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

// The firmware interface of a Mali CSF GPU in the shared section at MCU VA 0x04000000 (docs/Hardware/Arm/MaliValhallCsf.md 6, 8.5, 8.6, 10.2):
//
//   - MaliCsfInterfaceWindow: the section as an IRegisterSpace over ordinary memory, for when no uncached mapping of it can be had. Each read drops
//     the CPU's copy of the word's line first and each write cleans it after, so the MCU (which maps the section uncached) and the host see each
//     other's words. Offsets are bytes from the section's start.
//   - parse_interface(): the global, CSG and CS control blocks the firmware published at boot, checked as 8.4 step 5 says, into an
//     InterfaceLayout whose block positions are offsets into the window.
//   - The request / acknowledge rules of section 6 on a req word in an input block and its ack in an output block: toggle (events), configuration
//     (levels), acknowledgement of firmware events, and the wait for the acks.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_csf {

class MaliCsfInterfaceWindow final : public driver::IRegisterSpace {
 public:
  constexpr MaliCsfInterfaceWindow() = default;
  explicit MaliCsfInterfaceWindow(ByteView memory) : memory_(memory) {}
  bool valid() const { return !memory_.empty(); }

  // 4- and 8-byte accesses at aligned offsets (the interface words are 32-bit; 64-bit fields are written as two halves, LO then HI). Another width
  // or a misaligned offset reads all-ones (in that width) and drops the write; an offset outside the section stops the OS (as an MMIO window does).
  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return memory_.size(); }

 private:
  ByteView memory_;
};

// --- The layout the firmware publishes (8.5).

inline constexpr uint32_t kMaxCsgSlots = 31, kMaxCsSlots = 32;
inline constexpr uint32_t kMinCsgSlots = 3, kMinCsSlots = 8;
// The bytes each block must have room for: the last field of each table of 8.6 and 10.2 (GLB debug_req at 0xFFC and debug_ack at 0xFFC; CSG input
// dvs_buf at 0x60, 64-bit; CSG output resource_dep at 0x1C; CS input instrbuf_offset_ptr at 0x50, 64-bit; CS output heap_address at 0xD0, 64-bit).
inline constexpr uint32_t kGlbInputBytes = 0x1000, kGlbOutputBytes = 0x1000, kCsgInputBytes = 0x68, kCsgOutputBytes = 0x20;
inline constexpr uint32_t kCsInputBytes = 0x58, kCsOutputBytes = 0xD8;
// The control blocks: global (0x24 bytes, 8.5), CSG (0x1C), CS (0x0C).
inline constexpr uint32_t kGlbControlBytes = 0x24, kCsgControlBytes = 0x1C, kCsControlBytes = 0x0C;

// Interface version [31:24] major, [23:16] minor, [15:0] patch (8.4).
constexpr uint32_t interface_version(uint32_t major, uint32_t minor, uint32_t patch) { return major << 24 | minor << 16 | (patch & 0xFFFF); }
constexpr bool interface_at_least(uint32_t version, uint32_t major, uint32_t minor, uint32_t patch = 0) {
  return version >= interface_version(major, minor, patch);
}

struct CsInterface {
  uint32_t features = 0;
  uint32_t input = 0, output = 0;    // offsets in the window
  uint32_t work_registers() const { return (features & 0xFF) + 1; }
  uint32_t scoreboards() const { return (features >> 8) & 0xFF; }
  bool compute() const { return (features >> 16) & 1; }
  bool fragment() const { return (features >> 17) & 1; }
  bool tiler() const { return (features >> 18) & 1; }
};

struct CsgInterface {
  uint32_t features = 0;
  uint32_t input = 0, output = 0;
  uint32_t suspend_size = 0, protm_suspend_size = 0, stream_num = 0, stream_stride = 0;
  CsInterface streams[kMaxCsSlots];
};

struct InterfaceLayout {
  uint32_t version = 0, features = 0;
  uint32_t glb_input = 0, glb_output = 0;   // offsets in the window
  uint32_t group_num = 0, group_stride = 0;
  uint32_t perfcnt_size = 0, instr_features = 0, prfcnt_features = 0;
  CsgInterface groups[kMaxCsgSlots];

  bool state_field() const { return interface_at_least(version, 4, 1); }     // HALT through GLB STATE, STATE in ack_irq_mask (16)
  bool endpoint_req2() const { return interface_at_least(version, 4, 0); }   // CSG endpoint_req2 at 0x38 (10.2)
  const CsInterface& stream(uint32_t group, uint32_t cs) const { return groups[group].streams[cs]; }
};

enum class InterfaceError : uint8_t {
  None,
  NoVersion,          // version 0: the firmware did not boot
  BlockOutside,       // an input or output block (or a control block) does not lie inside the section with room for all of it
  BadGroupCount,      // group_num outside 3..31
  BadStreamCount,     // a CSG's stream_num outside 8..32
  GroupMismatch,      // a CSG control block differs from CSG 0's in features, suspend_size, protm_suspend_size or stream_num
  StreamMismatch,     // a CS control block differs from CS 0 of CSG 0 in features
};
const char* interface_error_name(InterfaceError error);

// 8.4 step 5: reads the control blocks from `window` (the shared section, MCU VA `section_va`) and checks them. The layout is complete only
// for InterfaceError::None.
[[nodiscard]] InterfaceError parse_interface(driver::IRegisterSpace& window, uint32_t section_va, InterfaceLayout* out);

// --- Requests and acknowledgements (6).

// Raise the events `mask`: each bit of req becomes the inverse of its ack.
void request_toggle(driver::IRegisterSpace& window, uint32_t req, uint32_t ack, uint32_t mask);
// A configuration field: req = (req & ~mask) | (value & mask).
void request_config(driver::IRegisterSpace& window, uint32_t req, uint32_t mask, uint32_t value);
// Acknowledge firmware events `mask`: their ack bits are copied into req.
void acknowledge(driver::IRegisterSpace& window, uint32_t req, uint32_t ack, uint32_t mask);
// The bits of `mask` whose req and ack differ (requests not acknowledged yet, or firmware events not handled yet).
uint32_t pending_bits(driver::IRegisterSpace& window, uint32_t req, uint32_t ack, uint32_t mask);

// Called in every iteration of a wait (the device's job interrupt routine when interrupts are not delivered, and its deferred work).
struct WaitHook {
  void (*routine)(void* context) = nullptr;
  void* context = nullptr;
  void operator()() const {
    if (routine) routine(context);
  }
};

inline constexpr uint64_t kAckTimeoutUs = 100'000;   // GLB and CSG requests (6)
inline constexpr uint64_t kAckSpinUs = 100, kAckSpinPollUs = 10, kAckPollUs = 100;

// Waits until (ack & mask) == (req & mask): every 10 us for the first 100 us (panthor's busy wait), then every 100 us, up to `timeout_us`. Timeout
// when it does not happen; NotResponding when the window reads all-ones.
[[nodiscard]] Status wait_ack(driver::IRegisterSpace& window, uint32_t req, uint32_t ack, uint32_t mask, driver::ITimeSource& time,
                              uint64_t timeout_us = kAckTimeoutUs, WaitHook hook = {});

}  // namespace hardware::mali_csf
