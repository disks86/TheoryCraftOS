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

// The registers of the AMD Sensor Fusion Hub (the MP2, a small processor in Ryzen mobile SoCs that runs the sensors) and the layout of the commands
// and of the sensor data, for both interface generations:
//
//   SFH 1.0 (PCI 1022:15E4: Renoir, Cezanne, Rembrandt): the host writes a command to the C2P ("CPU to MP2") mailbox registers - enable a sensor
//     with the bus address of a DMA buffer it allocated for that sensor, disable it, stop all. The MP2 says which sensors it has in P2C_MSG3 ("MP2
//     to CPU"); the low nibble of that register is the interface version, and version 2 firmware answers each command in P2C_MSG0 (v1 does not).
//     The firmware writes each enabled sensor's values (32-bit integers, 1000 times the HID report value) into its DMA buffer.
//   SFH 1.1 (PCI 1022:164A: Phoenix, Hawk Point, Strix): the firmware keeps a shared memory area (its physical address is in C2P_MSG22, in 2 MiB
//     units) that starts with metadata (firmware version, the list of sensors) and has one block per sensor with IEEE-754 single-precision values.
//     Commands use a different bit layout and are always answered in P2C_MSG0.
//
// The values were compared one by one with Linux 6.12's amd_sfh driver (drivers/hid/amd-sfh-hid); none has been tried on real hardware yet. Everything
// else in the driver uses only these names. The test's MP2 model has its own numbers.
#pragma once
#include <stdint.h>
#include "Hardware/Mmio.hpp"

namespace hardware {

// The MP2's register window (BAR 2). A test hands in a model.
class IAmdSfhRegisters {
 public:
  virtual uint32_t read32(uint32_t offset) = 0;
  virtual void write32(uint32_t offset, uint32_t value) = 0;
  // One 64-bit write (Linux uses writeq for the DMA address).
  virtual void write64(uint32_t offset, uint64_t value) = 0;

 protected:
  constexpr IAmdSfhRegisters() = default;
  ~IAmdSfhRegisters() = default;
};

class MmioAmdSfhRegisters final : public IAmdSfhRegisters {
 public:
  explicit MmioAmdSfhRegisters(const MmioRegion& region) : region_(region) {}
  uint32_t read32(uint32_t offset) override { return region_.read32(offset); }
  void write32(uint32_t offset, uint32_t value) override { region_.write32(offset, value); }
  void write64(uint32_t offset, uint64_t value) override { region_.write64(offset, value); }

