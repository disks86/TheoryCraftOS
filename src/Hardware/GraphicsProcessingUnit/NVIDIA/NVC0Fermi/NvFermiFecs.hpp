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

// The PGRAPH context-switch firmware of a Fermi GPU (docs/Hardware/Nvidia/NVC0Fermi.md 8.2, 8.3 and 7.7):
//
// - the Falcon IMEM/DMEM port uploads (8.1 steps 4 and 5, with the code and data limits of step 1);
// - loading FECS and GPCCS with the built-in firmware (images, csdata tables from the golden-context lists, start, the context size)
//   or with NVIDIA's firmware (the four nouveau/nvXX_fuc4xxx images through IFirmwareSource, the falcon start, the watchdog and the
//   image-size queries);
// - the FECS host interface: the built-in commands, every NVIDIA command of 8.3 with its completion, the nested context-switch pause,
//   the FECS reset and the context-switch load detection;
// - the PGRAPH reset recovery of 7.7 (front end off, halt, firmware stop, PMC pulse, the init sequence of 7.6 and the firmware again,
//   the golden image kept).
//
// Not synchronized: the device serializes FECS commands (one command is in the FIFO at a time) and runs recovery with PGRAPH blocked.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_fermi {

inline constexpr uint32_t kNvfFecsBase = 0x409000;
inline constexpr uint32_t kNvfGpccsBroadcastBase = 0x41a000;

// ---- Falcon ports (8.1) ----

struct NvFermiFalconLimits {
  uint32_t code_bytes = 0;   // (base + 0x108 & 0x1ff) << 8
  uint32_t data_bytes = 0;   // (base + 0x108 & 0x3fe00) >> 1
};
NvFermiFalconLimits nvf_falcon_limits(driver::IRegisterSpace& bar0, uint32_t base);
// Code to IMEM 0: base + 0x180 = 0x01000000, then per 32-bit word i the block tag i >> 6 to base + 0x188 when i % 64 == 0 and the word
// to base + 0x184. A last partial word is padded with zero bytes. BadArgument for an empty image, NoSpace when it is larger than the
// code limit (nothing written).
[[nodiscard]] NvFermiStatus nvf_falcon_upload_code(driver::IRegisterSpace& bar0, uint32_t base, ConstByteView code);
// Data to DMEM 0: base + 0x1c0 = 0x01000000, the words to base + 0x1c4; `zero_fill` then writes zeros up to the data limit (8.1 step 5,
// the copy and video engines). BadArgument for an empty image, NoSpace when it is larger than the data limit.
[[nodiscard]] NvFermiStatus nvf_falcon_upload_data(driver::IRegisterSpace& bar0, uint32_t base, ConstByteView data, bool zero_fill);

// ---- csdata (8.2) ----

// Appends the registers of `lists` to the csdata table at DMEM `table` (0x000, 0x004 or 0x008) of the falcon at `base`, relative to
// `register_base`: reads the list start and end, writes runs of up to 32 consecutive registers as ((length - 1) << 26) | (first -
// register_base) from max(start, end), then the new end. An empty list writes nothing. BadArgument for a register below
// `register_base` or 2^26 or more above it (checked before any write); DeviceError when the table's end is unaligned or outside DMEM
// (an image without csdata tables), NoSpace when the words do not fit below the data limit (only the read of the table was done).
[[nodiscard]] NvFermiStatus nvf_csdata_upload(driver::IRegisterSpace& bar0, uint32_t base, uint32_t table, uint32_t register_base,
                                              tables::Lists lists);

// ---- Loading (8.2) ----

struct NvFermiCtxImages {
  ConstByteView fecs_code, fecs_data, gpccs_code, gpccs_data;
};
// The four images of NVIDIA's firmware, kept by the caller.
struct NvFermiNvidiaFirmware {
  explicit NvFermiNvidiaFirmware(allocators::IAllocator& allocator) : fecs_code(allocator), fecs_data(allocator), gpccs_code(allocator), gpccs_data(allocator) {}
  ByteBuffer fecs_code, fecs_data, gpccs_code, gpccs_data;
  NvFermiCtxImages images() const { return {fecs_code.view(), fecs_data.view(), gpccs_code.view(), gpccs_data.view()}; }
};
// Reads nouveau/nvXX_fuc409c, _fuc409d, _fuc41ac and _fuc41ad (XX the chipset in lower-case hex), each falling back to the name without
// the nvXX_ prefix. NoFirmware when one is missing; `missing` gets its (prefixed) name.
[[nodiscard]] NvFermiStatus nvf_ctx_read_nvidia_firmware(driver::IFirmwareSource& source, uint16_t chipset, NvFermiNvidiaFirmware* out,
                                                         FixedString<64>* missing = nullptr);

