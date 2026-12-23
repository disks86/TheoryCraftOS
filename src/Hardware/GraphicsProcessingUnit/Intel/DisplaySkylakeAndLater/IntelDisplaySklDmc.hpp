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

// The DMC (display microcontroller) firmware: the package format and its checks (docs/Hardware/Intel/DisplaySkylakeAndLater.md 8.3) and the
// load sequence (8.4). The image is untrusted input: parse_dmc() reads it only through ByteReader and bounds-checked views, rejects whatever
// breaks a rule of 8.3, and its result points into the image, so the image must outlive it (IntelDisplaySklDmc keeps its own copy).
//
// Layout facts checked against every DMC image of linux-firmware (read as data with a script, nothing copied; see the status file): the
// version 1 DMC header is 128 bytes (the document's "12 reserved bytes" after the file name are 8), the version 3 header 256 bytes with the
// MMIO count at offset 92.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_display_skl {

enum class DmcError : uint8_t {
  None,
  Truncated,              // a header or the payload runs past the end of the file
  BadCssHeader,           // CSS header length is not 32 dwords
  BadPackageHeader,       // package version not 1/2, length != 16 + 12 * entries, too many entries
  BadDmcHeader,           // signature, header version or header length wrong
  BadMmioCount,           // 0, or above 8 (v1) / 20 (v3)
  MmioOutOfRange,         // an MMIO address outside the range allowed for that DMC
  PayloadTooLarge,        // above the platform maximum of 8.2
  LoadAddressOutOfRange,  // the payload would not lie inside the DMC's program memory
  NoMainProgram,          // no entry for the main DMC matches this stepping (or it is marked 0xFFFFFFFF: no firmware for it)
  NoFile,                 // the firmware source has no such file (ordinary on a machine without linux-firmware)
  OutOfMemory,
};
const char* dmc_error_name(DmcError error);

inline constexpr uint32_t kDmcCount = 5;          // main DMC, pipe A..D
inline constexpr uint32_t kDmcMaxMmio = 20;

// One selected DMC program.
struct DmcProgram {
  bool present = false;
  bool no_firmware_for_step = false;   // the selected entry's offset is 0xFFFFFFFF
  uint8_t header_version = 0;          // 1 or 3
  uint32_t start = 0;                  // load address (0x80000 for version 1)
  uint32_t firmware_version = 0;
  ConstByteView payload;               // into the image
  uint32_t mmio_count = 0;
  uint32_t mmio_address[kDmcMaxMmio] = {};
  uint32_t mmio_data[kDmcMaxMmio] = {};
};

struct DmcPackage {
  uint32_t css_version = 0;            // major << 16 | minor
  uint8_t package_version = 0;         // 1 or 2
  DmcProgram program[kDmcCount];       // [0] main, [1..4] pipe A..D
};

// 8.3: picks, per DMC id, the first entry in table order whose stepping and substepping match the device's (exactly, with a substepping
// "*", or both "*"), and checks the selected images. Entries for unknown DMC ids or for pipes this part does not have are ignored.
[[nodiscard]] DmcError parse_dmc(ConstByteView file, const DisplayInfo& info, uint32_t max_payload, DmcPackage* out);

// Event handler registers of a DMC (8.4 step 2): main DMC at 0x8F004/0x8F034; pipe DMC n (1 = pipe A) at 0x5F000 + 0x400 * (n - 1) on
// version 13+, 0x92000 / 0x96000 on version 12. kNoRegister for a DMC that has none on this version.
[[nodiscard]] uint32_t dmc_evt_htp(const DisplayInfo& info, uint32_t dmc_id, uint32_t handler);
[[nodiscard]] uint32_t dmc_evt_ctl(const DisplayInfo& info, uint32_t dmc_id, uint32_t handler);
inline constexpr uint32_t kDmcHandlers = 8;
inline constexpr uint32_t kDmcEvtCtlEnable = 1u << 31;
inline constexpr uint32_t kDmcEvtCtlDisabled = (3u << 16) | (1u << 8);   // edge 0->1 on event "false"
// A DMC_EVT_CTL value from an image, disabled: event "false", edge 0->1. ENABLE (bit 31) is sticky, so it is kept as the image has it
// (the reference does the same, so that a read-back matches what was written).
[[nodiscard]] uint32_t dmc_evt_ctl_disabled(uint32_t data);
// The PIPEDMC_INTERRUPT bits unmasked while a pipe DMC runs (version 20+; 0 below). The document says "depending on the version"
// without the sets: these are the reference's (status file, open gaps).
[[nodiscard]] uint32_t pipedmc_interrupt_mask(const DisplayInfo& info);
// Event ids the loader rules name. VBLANK_DELAYED_A is in the document; VBLANK_A and CLK_MSEC are named there but their values are not
// (the companion lacks them): taken from the reference header and listed as a gap in the status file.
inline constexpr uint32_t kMainDmcEventVblankDelayedA = 0x2E;
inline constexpr uint32_t kMainDmcEventVblankA = 0x32;
inline constexpr uint32_t kMainDmcEventClkMsec = 0xBF;