 private:
  MmioRegion region_;
};

enum class AmdSfhGeneration : uint8_t {
  None,
  Sfh10V1,      // 15E4, firmware interface version 1: commands are not answered
  Sfh10V2,      // 15E4, firmware interface version 2: commands answered in P2C_MSG0
  Sfh11,        // 164A: shared memory with float values, commands answered in P2C_MSG0
};

// The sensors the MP2 knows (only those that map to an ISensor kind are used).
enum class AmdSfhSensorType : uint8_t { Accelerometer, Gyroscope, Magnetometer, AmbientLight, HumanPresence };

namespace amd_sfh_layout {

// ---- PCI -------------------------------------------------------------------------------------------------------------------------------------
constexpr uint16_t kVendorAmd = 0x1022;
constexpr uint16_t kDeviceSfh10 = 0x15E4;
constexpr uint16_t kDeviceSfh11 = 0x164A;
constexpr uint8_t kRegisterBar = 2;
constexpr uint32_t kRegisterBytes = 0x20000;       // what the registers below need

// ---- Mailbox registers -----------------------------------------------------------------------------------------------------------------------
// The 1.1 hub of Zen 5 processors (family 1Ah) has its mailbox elsewhere ("later").
constexpr uint32_t kLaterMailboxFamily = 0x1A;
constexpr uint32_t c2p(uint32_t n, bool later = false) { return (later ? 0x10900 : 0x10500) + n * 4; }
constexpr uint32_t p2c(uint32_t n, bool later = false) { return (later ? 0x10500 : 0x10680) + n * 4; }

constexpr uint32_t kCommand = 0;                       // C2P: writing it gives the command
constexpr uint32_t kV1Parameter = 1, kV1Address = 2;   // C2P, 1.0 v1: buffer layout and length; DMA address (64 bits)
constexpr uint32_t kV2Address = 1;                     // C2P, 1.0 v2 (and cleared by 1.1's disable): DMA address (64 bits)
constexpr uint32_t kPresence = 4;                      // C2P: the presence sensor's value
constexpr uint32_t kV2Light = 5;                       // C2P, 1.0 v2: the ambient light sensor's value, 15 bits
constexpr uint32_t kV2LightMask = 0x7FFF;
constexpr uint32_t kSharedMemory = 22;                 // C2P, 1.1: physical address of the shared memory >> 21
constexpr uint32_t kResponse = 0;                      // P2C
constexpr uint32_t kActiveStatus = 3;                  // P2C, 1.0: interface version (bits 3:0) and sensor mask (from bit 4)
constexpr uint32_t kSharedMemoryShift = 21;
constexpr uint32_t kSharedMemoryBytes = 128 * 1024;

// ---- Commands ----------------------------------------------------------------------------------------------------------------------------------
constexpr uint32_t kCmdEnable = 1, kCmdDisable = 2, kCmdStopAll = 8;   // (stop all: 1.0 only)
constexpr uint32_t kPeriodMs = 200;                                    // the period asked for

// 1.0 v1 command: cmd_id 7:0, sensor_id 15:8, period 31:16.
constexpr uint32_t v1_command(uint32_t cmd, uint32_t sensor, uint32_t period) { return (cmd & 0xFF) | ((sensor & 0xFF) << 8) | ((period & 0xFFFF) << 16); }
// 1.0 v1 parameter: buf_layout 1:0, buf_length 7:2.
constexpr uint32_t v1_parameter(uint32_t layout, uint32_t length) { return (layout & 3) | ((length & 0x3F) << 2); }

// 1.0 v2 command: cmd_id 3:0, intr_disable 4, length 14:8, mem_type 15 (1: the value comes in a C2P register), sensor_id 23:16, period 31:24.
constexpr uint32_t v2_command(uint32_t cmd, uint32_t sensor, uint32_t length, bool c2p_memory, bool interrupt_disable, uint32_t period) {
  return (cmd & 0xF) | (interrupt_disable ? 1u << 4 : 0) | ((length & 0x7F) << 8) | (c2p_memory ? 1u << 15 : 0) | ((sensor & 0xFF) << 16) | ((period & 0xFF) << 24);
}
// 1.0 v2 response: status 1:0, out_in_c2p 2, response 7:4, sub_cmd 15:8, sensor_id 21:16.
constexpr uint32_t v2_response_status(uint32_t r) { return r & 3; }
constexpr uint32_t v2_response_code(uint32_t r) { return (r >> 4) & 0xF; }
constexpr uint32_t v2_response_sensor(uint32_t r) { return (r >> 16) & 0x3F; }
constexpr uint32_t kV2SensorEnabled = 4, kV2SensorDisabled = 5;
constexpr uint32_t kV2InterfaceVersion = 2;                        // in the low nibble of the active status
constexpr uint32_t kV2BufferLength = 16;

// 1.1 command: sensor_id 3:0, cmd_id 7:4, sub_cmd_id 15:8, sub_cmd_value 27:16, intr_disable 31.
constexpr uint32_t v11_command(uint32_t cmd, uint32_t sensor, uint32_t sub_value) { return (sensor & 0xF) | ((cmd & 0xF) << 4) | ((sub_value & 0xFFF) << 16); }
// 1.1 response: response 7:0 (0 = done), sensor_id 11:8, cmd_id 15:12.
constexpr uint32_t v11_response_code(uint32_t r) { return r & 0xFF; }
constexpr uint32_t v11_response_sensor(uint32_t r) { return (r >> 8) & 0xF; }
constexpr uint32_t v11_response_command(uint32_t r) { return (r >> 12) & 0xF; }

// Waiting for an answer: Linux polls every 500 us for up to 10 s. Here 1.6 s, since the boot waits for it, and start-up gives up at the first command that is
// not answered, so a dead MP2 costs one timeout, not one per sensor.
constexpr uint32_t kResponsePollUs = 500, kResponseAttempts = 3200;
// 1.1: Linux sleeps 5 s before it reads the metadata. Here: until the metadata is filled in, for at most 2 s.
constexpr uint32_t kFirmwarePollUs = 1000, kFirmwareAttempts = 2000;

// ---- Sensors -----------------------------------------------------------------------------------------------------------------------------------
// The scales are what Linux divides by, times the unit exponent of the HID descriptor it reports with (-2 for motion, -3 for the magnetometer, -1 for light).
struct SensorEntry {
  AmdSfhSensorType type;
  uint8_t v10_id;          // the MP2's sensor number in commands on 1.0; also its bit in (active status >> 4)
  uint8_t v11_id;          // the same on 1.1; also its bit in the sensor list, and the number of its data block
  uint8_t axes;
  float v10_scale;         // 1.0: raw int32 * scale = the ISensor unit
  float v11_scale;         // 1.1: float * scale
};
constexpr SensorEntry kSensors[] = {
    {AmdSfhSensorType::Accelerometer, 0, 0, 3, 1e-5f, 1e-4f},     // g
    {AmdSfhSensorType::Gyroscope, 1, 1, 3, 1e-5f, 1e-5f},         // degrees per second
    {AmdSfhSensorType::Magnetometer, 2, 2, 3, 1e-6f, 1e-5f},      // gauss
    {AmdSfhSensorType::AmbientLight, 19, 4, 1, 1e-4f, 1e-1f},     // lux
    {AmdSfhSensorType::HumanPresence, 16, 5, 1, 1.0f, 1.0f},      // non-zero = someone there
};
constexpr uint32_t kSensorCount = sizeof(kSensors) / sizeof(kSensors[0]);
constexpr float kV2LightScale = 1e-1f;                             // 1.0 v2: the register's value * scale = lux

// The presence sensor's register: distance 15:0, probability 23:16, then whether someone is there (1.0: 27:24, 1.1: 25:24).
constexpr uint32_t v10_presence(uint32_t r) { return (r >> 24) & 0xF; }
constexpr uint32_t v11_presence(uint32_t r) { return (r >> 24) & 3; }

// 1.0 DMA buffer per sensor: 8 words; the values are words 0..2.
constexpr uint32_t kV10BufferWords = 8;

// 1.1 shared memory: metadata at 0 (word 0 platform, word 1 firmware version, word 2 the sensors in its low half), sensor block n at 1024 + n * 256; in a block:
// u64 timestamp, u32 interrupt count, u32 state, then the values (float x, y, z, or float lux).
constexpr uint32_t kV11FirmwareVersion = 4, kV11SensorList = 8, kV11SensorListMask = 0xFFFF;
constexpr uint32_t kV11BlockBytes = 256, kV11BlocksStart = 1024;
constexpr uint32_t kV11InterruptCount = 8, kV11Values = 16;
constexpr uint32_t v11_block(uint8_t sensor_id) { return kV11BlocksStart + uint32_t{sensor_id} * kV11BlockBytes; }

}  // namespace amd_sfh_layout

// Plausibility limits for values from the firmware (untrusted): a sample outside is dropped. Wide enough for any real sensor.
namespace amd_sfh_limits {
constexpr float kMaxAccelerationG = 64.0f;
constexpr float kMaxAngularDps = 10000.0f;
constexpr float kMaxFluxGauss = 100.0f;
constexpr float kMaxLux = 200000.0f;          // full sunlight is about 120 000
}  // namespace amd_sfh_limits

}  // namespace hardware
