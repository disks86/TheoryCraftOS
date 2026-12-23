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

// Every register the OS touches on an AGX GPU (Agx.md 5.1 and 5.2). The rest of the GPU's MMIO belongs to the firmware. The tables are
// short (the document has no register companion), so they are written here rather than generated.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::agx::reg {

using Field = driver::RegisterField;

// --- The `asc` window (0x40000 bytes): the coprocessor's control block, and the asc-mailbox-v4 at +0x8000.
inline constexpr uint64_t kAscControlBytes = 0x4000;   // what the reference driver maps of the control block
inline constexpr uint64_t kAscCpuControl = 0x44;
inline constexpr uint32_t kAscCpuControlRun = 1u << 4;
inline constexpr uint64_t kMailboxBase = 0x8000;
inline constexpr uint64_t kMailboxBytes = 0x4000;
// Offsets from the mailbox base.
inline constexpr uint64_t kA2iControl = 0x110;
inline constexpr uint64_t kI2aControl = 0x114;
inline constexpr uint32_t kControlFull = 1u << 16;
inline constexpr uint32_t kControlEmpty = 1u << 17;
inline constexpr uint64_t kA2iSend0 = 0x800;
inline constexpr uint64_t kA2iSend1 = 0x808;
inline constexpr uint64_t kI2aRecv0 = 0x830;
inline constexpr uint64_t kI2aRecv1 = 0x838;
inline constexpr uint64_t kRecv1EndpointMask = 0xFF;   // bits 31..0 carry it; only the low 8 bits mean something to RTKit

// --- The `sgx` window (0x1000000 bytes): identification, core masks, faults (read only).
inline constexpr uint64_t kSgxBytes = 0x1000000;
inline constexpr uint64_t kIdVersion = 0xD04000;
inline constexpr Field kIdVersionGeneration{24, 8};
inline constexpr Field kIdVersionVariant{16, 8};
inline constexpr Field kIdVersionRevision{8, 8};
inline constexpr uint64_t kIdUnk08 = 0xD04008;
inline constexpr uint64_t kIdCounts1 = 0xD04010;
inline constexpr Field kIdCounts1Cores{0, 8};
inline constexpr Field kIdCounts1ClustersPerDie{8, 8};   // G14X
inline constexpr Field kIdCounts1Dies{16, 4};            // G14X
inline constexpr uint64_t kIdCounts2 = 0xD04014;
inline constexpr Field kIdCounts2Gps{16, 8};
inline constexpr uint64_t kIdUnk18 = 0xD04018;
inline constexpr uint64_t kIdClusters = 0xD0401C;
inline constexpr Field kIdClustersCount{12, 8};          // G13 and G14
inline constexpr uint64_t kCoreMaskG13[] = {0xD01500, 0xD01514};
inline constexpr uint64_t kCoreMaskG14X[] = {0xE01500, 0xE01504, 0xE01508};

// ID_VERSION generation codes.
inline constexpr uint32_t kGenerationCodeG13 = 4, kGenerationCodeG14 = 5, kGenerationCodeG14X = 6;

// Fault registers.
inline constexpr uint64_t kFaultInfo = 0x17030;          // G13 and single-cluster G14
inline constexpr uint64_t kFaultInfoG14X = 0xD8C0;
inline constexpr uint64_t kFaultAddrG14X = 0xD8C8;

}  // namespace hardware::agx::reg