struct NvFermiCtxInfo {
  NvFermiCtxFirmware firmware = NvFermiCtxFirmware::BuiltIn;
  uint32_t context_bytes = 0;   // a channel's PGRAPH context image (0x409804 built-in; method 0x10 NVIDIA)
  uint32_t zcull_bytes = 0;     // NVIDIA: method 0x16
  uint32_t pm_bytes = 0;        // NVIDIA: method 0x25
};

// Loads and starts the context-switch firmware (8.2). Built-in: gate closed, FECS data and code, GPCCS data and code through the
// broadcast ports, gate open, the csdata tables (hub to FECS 0x000; gpc_0 and gpc_1 to GPCCS 0x000 at 0x418000; tpc to GPCCS 0x004 at
// 0x419800; ppc to GPCCS 0x008 at 0x41be00), 0x40910c = 0, 0x409100 = 2, the wait for 0x409800 bit 31 and the size in 0x409804.
// NVIDIA: the gate and the images, 0x409800 = 0x41a10c = 0x40910c = 0, GPCCS then FECS started, the wait for 0x409800 bit 0, the watchdog
// (0x7fffffff) and the three size queries. BadArgument for a missing image or a chip without its lists, NoSpace for an image above the
// falcon's limit, Timeout when the firmware does not come up, DeviceError for a context size of 0.
[[nodiscard]] NvFermiStatus nvf_ctx_load(const NvFermiChip& chip, NvFermiCtxFirmware firmware, const NvFermiCtxImages& images,
                                         driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvFermiCtxInfo* out);

// ---- The FECS host interface (8.3) ----

enum class NvFermiFecsCommand : uint32_t {
  // Built-in firmware.
  BindChannel = 0x0001,      // make the channel current without a context transfer
  SaveChannel = 0x0002,      // save the current channel's context
  // NVIDIA firmware.
  BindPointer = 0x03,
  HaltPipeline = 0x04,
  WfiGoldenSave = 0x09,
  DiscoverImageSize = 0x10,
  DiscoverZcullImageSize = 0x16,
  SetWatchdogTimeout = 0x21,
  DiscoverPmImageSize = 0x25,
  DiscoverReglistImageSize = 0x30,
  SetReglistBindInstance = 0x31,
  SetReglistVirtualAddress = 0x32,
  StopCtxsw = 0x38,
  StartCtxsw = 0x39,
};

// The error codes of the built-in firmware in CC_SCRATCH[5] (8.3).
enum class NvFermiFecsError : uint8_t { None = 0, BadCommand = 1, CommandOverflow = 2, BadFirmwareMethod = 3 };

class NvFermiFecs {
 public:
  NvFermiFecs(driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvFermiCtxFirmware firmware) : bar0_(bar0), time_(time), firmware_(firmware) {}
  NvFermiFecs(const NvFermiFecs&) = delete;
  NvFermiFecs& operator=(const NvFermiFecs&) = delete;

  NvFermiCtxFirmware firmware() const { return firmware_; }

  // Built-in commands 0x0001 and 0x0002: 0x409840 = 0x80000000, argument, command, wait for 0x409800 bit 31. Unsupported under NVIDIA's
  // firmware or for any other command (the firmware would answer E_BAD_COMMAND); Timeout without the completion, DeviceError when the
  // firmware wrote an error code to CC_SCRATCH[5] instead (`error` gets it).
  [[nodiscard]] NvFermiStatus builtin_command(NvFermiFecsCommand command, uint32_t argument, NvFermiFecsError* error = nullptr);
  // Makes the channel with the instance block at `instance` (4 KiB aligned, below 2^40) current: built-in command 0x0001 or NVIDIA
  // BIND_POINTER, both with 0x80000000 | instance >> 12. BadArgument for an unaligned or too large address; DeviceError on BIND_POINTER's
  // failure bit.
  [[nodiscard]] NvFermiStatus bind_channel(uint64_t instance);

