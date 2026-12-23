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

// The graphics context-switch falcons FECS and GPCCS as the host drives them (docs/Hardware/Nvidia/Falcon.md 8.11, with the csdata
// format of NVC0Fermi.md 8.2 and NVE0Kepler.md 8.2): their reset, the start with NVIDIA's external firmware (loaded here by PIO or
// bootstrapped by the ACR beforehand), the start with nouveau's own fuc firmware and its golden-context register lists ("csdata"), the
// FECS methods and the decode of the errors FECS reports.
//
// The owner (the family unit's GR engine) creates the two NvFalcon objects from nv_falcon_config(chip, Fecs / Gpccs) and serializes the
// calls: FECS takes one method at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconSequences.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_falcon {

// The BAR0 registers of 8.11 (and the CC_SCRATCH layout of NVC0Fermi.md 8.3).
namespace gr {
inline constexpr uint32_t kFecsCpuctl = 0x409100;
inline constexpr uint32_t kFecsDmactl = 0x40910c;
inline constexpr uint32_t kGpccsDmactl = 0x41a10c;
inline constexpr uint32_t kFecsMethodData = 0x409500;     // argument of the next method
inline constexpr uint32_t kFecsMethodPush = 0x409504;     // writing the method number queues it
inline constexpr uint32_t kFecsReset = 0x409614;
inline constexpr uint32_t kGpccsResetGa102 = 0x41a614;    // GA102+ FECS reset writes it beside 0x409614
inline constexpr uint32_t kGpccsCtlGa102 = 0x41a610;      // GA102+ GPCCS reset
inline constexpr uint32_t kScratch0 = 0x409800;           // CC_SCRATCH[0]: start, method completion and size results
inline constexpr uint32_t kScratch1 = 0x409804;           // CC_SCRATCH[1]: halt / ctxsw stop-start status, fuc context image size
inline constexpr uint32_t kScratch2 = 0x409808;           // BAD_FWMTHD class
inline constexpr uint32_t kScratch3 = 0x40980c;           // BAD_FWMTHD method address
inline constexpr uint32_t kScratch4 = 0x409810;           // BAD_FWMTHD data; register-list instance / address argument
inline constexpr uint32_t kScratch5 = 0x409814;           // firmware error code
inline constexpr uint32_t kScratchClr0 = 0x409840;        // CC_SCRATCH_CLR[0]: written 1-bits clear bits of CC_SCRATCH[0]
inline constexpr uint32_t kCurrentContext = 0x409b00;     // the instance FECS is switched to
inline constexpr uint32_t kIntrUp = 0x409c18;             // firmware-to-host interrupt status
inline constexpr uint32_t kIntrUpAck = 0x409c20;
inline constexpr uint32_t kIntrUpError = 1u << 0;         // firmware error, code in CC_SCRATCH[5]
inline constexpr uint32_t kIntrUpWatchdog = 1u << 19;
}  // namespace gr

inline constexpr uint64_t kGrStartTimeoutUs = 2'000'000;    // 0x409800 bit 0 / bit 31 after the start (8.11)
inline constexpr uint64_t kGrMethodTimeoutUs = 2'000'000;   // every method that waits (8.11)
inline constexpr uint64_t kGrResetDelayUs = 10;
inline constexpr uint64_t kGrGpccsResetDelayUs = 1'000;     // GA102+ GPCCS: 0x41a610 = 0, 1 ms, = 1
inline constexpr uint32_t kGrDefaultWatchdog = 0x7fffffff;  // what the start sets (8.11 step 7)

// The firmware images, each a plain blob loaded at 0. An empty code view means the falcon was bootstrapped by the ACR (8.4, 8.8) and is
// only started.
struct NvFalconGrImages {
  ConstByteView fecs_code, fecs_data;
  ConstByteView gpccs_code, gpccs_data;
};

// The image sizes FECS reports after the start with external firmware (8.11 step 7).
struct NvFalconGrSizes {
  uint32_t context = 0, zcull = 0, pm = 0;
};

// One row of a golden-context register list: `count` registers starting at `address`, `pitch` bytes apart.
struct NvFalconCsdataRow {
  uint32_t address = 0;
  uint32_t count = 0;
  uint32_t pitch = 0;
};
// The lists of NVC0Fermi.md / NVE0Kepler.md 8.2 and where each goes: the falcon, the DMEM table slot and the base subtracted from every
// address. Several lists may go to one slot (gpc_0 then gpc_1): each is appended after the previous one.
enum class NvFalconCsdataKind : uint8_t { Hub, Gpc, Tpc, Ppc };
struct NvFalconCsdataList {
  NvFalconCsdataKind kind = NvFalconCsdataKind::Hub;
  ArrayView<const NvFalconCsdataRow> rows;
};
struct NvFalconCsdataTarget {
  NvFalconEngine falcon;
  uint32_t slot;
  uint32_t base;
};
NvFalconCsdataTarget nv_falcon_csdata_target(NvFalconCsdataKind kind);
inline constexpr uint32_t kCsdataMaxRun = 32;

// The error FECS reports through 0x409c18 (8.11).
enum class NvFalconFecsErrorCode : uint32_t { None = 0, BadCommand = 1, CommandOverflow = 2, BadFirmwareMethod = 3 };
const char* nv_falcon_fecs_error_name(uint32_t code);
struct NvFalconFecsError {
  uint32_t status = 0;            // 0x409c18 as read
  bool firmware_error = false;    // bit 0
  bool watchdog = false;          // bit 19
  uint32_t code = 0;              // CC_SCRATCH[5] (when firmware_error)
  // BAD_FWMTHD (nouveau's own firmware): the class, the subchannel and method (byte offset) of the method, and its data.
  bool has_method = false;
  uint32_t class_id = 0;
  uint8_t subchannel = 0;
  uint32_t method = 0;
  uint32_t data = 0;
};