// 8.5: the DC entry counters the DMC keeps (read-only). kNoRegister where a part has no such counter.
struct DcCounterRegisters {
  uint32_t dc5 = 0xFFFFFFFFu;               // DC3->DC5 on 9-11, DC5 entries on 12+
  uint32_t dc6 = 0xFFFFFFFFu;               // DC5->DC6 on 9 and 11, DC6 entries on 12 integrated
  uint32_t dc3co = 0xFFFFFFFFu;             // version 35: DC3CO entries
  uint32_t dc3co_residency = 0xFFFFFFFFu;   // version 35: DC_STATE_DC3CO_RESIDENCY
};
[[nodiscard]] DcCounterRegisters dc_counter_registers(const DisplayInfo& info);
struct DcCounters {
  uint32_t dc5 = 0, dc6 = 0, dc3co = 0, dc3co_residency = 0;
};

// Pipe DMC event ids the features use. ADAPTIVE_DCB_TRIGGER (12.12 DC balance) is named by the document without a value: taken from
// the reference header (status file, open gaps).
inline constexpr uint32_t kPipeDmcEventAdaptiveDcbTrigger = 0x3D;

// Enabling one event handler of a loaded DMC program (12.12 DC balance, the flip-queue events of 10.2): the handler is the program's
// DMC_EVT_CTL pair whose event id matches; it is rewritten as the image has it (enable) or with the handler disabled. True when the
// program has exactly one handler for the event (more than one are all rewritten, and false is returned).
class IDmcEventControl {
 public:
  [[nodiscard]] virtual bool configure_event(uint32_t dmc_id, uint32_t event_id, bool enable) = 0;

 protected:
  IDmcEventControl() = default;
  ~IDmcEventControl() = default;
};

class IntelDisplaySklDmc final : public IDmcEventControl {
 public:
  [[nodiscard]] bool configure_event(uint32_t dmc_id, uint32_t event_id, bool enable) override;
  IntelDisplaySklDmc(allocators::IAllocator& allocator, driver::IRegisterSpace& registers, const DisplayInfo& info)
      : image_(allocator), r_(registers), info_(info) {}

  // Reads the platform's file (8.2) from `source` and parses it. NoFile when neither name is there; the display then runs without DC states.
  [[nodiscard]] DmcError take(driver::IFirmwareSource& source);
  // The same from an image in memory (copied).
  [[nodiscard]] DmcError take_image(ConstByteView file);
  bool ready() const { return ready_; }
  const DmcPackage& package() const { return package_; }
  // The DMC is fused off (1.4) or this platform has no file: nothing to load.
  bool fused_off() const { return !info_.has_dmc; }

  // 8.4 steps 2-7 and 10 for the main DMC and the pipe DMCs of `pipe_dmcs` (bit n-1 for pipe DMC n; only those whose power well is on).
  // The caller has power well 1 on and DC states disabled (step 1). False if the image is not ready or the device does not answer.
  [[nodiscard]] bool load(uint32_t pipe_dmcs);
  // 8.4 step 9, when `pipe` is enabled / disabled: the pipe DMC's enable bit (PIPEDMC_CONTROL on 12-13, MTL_PIPEDMC_CONTROL on 14+) and,
  // on version 20+, its interrupt mask and flip queues (reset as 10.2 describes). Nothing for a pipe without a pipe DMC program.
  [[nodiscard]] bool enable_pipe(uint32_t pipe);
  [[nodiscard]] bool disable_pipe(uint32_t pipe);
  // Version 12: the pipe DMC's payload and MMIO pairs again when its pipe's well comes back (8.4 step 9).
  [[nodiscard]] bool reload_pipe(uint32_t pipe);
  bool loaded() const { return loaded_; }
  // 8.5: the counters this part has (the others read 0). False if the device does not answer.
  [[nodiscard]] bool read_counters(DcCounters* out);
  // The MMIO pairs of a pipe DMC as written (handlers disabled), for enabling its handlers when the pipe is enabled.
  const DmcProgram* program(uint32_t dmc_id) const { return dmc_id < kDmcCount && package_.program[dmc_id].present ? &package_.program[dmc_id] : nullptr; }

 private:
  void disable_handlers(uint32_t dmc_id);
  void write_payload(const DmcProgram& program);
  void write_mmio(uint32_t dmc_id, const DmcProgram& program);
  void reset_flip_queues(uint32_t pipe);

  ByteBuffer image_;
  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  DmcPackage package_;
  bool ready_ = false;
  bool loaded_ = false;
};

}  // namespace hardware::intel_display_skl
