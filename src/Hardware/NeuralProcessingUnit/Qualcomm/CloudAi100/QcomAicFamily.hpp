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

// The parts of the Cloud AI 100 family and what each one selects (docs/Hardware/Qualcomm/CloudAi100.md 1.1, 1.2, 8.1, 8.3), plus the kernel's
// timeouts (6.5). There is no chip-ID register: the PCI device ID picks the family and the family picks everything else.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicRegisters.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::qcom_aic {

inline constexpr uint16_t kVendorQualcomm = 0x17cb;

enum class Family : uint8_t { Aic100, Aic200, Aic200Vf };

// One Sahara image a family's SBL may ask for (8.3): the image ID of the READ_DATA request and the linux-firmware name of its file.
struct SaharaImage {
  uint32_t id;
  const char* file;
};

struct FamilyConfig {
  Family family;
  const char* controller_name;     // the MHI controller name of 1.2 ("AIC100"), used to select behaviour
  uint8_t bar_mask;                // the memory BARs among 0-5 that must be present, as a bit mask (4.1)
  uint8_t mhi_bar;                 // BAR holding the MHI registers
  uint8_t dbc_bar;                 // BAR holding the DBC registers
  const char* sbl_image;           // first-stage image over BHI/BHIe; nullptr where the PF boots the card (AIC200 VF)
  bool sbl_over_bhie;              // AIC200: BHIe with bhie_segment_bytes segments; AIC100/080: BHI
  uint32_t bhie_segment_bytes;
  bool has_sahara;                 // AIC200 VF has no Sahara channel
  bool sahara_streaming;           // AIC200: a stream of complete transfers; AIC100: one chained transfer per READ_DATA (8.4, 16.6)
  bool has_boot_timesync;          // QAIC_TIMESYNC 20/21: AIC100 family only (7.7, 13.3)
  ArrayView<const SaharaImage> sahara_images;
};

struct DeviceId {
  uint16_t device;
  const char* name;
  Family family;
};
// 1.1. Every AIC100 SKU (SA9000P included) uses 0xa100; there is no subsystem or revision decode.
inline constexpr DeviceId kDeviceIds[] = {
    {0xa100, "Qualcomm Cloud AI 100", Family::Aic100},
    {0xa080, "Qualcomm Cloud AI 80", Family::Aic100},
    {0xa110, "Qualcomm AIC200", Family::Aic200},
    {0xa111, "Qualcomm AIC200 virtual function", Family::Aic200Vf},
};

// The family of a PCI device ID of vendor 0x17cb, or nullptr for an ID this unit does not drive.
const DeviceId* find_device(uint16_t vendor, uint16_t device);
const FamilyConfig& family_config(Family family);

// Whether the family creates this channel pair (8.1; `pair` indexes reg::kChannelPairs).
bool family_has_channel(const FamilyConfig& config, const reg::ChannelPair& pair);
// The pair whose uplink or downlink channel is `channel`, or nullptr.
const reg::ChannelPair* channel_pair(uint32_t channel);
// The file of Sahara image `id` for the family, or the empty view when the family's table has no such image (the host then answers RESET, 8.4).
StringView sahara_image_file(const FamilyConfig& config, uint32_t id);

// --- 6.5 timeouts, in microseconds
inline constexpr uint64_t kMhiTimeoutUs = 2'000'000;            // register polls, BHI load, command completion, state transitions
inline constexpr uint64_t kMhiPollIntervalUs = 25'000;          // reset and ready polls
inline constexpr uint64_t kBhiPollIntervalUs = 1'000;           // the BHI status poll between interrupts (the kernel waits on the interrupt)
inline constexpr uint64_t kControlResponseTimeoutUs = 60'000'000;
inline constexpr uint32_t kControlSpaceRetries = 20;
inline constexpr uint64_t kControlSpaceRetryUs = 100'000;
inline constexpr uint64_t kWaitDefaultTimeoutUs = 5'000'000;
inline constexpr uint64_t kDatapathPollIntervalUs = 100;
inline constexpr uint64_t kTimesyncPeriodUs = 1'000'000;
inline constexpr uint64_t kSblRecoveryIntervalUs = 1'000'000;
inline constexpr uint64_t kSblRecoveryTimeoutUs = 25'000'000;

// The SOC_HW_VERSION value to use instead of reading register 0x224 (16.1): family 6, device 0x011, major 2, minor 0.
inline constexpr uint32_t kSocHwVersion = 0x60110200;
struct SocHwVersion {
  uint8_t family;
  uint16_t device;
  uint8_t major, minor;
};
// The field layout of 5.1 (31:28 family, 27:16 device, 15:8 major, 7:0 minor).
constexpr SocHwVersion decode_soc_hw_version(uint32_t value) {
  return {static_cast<uint8_t>(value >> 28), static_cast<uint16_t>((value >> 16) & 0xfff), static_cast<uint8_t>((value >> 8) & 0xff),
          static_cast<uint8_t>(value & 0xff)};
}

// QTimer ticks (19.2 MHz) to microseconds: ticks * 10 / 192, without overflowing for any 64-bit tick count.
constexpr uint64_t qtimer_ticks_to_us(uint64_t ticks) { return (ticks / 192) * 10 + (ticks % 192) * 10 / 192; }

}  // namespace hardware::qcom_aic
