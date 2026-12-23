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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicRas.hpp"
#include <initializer_list>
#include "Utility/ByteStream.hpp"

namespace hardware::qcom_aic {

namespace {

constexpr uint32_t kChannelDown = reg::kChannelStatus + 1;
constexpr uint32_t kSyndromeOffset = 40;

ByteReader syndrome_reader(const RasReport& report) { return ByteReader(ConstByteView(report.syndrome)); }

void saturating_add(uint32_t& counter) { counter += counter != UINT32_MAX; }

}  // namespace

bool decode_ras_report(ConstByteView message, RasReport* out) {
  if (message.size() != kRasMessageBytes) [[unlikely]] return false;
  ByteReader r(message);
  const uint16_t magic = r.le16();
  RasReport report;
  report.version = r.le16();
  report.sequence = r.le32();
  const uint8_t type = r.u8();
  report.id = r.u8();
  const uint16_t length = r.le16();
  report.result = static_cast<int32_t>(r.le32());
  report.source = r.le32();
  const uint32_t error_type = r.le32();
  report.threshold = r.le32();
  report.ce_count = r.le32();
  report.ue_count = r.le32();
  report.interrupt = r.le32();
  if (!r.ok() || r.position() != kSyndromeOffset || !r.read_into(ByteView(report.syndrome))) [[unlikely]] return false;
  if (magic != kRasMagic || report.version == 0 || report.version > 2 || type != static_cast<uint8_t>(RasMessageType::Push) ||
      length != kRasPayloadBytes || error_type > static_cast<uint32_t>(RasErrorType::UncorrectableNonFatal)) [[unlikely]]
    return false;
  report.error_type = static_cast<RasErrorType>(error_type);
  *out = report;
  return true;
}

bool ras_soc_memory(const RasReport& report, RasSocMemorySyndrome* out) {
  if (report.source != static_cast<uint32_t>(RasSource::SocMemory)) return false;
  ByteReader r = syndrome_reader(report);
  for (uint64_t& a : out->addresses) a = r.le64();
  return r.ok();
}

bool ras_nsp_memory(const RasReport& report, RasNspMemorySyndrome* out) {
  if (report.source != static_cast<uint32_t>(RasSource::NspMemory)) return false;
  ByteReader r = syndrome_reader(report);
  for (uint32_t& a : out->addresses) a = r.le32();
  out->nsp_id = r.u8();
  return r.ok();
}

bool ras_ddr(const RasReport& report, RasDdrSyndrome* out) {
  if (report.source != static_cast<uint32_t>(RasSource::Ddr)) return false;
  ByteReader r = syndrome_reader(report);
  out->count = r.le32();
  out->irq_status = r.le32();
  for (uint32_t* pair : {out->data_31_0, out->data_63_32, out->data_95_64, out->data_127_96}) {
    pair[0] = r.le32();
    pair[1] = r.le32();
  }
  out->addr_lsb = r.le32();
  out->addr_msb = r.le16();
  out->parity_bits = r.le16();
  out->instance = r.le16();
  out->err_type = r.le16();
  return r.ok();
}

bool ras_temperature(const RasReport& report, RasTemperatureSyndrome* out) {
  if (report.source != static_cast<uint32_t>(RasSource::TemperatureSensors)) return false;
  ByteReader r = syndrome_reader(report);
  out->threshold_type = r.le32();
  out->temperature = static_cast<int32_t>(r.le32());
  return r.ok();
}

bool ras_system_bus1(const RasReport& report, RasSystemBus1Syndrome* out) {
  if (report.source != static_cast<uint32_t>(RasSource::SystemBus1)) return false;
  ByteReader r = syndrome_reader(report);
  out->slave = r.le32();
  out->err_type = r.le32();
  for (uint16_t& a : out->addr) a = r.le16();
  out->instance = r.u8();
  return r.ok();
}

bool ras_system_bus2(const RasReport& report, RasSystemBus2Syndrome* out) {
  if (report.source != static_cast<uint32_t>(RasSource::SystemBus2)) return false;
  ByteReader r = syndrome_reader(report);
  for (uint32_t* w : {&out->lsb3, &out->msb3, &out->lsb2, &out->msb2, &out->ext_id}) *w = r.le32();
  for (uint16_t* h : {&out->path, &out->op_type, &out->len, &out->redirect}) *h = r.le16();
  for (uint8_t* b : {&out->valid, &out->word_error, &out->non_secure, &out->opc, &out->error_code, &out->trans_type, &out->addr_space, &out->instance})
    *b = r.u8();
  return r.ok();
}

bool ras_pcie(const RasReport& report, RasPcieSyndrome* out) {
  if (report.source != static_cast<uint32_t>(RasSource::Pcie)) return false;
  ByteReader r = syndrome_reader(report);
  for (uint32_t* w : {&out->bad_tlp, &out->bad_dllp, &out->replay_rollover, &out->replay_timeout, &out->rx_err, &out->internal_ce_count,
                      &out->fc_timeout, &out->poison_tlp, &out->ecrc_err, &out->unsupported_req, &out->completer_abort, &out->completion_timeout,
                      &out->addr})
    *w = r.le32();
  out->index = r.u8();
  out->flag = r.u8();
  out->power_break = report.version > 1 && (out->flag & 1u) != 0;
  return r.ok();
}

const char* ras_source_name(uint32_t source) {
  static constexpr const char* kNames[] = {"SoC memory", "PCIe", "DDR", "system bus 1", "system bus 2", "NSP memory", "temperature sensors"};
  return source < sizeof(kNames) / sizeof(kNames[0]) ? kNames[source] : "unknown";
}

// --------------------------------------------------------------------------------------------------------------------------------------------------

QcomAicRas::QcomAicRas(QcomAicMhi& mhi, allocators::IAllocator& allocator) : mhi_(mhi), allocator_(allocator) {}

MhiStatus QcomAicRas::open() {
  kernel::ScopedMutex lock(mutex_);
  if (open_) [[unlikely]] return MhiStatus::BadArgument;
  if (!receive_.allocate(allocator_, kRasMessageBytes, kCacheLineBytes)) [[unlikely]] return MhiStatus::NoMemory;
  open_ = true;
  const MhiStatus status = mhi_.post_receive(kChannelDown, QcomAicMhi::Buffer{receive_.bus(), kRasMessageBytes, kCookieReceive});
  if (status != MhiStatus::Ok) [[unlikely]] {
    open_ = false;
    receive_.release();
  }
  return status;
}

void QcomAicRas::close() {
  kernel::ScopedMutex lock(mutex_);
  open_ = false;
  receive_.release();
}

void QcomAicRas::on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) {
  kernel::ScopedMutex lock(mutex_);
  if (!open_ || channel != kChannelDown || cookie != kCookieReceive || code == CompletionCode::Invalid) return;
  RasReport report;
  receive_.invalidate();
  const bool delivered = code == CompletionCode::Eot || code == CompletionCode::Success;
  const bool valid = delivered && bytes <= kRasMessageBytes && decode_ras_report(ConstByteView(receive_.view()).first(bytes), &report);
  if (mhi_.post_receive(kChannelDown, QcomAicMhi::Buffer{receive_.bus(), kRasMessageBytes, kCookieReceive}) != MhiStatus::Ok) [[unlikely]]
    ++counters_.dropped;
  if (!valid) [[unlikely]] {
    ++counters_.dropped;
    return;
  }
  kept_[kept_next_] = report;
  kept_next_ = (kept_next_ + 1) % kRasKept;
  kept_count_ += kept_count_ < kRasKept;
  switch (report.error_type) {
    case RasErrorType::Correctable:
      saturating_add(counters_.ce);
      break;
    case RasErrorType::Uncorrectable:
      saturating_add(counters_.ue);
      ++counters_.soc_resets;
      mhi_.soc_reset();   // 13.2: an uncorrectable error resets the card
      break;
    case RasErrorType::UncorrectableNonFatal:
      saturating_add(counters_.ue_nonfatal);
      break;
  }
}

QcomAicRas::Counters QcomAicRas::counters() {
  kernel::ScopedMutex lock(mutex_);
  return counters_;
}

bool QcomAicRas::recent(uint32_t n, RasReport* out) {
  kernel::ScopedMutex lock(mutex_);
  if (n >= kept_count_) return false;
  *out = kept_[(kept_next_ + kRasKept - 1 - n) % kRasKept];
  return true;
}

}  // namespace hardware::qcom_aic