  // NVIDIA commands (8.3 table), each with the "before" writes, data, command and completion of its row. `data` is the FIFO data of
  // 0x03, 0x09 and 0x21 and the 0x409810 value of 0x31 and 0x32; the other rows send the data the table fixes (0, 1 or 0xffffffff) and
  // ignore it. Unsupported with the built-in firmware (which would answer E_BAD_COMMAND and never complete), BadArgument for a command
  // that is not an NVIDIA command; Timeout when the completion does not come within 2 s; DeviceError when the failure value or bit is
  // reported. `result` gets the value of the size queries.
  [[nodiscard]] NvFermiStatus nvidia_command(NvFermiFecsCommand command, uint32_t data, uint32_t* result = nullptr);
  [[nodiscard]] NvFermiStatus halt_pipeline() { return nvidia_command(NvFermiFecsCommand::HaltPipeline, 0xffffffffu); }
  [[nodiscard]] NvFermiStatus golden_save(uint64_t instance);
  [[nodiscard]] NvFermiStatus set_watchdog(uint32_t timeout) { return nvidia_command(NvFermiFecsCommand::SetWatchdogTimeout, timeout); }
  // 0x31: 0x409810 = `value` (the bind instance, as the firmware takes it), 0x32: 0x409810 = address >> 8.
  [[nodiscard]] NvFermiStatus set_reglist_bind_instance(uint32_t value);
  [[nodiscard]] NvFermiStatus set_reglist_virtual_address(uint64_t address);
  // The nested pause of context switching: the first pause sends STOP_CTXSW, the matching last resume START_CTXSW. Unsupported with the
  // built-in firmware (8.3: a driver must not send 0x38/0x39 to it). A resume without a pause is BadArgument.
  [[nodiscard]] NvFermiStatus pause_ctxsw();
  [[nodiscard]] NvFermiStatus resume_ctxsw();
  uint32_t pause_depth() const { return pause_depth_; }

  // FECS reset (8.3): 0x409614 = 0x70, 10 us, mask(0x409614, 0x700, 0x700), 10 us, read back.
  void reset();
  // Whether a context-switch load is in progress: 0x40981c bit 6 (built-in), 0x409808 bit 19 (NVIDIA).
  bool load_in_progress();
  // The error the built-in firmware reported (CC_SCRATCH[5] bits 7:0 and the command in bits 31:16).
  NvFermiFecsError last_error(uint32_t* command = nullptr);

 private:
  [[nodiscard]] NvFermiStatus send(uint32_t command, uint32_t data);

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvFermiCtxFirmware firmware_;
  uint32_t pause_depth_ = 0;
};

// ---- PGRAPH reset recovery (7.7) ----

struct NvFermiGrRecovery {
  const NvFermiGrTopology* topology = nullptr;
  const NvFermiZbc* zbc = nullptr;
  NvFermiGrInitParams init;          // as at bring-up (firmware kind included)
  NvFermiCtxImages images;           // the images the firmware was loaded from
  uint32_t context_bytes = 0;        // the size the kept golden image has
};
// 7.7: mask(0x400500, 1, 0); HALT_PIPELINE with NVIDIA's firmware (the built-in firmware has no such command); the FECS and GPCCS falcons
// stopped (mask(base + 0x048, 3, 0), base + 0x014 = all) and the PGRAPH and FECS interrupts cleared (0x400100, 0x409004 and 0x409c20
// all-ones); PMC bit 12 pulsed; nvf_gr_init_hw; nvf_ctx_load. The golden image is kept: DeviceError when the reloaded firmware reports
// another context size. A failed halt is reported but the reset goes on (a hung pipeline is why recovery runs). BadArgument without a
// topology or ZBC table.
[[nodiscard]] NvFermiStatus nvf_gr_reset_recover(const NvFermiChip& chip, const NvFermiGrRecovery& recovery, driver::IRegisterSpace& bar0,
                                                 driver::ITimeSource& time, NvFermiCtxInfo* info, bool* halt_failed = nullptr);

}  // namespace hardware::nv_fermi
