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

// The GPU power management unit of A530 and A540 (docs/Hardware/Qualcomm/AdrenoA5xx.md 3, 5, 8, 15):
//
//   GpmuFirmware          the `.fw2` container (an untrusted file: every check of section 8)
//   build_gpmu_load_ib()  the indirect buffer of PKT4 writes that puts the microcode into GPMU_INST_RAM (the CP runs it from ring 0)
//   write_agc_message()   the limits-management configuration message in the GPMU data RAM
//   gpmu_power_init()     the power init of section 15 (limits management, power collapse, load, start), with the ring part behind IGpmuRing
//
// The A530/A540 SP and RB/CCU power domains switched through the GPMU at resume are in AdrenoA5xxHwInit (resume_gpu).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a5xx {

// --- The .fw2 container (8) ---
inline constexpr uint32_t kGpmuImageId = 2;
// GPMU_INST_RAM_BASE (0x8800) to GPMU_DATA_RAM_BASE (0x9800): the instruction RAM holds 0x1000 dwords. A longer image would be written into the
// data RAM, so it is refused (status file, open gaps).
inline constexpr uint32_t kGpmuInstructionRamDwords = 0x1000;
inline constexpr uint32_t kGpmuChunkDwords = 127;   // one PKT4 carries at most 127 registers

enum class GpmuImageError : uint8_t {
  None,
  TooShort,       // under 8 bytes, or not whole dwords
  BadCount,       // g[0] < 2 or g[0] >= file dwords
  NotGpmu,        // g[1] != 2
  BadHeader,      // the header length leaves no microcode (H > g[0] - 2, or no dword after it)
  TooLarge,       // more microcode than the instruction RAM holds
};
const char* gpmu_image_error_name(GpmuImageError error);

class GpmuFirmware {
 public:
  // Reads `file` (which must outlive this object). False, with error(), when a check fails: the GPMU load and start are then skipped.
  [[nodiscard]] bool parse(ConstByteView file);
  GpmuImageError error() const { return error_; }
  // The microcode dwords (little-endian, as in the file).
  ConstByteView microcode() const { return microcode_; }
  uint32_t microcode_dwords() const { return static_cast<uint32_t>(microcode_.size() / 4); }

 private:
  ConstByteView microcode_;
  GpmuImageError error_ = GpmuImageError::TooShort;
};

// Bytes of the load IB for `dwords` microcode dwords: (n + n / 127 + 1) * 4.
constexpr uint64_t gpmu_ib_bytes(uint32_t dwords) { return (uint64_t{dwords} + dwords / kGpmuChunkDwords + 1) * 4; }
// Writes the load IB into `out` (at least gpmu_ib_bytes() long): per chunk of at most 127 dwords a PKT4 header for GPMU_INST_RAM_BASE + offset,
// then the chunk. Returns the IB's length in dwords, 0 when `out` is too small or there is no microcode.
[[nodiscard]] uint32_t build_gpmu_load_ib(const GpmuFirmware& firmware, ByteView out);
// The ring part of the load: CP_SET_PROTECTED_MODE 0, CP_INDIRECT_BUFFER_PFE (address, dwords), CP_SET_PROTECTED_MODE 1.
void write_gpmu_load_stream(adreno_cs::StreamWriter& out, uint64_t ib_address, uint32_t ib_dwords);

// --- The AGC message (8) ---
namespace agc {
inline constexpr uint32_t kInitMsgMagic = 0x9805, kMsgState = 0x9807, kMsgCommand = 0x9808, kMsgPayloadSize = 0x980a, kMsgPayload = 0x980c;
inline constexpr uint32_t kMagic = 0xBABEFACE;
inline constexpr uint32_t kPowerConfigProductionId = 1;
inline constexpr uint32_t kStateA530 = 1, kStateA540 = 0x80000001;
inline constexpr uint32_t kMaxPower = 5448;              // the document's unit guess: mW
inline constexpr uint32_t kLevelConfig = 0xFFFFFCFC;     // ~0x303
inline constexpr uint32_t kLmBclDisabled = 1u << 24, kLmThrottleDisable = 2u << 8, kLmVersionShift = 17;
inline constexpr uint32_t kLmEnableGpmuAdaptive = 1u << 0, kLmIsenseEnable = 1u << 4, kLmEnableError = 3u << 4, kLmLlmEnabled = 1u << 16;
inline constexpr uint32_t kPayloadSizeA530 = 16, kPayloadSizeA540 = 144;
inline constexpr uint32_t kA540LmConfigIndex = 34, kA540LevelConfigIndex = 35;
}  // namespace agc
// The A540 LM configuration: BCL disabled, the chip ID's patch level, throttling disabled (0x01020200 for patch 1).
constexpr uint32_t a540_lm_config(uint32_t chip_id) {
  return agc::kLmBclDisabled | (uint32_t{chip_patch_level(chip_id)} << agc::kLmVersionShift) | agc::kLmThrottleDisable;
}
struct AgcParams {
  uint32_t chip_id = 0;
  uint32_t fast_rate_mhz = 0;
  uint32_t fast_rate_millivolts = 0;   // 0 when no OPP lies exactly at the fast rate
};
// Writes the message in the documented order: MSG_STATE, MSG_COMMAND, the payload dwords, MSG_PAYLOAD_SIZE, INIT_MSG_MAGIC. A530 and A540 only;
// false (nothing written) for other chips.
[[nodiscard]] bool write_agc_message(driver::IRegisterSpace& gpu, const ChipInfo& chip, const AgcParams& params);

