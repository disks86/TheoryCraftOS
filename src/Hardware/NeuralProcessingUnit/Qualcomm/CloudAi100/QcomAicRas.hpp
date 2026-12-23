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

// RAS error reports on QAIC_STATUS, channels 14/15 (docs/Hardware/Qualcomm/CloudAi100.md 9.4, 13.2): the device pushes 104-byte reports; the host
// keeps one receive buffer posted (posted again after each message), drops a report that breaks a rule of 13.2, counts the rest per error type with
// saturating counters, keeps the last kRasKept reports decoded for the status tools, and requests a SoC reset (6.3) on an uncorrectable error.
//
// Threads. Every entry point takes mutex_; lock order mutex_, then the MHI's ring lock. The SoC reset is a register write and a read-back: the device
// object notices the lost card through the MHI state (15.3) and re-boots it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicChannel.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhi.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_aic {

inline constexpr uint32_t kRasMessageBytes = 104;
inline constexpr uint16_t kRasMagic = 0x55aa;
inline constexpr uint16_t kRasPayloadBytes = 92;   // `len`: the bytes after the 12-byte header
inline constexpr uint32_t kRasSyndromeBytes = 64;
inline constexpr uint32_t kRasKept = 8;

enum class RasSource : uint32_t { SocMemory = 0, Pcie = 1, Ddr = 2, SystemBus1 = 3, SystemBus2 = 4, NspMemory = 5, TemperatureSensors = 6 };
enum class RasErrorType : uint32_t { Correctable = 0, Uncorrectable = 1, UncorrectableNonFatal = 2 };
enum class RasMessageType : uint8_t { Push = 0, Request = 1, Response = 2 };

struct RasReport {
  uint16_t version = 0;
  uint32_t sequence = 0;
  uint8_t id = 0;
  int32_t result = 0;
  uint32_t source = 0;   // a RasSource value (others are kept as they came: 13.2 does not refuse them)
  RasErrorType error_type = RasErrorType::Correctable;
  uint32_t threshold = 0, ce_count = 0, ue_count = 0, interrupt = 0;
  uint8_t syndrome[kRasSyndromeBytes] = {};
};
// 13.2 handling rules: magic 0x55aa, version 1 or 2, a push, `len` 92, error type 0 to 2, and exactly 104 bytes. False for anything else.
[[nodiscard]] bool decode_ras_report(ConstByteView message, RasReport* out);

// --- the syndrome layouts of 13.2 (packed, from offset 40 of the message: offset 0 of RasReport::syndrome)
struct RasSocMemorySyndrome {
  uint64_t addresses[8];
};
struct RasNspMemorySyndrome {
  uint32_t addresses[8];
  uint8_t nsp_id;
};
struct RasDdrSyndrome {
  uint32_t count, irq_status;
  uint32_t data_31_0[2], data_63_32[2], data_95_64[2], data_127_96[2];
  uint32_t addr_lsb;
  uint16_t addr_msb, parity_bits, instance, err_type;
};
struct RasTemperatureSyndrome {
  uint32_t threshold_type;   // 0 lower, 1 upper, 2 critical
  int32_t temperature;
};
struct RasSystemBus1Syndrome {
  uint32_t slave, err_type;
  uint16_t addr[8];
  uint8_t instance;
};
struct RasSystemBus2Syndrome {
  uint32_t lsb3, msb3, lsb2, msb2, ext_id;
  uint16_t path, op_type, len, redirect;
  uint8_t valid, word_error, non_secure, opc, error_code, trans_type, addr_space, instance;
};
struct RasPcieSyndrome {
  uint32_t bad_tlp, bad_dllp, replay_rollover, replay_timeout, rx_err, internal_ce_count, fc_timeout, poison_tlp, ecrc_err, unsupported_req,
      completer_abort, completion_timeout, addr;
  uint8_t index;
  uint8_t flag;
  bool power_break;   // flag bit 0, meaningful only when the report's version is above 1
};
// Each false when the report is of another source.
[[nodiscard]] bool ras_soc_memory(const RasReport& report, RasSocMemorySyndrome* out);
[[nodiscard]] bool ras_nsp_memory(const RasReport& report, RasNspMemorySyndrome* out);
[[nodiscard]] bool ras_ddr(const RasReport& report, RasDdrSyndrome* out);
[[nodiscard]] bool ras_temperature(const RasReport& report, RasTemperatureSyndrome* out);
[[nodiscard]] bool ras_system_bus1(const RasReport& report, RasSystemBus1Syndrome* out);
[[nodiscard]] bool ras_system_bus2(const RasReport& report, RasSystemBus2Syndrome* out);
[[nodiscard]] bool ras_pcie(const RasReport& report, RasPcieSyndrome* out);
const char* ras_source_name(uint32_t source);

class QcomAicRas final : public IQcomAicChannelClient {
 public:
  struct Counters {
    uint32_t ce = 0, ue = 0, ue_nonfatal = 0;   // saturating (the ce_count, ue_count and ue_nonfatal_count of 17)
    uint32_t dropped = 0;                      // reports that broke a rule, or failed transfers
    uint32_t soc_resets = 0;                   // resets requested for uncorrectable errors
  };

  QcomAicRas(QcomAicMhi& mhi, allocators::IAllocator& allocator);
  QcomAicRas(const QcomAicRas&) = delete;
  QcomAicRas& operator=(const QcomAicRas&) = delete;
  ~QcomAicRas() { close(); }

  [[nodiscard]] MhiStatus open();   // after start_pair(kChannelStatus)
  void close();

  void on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) override;

  Counters counters();
  // The `n`th newest kept report (0: the last); false when fewer were kept.
  [[nodiscard]] bool recent(uint32_t n, RasReport* out);

 private:
  static constexpr uint64_t kCookieReceive = 0x30;

  QcomAicMhi& mhi_;
  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  driver::DmaBuffer receive_;
  bool open_ = false;
  Counters counters_;
  RasReport kept_[kRasKept];
  uint32_t kept_count_ = 0, kept_next_ = 0;
};

}  // namespace hardware::qcom_aic
