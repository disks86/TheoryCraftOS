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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"

namespace hardware::intel_uc {

namespace {
constexpr uint32_t kOriginGuc = 1u << 31;
constexpr uint32_t kResponseBits = 0x3u << 29;   // bits 30 and 29: type 6 (failure) or 7 (success)
}  // namespace

const char* uc_mmio_status_name(UcMmioStatus status) {
  switch (status) {
    case UcMmioStatus::Ok: return "ok";
    case UcMmioStatus::Failure: return "GuC answered failure";
    case UcMmioStatus::VfMigrated: return "VF migrated";
    case UcMmioStatus::Lost: return "no answer from the GuC";
    case UcMmioStatus::BusyTimeout: return "GuC busy for too long";
    case UcMmioStatus::RetryExhausted: return "GuC kept asking for a retry";
    case UcMmioStatus::ProtocolError: return "unexpected GuC answer";
    case UcMmioStatus::BadRequest: return "bad request";
  }
  return "unknown";
}

UcMmioTransport::UcMmioTransport(driver::IRegisterSpace& gt, driver::ITimeSource& time, const UcPlatform& platform)
    : gt_(gt), time_(time), gen9_(uc_is_gen9(platform)), media_(platform.media_gt) {
  if (gen9_) {
    doorbell_ = reg::kGucSendInterrupt;
    doorbell_value_ = reg::kGucSendInterrupt_Trigger.mask();
  } else {
    doorbell_ = media_ ? reg::kMedGucHostInterrupt : reg::kGucHostInterrupt;
    doorbell_value_ = 0;   // any write raises the interrupt; the drivers write 0
  }
}

uint32_t UcMmioTransport::data_register(uint32_t index) const {
  if (gen9_) return reg::kSoftScratch(index);
  return media_ ? reg::kMedVfSwFlag(index) : reg::kVfSwFlag(index);
}

void UcMmioTransport::write_request(ArrayView<const uint32_t> request) {
  for (uint32_t i = 0; i < request.size(); ++i) gt_.write32(data_register(i), request[i]);
  (void)gt_.read32(data_register(static_cast<uint32_t>(request.size()) - 1));   // posting read
  gt_.write32(doorbell_, doorbell_value_);
}

UcMmioStatus UcMmioTransport::send(ArrayView<const uint32_t> request, UcMmioReply* reply) {
  if (request.empty() || request.size() > kHxgMaxMmioDwords) [[unlikely]] return UcMmioStatus::BadRequest;
  if (hxg_origin(request[0]) != HxgOrigin::Host || hxg_type(request[0]) != HxgType::Request) [[unlikely]] return UcMmioStatus::BadRequest;
  kernel::ScopedMutex hold(mutex_);
  UcMmioReply result;
  uint32_t lost = 0, retries = 0;
  uint64_t retry_delay = kMmioRetryFirstUs;
  for (;;) {
    write_request(request);
    uint32_t header = 0;
    if (!gt_.poll32(data_register(0), kOriginGuc, kOriginGuc, time_, kMmioReplyTimeoutUs, kMmioReplyPollUs, &header)) [[unlikely]] {
      // Still the host's own message: the request was lost (the GuC went through a function-level reset). Resend after a pause.
      if (lost >= kMmioLostResends) {
        if (reply) *reply = result;
        return UcMmioStatus::Lost;
      }
      ++lost;
      ++result.resends;
      time_.delay_us(kMmioLostDelayUs);
      continue;
    }
    if (hxg_type(header) == HxgType::NoResponseBusy) {
      // The GuC is working on it: wait for the final response (origin GuC, type failure or success).
      const uint32_t want = kOriginGuc | kResponseBits;
      if (!gt_.poll32(data_register(0), want, want, time_, kMmioBusyTimeoutUs, kMmioBusyPollUs, &header)) [[unlikely]] {
        result.header = header;
        if (reply) *reply = result;
        return UcMmioStatus::BusyTimeout;
      }
    }
    result.header = header;
    result.response[0] = header;
    switch (hxg_type(header)) {
      case HxgType::NoResponseRetry:
        if (retries >= kMmioMaxRetries) [[unlikely]] {
          if (reply) *reply = result;
          return UcMmioStatus::RetryExhausted;
        }
        ++retries;
        ++result.resends;
        time_.delay_us(retry_delay);
        retry_delay = retry_delay * 2 > kMmioRetryCapUs ? kMmioRetryCapUs : retry_delay * 2;
        continue;
      case HxgType::ResponseFailure:
        result.error = hxg_failure_error(header);
        result.hint = hxg_failure_hint(header);
        if (reply) *reply = result;
        return result.error == kErrorVfMigrated ? UcMmioStatus::VfMigrated : UcMmioStatus::Failure;
      case HxgType::ResponseSuccess:
        result.data0 = hxg_success_data0(header);
        for (uint32_t i = 1; i < kHxgMaxMmioDwords; ++i) result.response[i] = gt_.read32(data_register(i));
        if (reply) *reply = result;
        return UcMmioStatus::Ok;
      default:
        if (reply) *reply = result;
        return UcMmioStatus::ProtocolError;
    }
  }
}

}  // namespace hardware::intel_uc