class NvFalconGr {
 public:
  // `fecs` and `gpccs` must be configured for FECS (0x409000) and the GPCCS broadcast window (0x41a000) of `chip`.
  NvFalconGr(NvFalcon& fecs, NvFalcon& gpccs, const NvFalconChip& chip) : fecs_(fecs), gpccs_(gpccs), chip_(chip) {}
  NvFalconGr(const NvFalconGr&) = delete;
  NvFalconGr& operator=(const NvFalconGr&) = delete;

  // Whether this chip's FECS/GPCCS may be driven from the host: GF100 and later, except where only GSP-RM or FSP runs.
  bool supported() const;
  // Whether the chip writes MC "unk260" (0x000260) around the uploads: GF100..GK1xx, not GK208.
  bool writes_unk260() const;

  // The reset before loading or ACR bootstrapping (8.11): GF100..TU1xx 0x409614 = 0x70, 10 us, bits 0x700 set, 10 us, read back; GA102+
  // the FECS pair 0x409614 / 0x41a614 and then the GPCCS 0x41a610 pulse. DeviceLost / PrivBlocked when the read-back says so.
  [[nodiscard]] NvFalconStatus reset();

  // Start with NVIDIA's firmware (8.11 "Start, external"): the images that are given are loaded by PIO (DMEM, then IMEM tagged from 0)
  // with unk260 cleared around the uploads where the chip has it; then 0x409800 = 0, both DMACTLs = 0, GPCCS and then FECS started
  // (CPUCTL, or CPUCTL_ALIAS when locked), 0x409800 bit 0 awaited (2 s), the watchdog set and the three image sizes queried.
  [[nodiscard]] NvFalconStatus start_external(const NvFalconGrImages& images, NvFalconGrSizes* sizes);

  // Start with nouveau's own fuc firmware (8.11 "Start, nouveau's own fuc"; GF100..GM107, the chips without secure boot): all four images
  // are uploaded, then the csdata lists, then FECS is started through 0x409100 = 2 (it starts GPCCS itself) and 0x409800 bit 31 awaited.
  // `context_size` receives 0x409804.
  [[nodiscard]] NvFalconStatus start_builtin(const NvFalconGrImages& images, ArrayView<const NvFalconCsdataList> lists, uint32_t* context_size);

  // One csdata list appended to its table slot (NVC0Fermi.md 8.2): runs of consecutive registers (4 bytes apart, at most 32) become one
  // word ((length - 1) << 26) | (first - base). BadArgument for an empty list, a register below the base or 2^26 above it, or a row that
  // wraps; OutOfRange when the list does not fit in DMEM.
  [[nodiscard]] NvFalconStatus upload_csdata(const NvFalconCsdataList& list);

  // --- Methods (8.11). The instance words are passed as the caller builds them (instance >> 12 with the valid and aperture bits of the
  // chip's MMU). FirmwareError for the method's error result or an error FECS raised meanwhile, Timeout after 2 s.
  [[nodiscard]] NvFalconStatus bind_pointer(uint32_t instance_word);
  [[nodiscard]] NvFalconStatus halt_pipeline();
  [[nodiscard]] NvFalconStatus wfi_golden_save(uint32_t instance_word);
  [[nodiscard]] NvFalconStatus query_context_size(uint32_t* bytes);
  [[nodiscard]] NvFalconStatus query_zcull_size(uint32_t* bytes);
  [[nodiscard]] NvFalconStatus query_pm_size(uint32_t* bytes);
  [[nodiscard]] NvFalconStatus query_register_list_size(uint32_t* bytes);
  void set_watchdog(uint32_t timeout);
  [[nodiscard]] NvFalconStatus bind_register_list(uint32_t instance_word);
  [[nodiscard]] NvFalconStatus set_register_list_address(uint64_t address);   // 256-byte aligned, below 2^40
  [[nodiscard]] NvFalconStatus stop_context_switching();
  [[nodiscard]] NvFalconStatus start_context_switching();
  uint32_t current_instance() { return rd(gr::kCurrentContext); }

  // The error FECS reports (0x409c18). With `acknowledge`, the error and watchdog bits that were set are written to 0x409c20; other
  // bits are left to the owner's GR interrupt handler. DeviceLost when 0x409c18 reads all-ones.
  [[nodiscard]] NvFalconStatus read_error(NvFalconFecsError* out, bool acknowledge);

 private:
  uint32_t rd(uint32_t reg) { return fecs_.bar0().read32(reg); }
  void wr(uint32_t reg, uint32_t value) { fecs_.bar0().write32(reg, value); }
  [[nodiscard]] NvFalconStatus load(NvFalcon& falcon, ConstByteView code, ConstByteView data);
  [[nodiscard]] NvFalconStatus load_images(const NvFalconGrImages& images, bool all);
  // Polls CC_SCRATCH[n] until `done(value)` is true, for 2 s; FirmwareError early when FECS raises its error bit.
  template <class Done>
  [[nodiscard]] NvFalconStatus wait_scratch(uint32_t reg, uint64_t timeout_us, uint32_t* last, Done&& done);
  [[nodiscard]] NvFalconStatus query(uint32_t method, uint32_t argument, uint32_t* bytes);
  [[nodiscard]] NvFalconStatus halt_like(uint32_t method);
  [[nodiscard]] NvFalconStatus register_list(uint32_t method, uint32_t word);

  NvFalcon& fecs_;
  NvFalcon& gpccs_;
  NvFalconChip chip_;
};

}  // namespace hardware::nv_falcon
