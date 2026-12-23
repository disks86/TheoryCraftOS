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

// State reads for snapshots and hang reports (docs/Hardware/Qualcomm/AdrenoA7xx.md sections 6.4 and 6.5):
//
// - crash-dumper script helpers over adreno_gmu::AdrenoGmuCrashDumper: register reads behind the CD aperture (CP_APERTURE_CNTL_CD with PIPE,
//   CLUSTER and CONTEXT, set back to 0 afterwards), and shader-processor memory reads through SP_READ_SEL and the SP_AHB_READ_APERTURE window
//   with SP_DBG_CNTL bits 1:0 = 3 during the read;
// - the GX debug bus (DBGC_CFG_DBGBUS_SEL_A..D, 1 us, TRACE_BUF2 then TRACE_BUF1) and the CX debug bus in the `cx_dbgc` window, with the A7xx
//   selector PING_INDEX[7:0] | PING_BLK_SEL[24:16] (the A702, an A6xx design, uses the A6xx layout PING_BLK_SEL[15:8] of the CX DBGC
//   registers).
//
// The block numbers of the debug bus (a7xx_debugbus_id) are not in the document: callers pass them (an open gap of the status file).
// GX must be on for everything here (the caller holds OOB GPU_SET, AdrenoA7xxGmu::hold_gx). Not locked: the snapshot path owns these.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCrashDumper.hpp"

namespace hardware::adreno_a7xx {

// ----------------------------------------------------------------------------------------------------------------- crash dumper (6.4)

// CP_APERTURE_CNTL_CD = PIPE[13:12] | CLUSTER[10:8] | CONTEXT[5:4]. False when a value does not fit its field.
[[nodiscard]] bool crash_dump_aperture(Pipe pipe, uint32_t cluster, uint32_t context, uint32_t* value);

// Adds: aperture write, the read of `dwords` registers from `reg`, aperture back to 0. Nothing is added on failure (the script stays usable).
[[nodiscard]] adreno_gmu::AdrenoGmuCrashDumper::Status add_banked_read(adreno_gmu::AdrenoGmuCrashDumper& dumper, Pipe pipe, uint32_t cluster,
                                                                       uint32_t context, uint32_t reg, uint32_t dwords, uint32_t* data_offset);

// One SP_READ_SEL selection (section 6.4 field list).
struct SpReadSelect {
  uint32_t sptp = 0;        // 3:0
  uint32_t usptp = 0;       // 7:4
  uint32_t state_type = 0;  // 15:8
  uint32_t pipe = 0;        // 17:16
  uint32_t location = 0;    // 20:18
  uint32_t slice = 0;       // 25:21
  uint32_t context = 0;     // 30:26
};
// The SP_READ_SEL word. False when a field does not fit.
[[nodiscard]] bool sp_read_select(const SpReadSelect& select, uint32_t* value);
inline constexpr uint32_t kSpDbgCntlRead = 0x3;   // SP_DBG_CNTL bits 1:0 during an SP read
inline constexpr uint32_t kSpReadApertureDwords = 0x1000;   // the SP_AHB_READ_APERTURE window 0x0c000..0x0cfff

// Adds: SP_READ_SEL, SP_DBG_CNTL = 3, the read of `dwords` dwords of SP_AHB_READ_APERTURE from `offset`, SP_DBG_CNTL = 0. BadCount when the
// range leaves the aperture window.
[[nodiscard]] adreno_gmu::AdrenoGmuCrashDumper::Status add_sp_read(adreno_gmu::AdrenoGmuCrashDumper& dumper, const SpReadSelect& select,
                                                                   uint32_t offset, uint32_t dwords, uint32_t* data_offset);

// ----------------------------------------------------------------------------------------------------------------- debug bus (6.5)

// The selector word of block `block`, index `index`. False when the block does not fit the chip's PING_BLK_SEL field.
[[nodiscard]] bool debugbus_selector(const ChipConfig& chip, uint32_t block, uint8_t index, uint32_t* value);

// One 64-bit sample of the debug bus: TRACE_BUF2 (first word read) and TRACE_BUF1.
struct DebugbusSample {
  uint32_t trace_buf2 = 0;
  uint32_t trace_buf1 = 0;
};
inline constexpr uint64_t kDebugbusSettleUs = 1;

// The GX debug bus through the GPU window.
[[nodiscard]] bool read_gx_debugbus(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, driver::ITimeSource& time, uint32_t block,
                                    uint8_t index, DebugbusSample* out);
// The CX debug bus through the `cx_dbgc` window (dword offsets of reg::cx_dbgc). False also when the window is too short for TRACE_BUF2.
[[nodiscard]] bool read_cx_debugbus(driver::IRegisterSpace& cx_dbgc, const ChipConfig& chip, driver::ITimeSource& time, uint32_t block,
                                    uint8_t index, DebugbusSample* out);

}  // namespace hardware::adreno_a7xx