// --- Power init (15) ---
// The A530 limits-management sequence table, written in this order.
struct RegisterValue {
  uint32_t reg, value;
};
inline constexpr RegisterValue kA530LmSequence[] = {
    {0xB9A1, 0x00010303}, {0xB9A2, 0x13000000}, {0xB9A3, 0x00460020}, {0xB9A4, 0x10000000}, {0xB9A5, 0x040A1707}, {0xB9A6, 0x00010000},
    {0xB9A7, 0x0E000904}, {0xB9A8, 0x10000000}, {0xB9A9, 0x01165000}, {0xB9AA, 0x000E0002}, {0xB9AB, 0x03884141}, {0xB9AC, 0x10000840},
    {0xB9AD, 0x572A5000}, {0xB9AE, 0x00000003}, {0xB9AF, 0x00000000}, {0xB9B0, 0x10000000}, {0xB828, 0x6C204010}, {0xB829, 0x6C204011},
    {0xB82A, 0x6C204012}, {0xB82B, 0x6C204013}, {0xB82C, 0x6C204014}, {0xB90F, 0x00000004}, {0xB910, 0x00000002}, {0xB911, 0x00000002},
    {0xB912, 0x00000002}, {0xB913, 0x00000002}, {0xB92F, 0x00000004}, {0xB930, 0x00000005}, {0xB931, 0x00000005}, {0xB932, 0x00000005},
    {0xB933, 0x00000005}, {0xB96F, 0x00000001}, {0xB970, 0x00000003}, {0xB94F, 0x00000004}, {0xB950, 0x0000000B}, {0xB951, 0x0000000B},
    {0xB952, 0x0000000B}, {0xB953, 0x0000000B}, {0xB907, 0x00000019}, {0xB927, 0x00000019}, {0xB947, 0x00000019}, {0xB967, 0x00000019},
    {0xB987, 0x00000019}, {0xB906, 0x00220001}, {0xB926, 0x00220001}, {0xB946, 0x00220001}, {0xB966, 0x00220001}, {0xB986, 0x00300000},
    {0xAC40, 0x0340FF41}, {0xAC41, 0x03BEFED0}, {0xAC42, 0x00331FED}, {0xAC43, 0x021FFDD3}, {0xAC44, 0x5555AAAA}, {0xAC45, 0x5555AAAA},
    {0xB9BA, 0x00000008},
};
inline constexpr uint32_t kGpmuVoltageLevel0 = 0x80000000, kGpmuPowerThreshold = 0x80000000u | 6000;
inline constexpr uint32_t kGpmuRunning = 0xBABEFACE;
inline constexpr uint64_t kGpmuStartTimeoutUs = 25, kGpmuStartPollUs = 1;

// The ring part of the GPMU load: runs the stream of write_gpmu_load_stream() on ring 0, flushes and waits for idle. The device implements it.
class IGpmuRing {
 public:
  [[nodiscard]] virtual bool run_gpmu_load(uint64_t ib_address, uint32_t ib_dwords) = 0;

 protected:
  ~IGpmuRing() = default;
};

struct GpmuLoad {
  uint64_t ib_address = 0;   // 0 / 0 dwords: no load IB (the firmware failed its checks): steps 3 to 6 are skipped
  uint32_t ib_dwords = 0;
};
enum class GpmuStatus : uint8_t {
  Running,       // the firmware reported 0xBABEFACE
  NotStarted,    // no load IB, or the firmware did not report within 25 us (not fatal: no advanced power collapse)
  LoadFailed,    // the ring did not go idle after the load: the hardware init fails
  NotGpmuChip,   // not an A530/A540: nothing was written
};
struct GpmuResult {
  GpmuStatus status = GpmuStatus::NotGpmuChip;
  uint32_t firmware_error = 0;   // A540 GPMU_GENERAL_1 (non-zero: the firmware's init error code, logged)
  bool ok() const { return status == GpmuStatus::Running || status == GpmuStatus::NotStarted; }
};
const char* gpmu_status_name(GpmuStatus status);
// Steps 1 to 7 of the GPMU power init (after CP_ME_INIT).
[[nodiscard]] GpmuResult gpmu_power_init(driver::IRegisterSpace& gpu, const ChipInfo& chip, const AgcParams& agc_params, const GpmuLoad& load,
                                         IGpmuRing& ring, driver::ITimeSource& time);

}  // namespace hardware::adreno_a5xx
