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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayAux.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using G = AmdDcnGroup;
using V = AmdDisplayVersion;

constexpr uint32_t kRxControl0Default = 0x103D1110;   // 12.14 Init step 1
constexpr uint32_t kTxControlDefault = 0x00021C7A;
constexpr uint64_t kResetDoneUs = 11;                 // AUX_RESET_DONE within 11 us
constexpr uint64_t kPollUs = 10;                      // the document gives no poll interval for SW_DONE: a decision (status file)
constexpr uint64_t kRetryWaitUs = 400;                // invalid replies (12.14); also used between defers (a decision)
constexpr uint64_t kDeferBudgetUs = 50'000;
constexpr uint64_t kWriteStatusWaitUs = 300;
constexpr uint32_t kMinDefers = 7, kI2cDefers = 7, kInvalidRetries = 2, kTimeoutRetries = 3, kWriteStatusPolls = 7;
constexpr uint32_t kHardAttemptLimit = 256;           // termination even if the clock stood still
constexpr uint32_t kArbOurs = 1;

// DCN 2.0, 3.0, 3.2 and 4.0.1 program the AUX PHY defaults (DCN 3.1.x/3.5.x leave it to the DMUB). The document does not place DCN 1.x,
// 2.1, 4.2 or 6.0; they are left alone (status file).
bool programs_phy_defaults(V v, G g) {
  return v == V::Dcn20 || v == V::Dcn201 || g == G::Dcn30 || g == G::Dcn32 || g == G::Dcn401;
}

}  // namespace

bool amd_display_aux_timeout_fields(uint32_t timeout_us, uint32_t* length, uint32_t* multiplier) {
  if (timeout_us == 0) [[unlikely]] return false;
  const uint32_t mul = timeout_us <= 1016 ? 0 : timeout_us <= 2032 ? 1 : timeout_us <= 4064 ? 2 : 3;
  const uint32_t unit = 8u << mul;
  const uint32_t len = timeout_us / unit;
  if (len > 127 || len == 0) [[unlikely]] return false;
  *length = len;
  *multiplier = mul;
  return true;
}

AmdDisplayStatus AmdDisplayAux::init(uint32_t aux, uint32_t hpd, uint32_t dig, const AmdDisplayAuxGolden* golden) {
  if (!registers_.has(R::AuxControl, aux)) [[unlikely]] return S::MissingRegister;
  if (golden != nullptr && version_ != V::Dcn20) [[unlikely]] return S::BadArgument;   // the golden table is DCN 2.0's
  const bool dcn = group_ != G::None;
  S status = S::Ok;
  if (programs_phy_defaults(version_, group_)) {
    const uint32_t rx0 = golden != nullptr ? golden->rx_control0 : kRxControl0Default;
    const uint32_t tx = golden != nullptr ? golden->tx_control : kTxControlDefault;
    if (!registers_.write(R::AuxDphyRxControl0, aux, rx0) || !registers_.write(R::AuxDphyTxControl, aux, tx)) [[unlikely]] return S::MissingRegister;
    if (golden != nullptr && !registers_.write(R::AuxDphyRxControl1, aux, golden->rx_control1)) [[unlikely]] return S::MissingRegister;
  }
  if (dcn && group_ != G::Dcn1) {
    if ((status = amd_update_field(registers_, Fd::TmdsCtlBits_TmdsCtl0, dig, 1)) != S::Ok) [[unlikely]] return status;
  }
  if (!amd_fits(registers_, Fd::AuxControl_AuxHpdSel, hpd)) [[unlikely]]
    return registers_.has_field(Fd::AuxControl_AuxHpdSel) ? S::BadArgument : S::MissingRegister;
  status = amd_update(registers_, R::AuxControl, aux, {{Fd::AuxControl_AuxHpdSel, hpd}, {Fd::AuxControl_AuxLsReadEn, 0}});
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::AuxDphyRxControl0_AuxRxReceiveWindow, aux, dcn ? 0 : 1);
}

AmdDisplayStatus AmdDisplayAux::set_timeout(uint32_t aux, uint32_t timeout_us) {
  uint32_t length = 0, multiplier = 0;
  if (!amd_display_aux_timeout_fields(timeout_us, &length, &multiplier)) [[unlikely]] return S::BadArgument;
  return amd_update(registers_, R::AuxDphyRxControl1, aux,
                    {{Fd::AuxDphyRxControl1_AuxRxTimeoutLen, length}, {Fd::AuxDphyRxControl1_AuxRxTimeoutLenMul, multiplier}});
}

uint64_t AmdDisplayAux::rx_timeout_us(uint32_t aux) {
  uint32_t length = 0, multiplier = 0;
  if (!registers_.read_field(Fd::AuxDphyRxControl1_AuxRxTimeoutLen, aux, &length) ||
      !registers_.read_field(Fd::AuxDphyRxControl1_AuxRxTimeoutLenMul, aux, &multiplier) || length == 0) [[unlikely]]
    return kAuxDefaultTimeoutUs;   // unprogrammed: the reference default
  return uint64_t(length) * (8u << (multiplier & 3));
}

AmdDisplayStatus AmdDisplayAux::acquire(uint32_t aux) {
  uint32_t enabled = 0;
  if (!registers_.read_field(Fd::AuxControl_AuxEn, aux, &enabled)) [[unlikely]] return S::MissingRegister;
  S status = S::Ok;
  if (enabled == 0) {
    if ((status = amd_update_field(registers_, Fd::AuxControl_AuxEn, aux, 1)) != S::Ok) [[unlikely]] return status;
    if (registers_.has_field(Fd::AuxControl_AuxReset)) {
      if ((status = amd_update_field(registers_, Fd::AuxControl_AuxReset, aux, 1)) != S::Ok) [[unlikely]] return status;
      if ((status = amd_poll(registers_, Fd::AuxControl_AuxResetDone, aux, 1, time_, kResetDoneUs, 1)) != S::Ok) [[unlikely]] return status;
      if ((status = amd_update_field(registers_, Fd::AuxControl_AuxReset, aux, 0)) != S::Ok) [[unlikely]] return status;
      if ((status = amd_poll(registers_, Fd::AuxControl_AuxResetDone, aux, 0, time_, kResetDoneUs, 1)) != S::Ok) [[unlikely]] return status;
    }
  }
  if ((status = amd_update_field(registers_, Fd::AuxArbControl_AuxSwUseAuxRegReq, aux, 1)) != S::Ok) [[unlikely]] return status;
  // The document gives no limit for the grant: one transaction's worth (6 x the RX timeout) is the decision.
  status = amd_poll(registers_, Fd::AuxArbControl_AuxRegRwCntlStatus, aux, kArbOurs, time_, 6 * rx_timeout_us(aux), kPollUs);
  if (status != S::Ok) [[unlikely]] {
    (void)amd_update_field(registers_, Fd::AuxArbControl_AuxSwUseAuxRegReq, aux, 0);   // withdraw the request
    return status;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayAux::release(uint32_t aux) {
  return amd_update(registers_, R::AuxArbControl, aux,
                    {{Fd::AuxArbControl_AuxSwDoneUsingAuxReg, 1}, {Fd::AuxArbControl_AuxSwUseAuxRegReq, 0}});
}

AmdDisplayStatus AmdDisplayAux::transact(uint32_t aux, const AmdAuxTransaction& request, ByteView read, AmdAuxResult* result) {
  *result = AmdAuxResult{};
  const bool is_read = request.read_length != 0;
  const uint32_t length = is_read ? request.read_length : uint32_t(request.write.size());
  if (request.command > 0xF || request.address > 0xFFFFF || length > kAuxMaxPayload || (is_read && request.write.size() != 0)) [[unlikely]]
    return S::BadArgument;
  if (!registers_.has(R::AuxSwData, aux) || !registers_.has_field(Fd::AuxSwStatus_AuxSwDone)) [[unlikely]] return S::MissingRegister;
  const uint64_t timeout = 6 * rx_timeout_us(aux);
  S status = S::Ok;

  // Step 1: acknowledge PHY calibration errors (single registers, where present).
  if (registers_.has_field(Fd::AuxpImpcal_AuxpCaloutErrorAk)) {
    if ((status = amd_update_field(registers_, Fd::AuxpImpcal_AuxpCaloutErrorAk, 0, 1)) != S::Ok) [[unlikely]] return status;
    if ((status = amd_update_field(registers_, Fd::AuxpImpcal_AuxpCaloutErrorAk, 0, 0)) != S::Ok) [[unlikely]] return status;
  }
  if (registers_.has_field(Fd::AuxnImpcal_AuxnCaloutErrorAk)) {
    if ((status = amd_update_field(registers_, Fd::AuxnImpcal_AuxnCaloutErrorAk, 0, 1)) != S::Ok) [[unlikely]] return status;
    if ((status = amd_update_field(registers_, Fd::AuxnImpcal_AuxnCaloutErrorAk, 0, 0)) != S::Ok) [[unlikely]] return status;
  }
  // Step 2.
  if ((status = amd_update_field(registers_, Fd::AuxInterruptControl_AuxSwDoneAck, aux, 1)) != S::Ok) [[unlikely]] return status;
  status = amd_poll(registers_, Fd::AuxSwStatus_AuxSwDone, aux, 0, time_, timeout, kPollUs);
  if (status == S::Timeout) [[unlikely]] {
    result->outcome = AmdAuxOutcome::Timeout;
    return S::Ok;
  }
  if (status != S::Ok) [[unlikely]] return status;
  // Step 3.
  const uint32_t header = length > 0 ? 4 : 3;
  const uint32_t wr_bytes = header + (is_read ? 0 : length);
  status = amd_update(registers_, R::AuxSwControl, aux, {{Fd::AuxSwControl_AuxSwGo, 0}, {Fd::AuxSwControl_AuxSwStartDelay, 0}, {Fd::AuxSwControl_AuxSwWrBytes, wr_bytes}});
  if (status != S::Ok) [[unlikely]] return status;
  // Step 4: the header and the data, the first byte with the index set and auto-increment off, the rest auto-incremented.
  const driver::RegisterField data_field = registers_.field(Fd::AuxSwData_AuxSwData);
  const uint32_t first = registers_.field(Fd::AuxSwData_AuxSwAutoincrementDisable).place(1) |
                         data_field.place(uint32_t(request.command) << 4 | ((request.address >> 16) & 0xF));
  if (!registers_.write(R::AuxSwData, aux, first)) [[unlikely]] return S::MissingRegister;
  uint8_t bytes[3 + kAuxMaxPayload] = {uint8_t(request.address >> 8), uint8_t(request.address)};
  uint32_t count = 2;
  if (length > 0) bytes[count++] = uint8_t(length - 1);
  if (!is_read) {
    for (const uint8_t b : request.write) bytes[count++] = b;
  }
  for (uint32_t i = 0; i < count; ++i) {
    if (!registers_.write(R::AuxSwData, aux, data_field.place(bytes[i]))) [[unlikely]] return S::MissingRegister;
  }
  // Step 5.
  if ((status = amd_update_field(registers_, Fd::AuxSwControl_AuxSwGo, aux, 1)) != S::Ok) [[unlikely]] return status;
  // Step 6.
  status = amd_poll(registers_, Fd::AuxSwStatus_AuxSwDone, aux, 1, time_, timeout, kPollUs);
  if (status != S::Ok) [[unlikely]] {
    if (status == S::Timeout) result->outcome = AmdAuxOutcome::Timeout;
    return status == S::Timeout ? S::Ok : status;
  }
  uint32_t raw = 0;
  if (!registers_.read(R::AuxSwStatus, aux, &raw)) [[unlikely]] return S::MissingRegister;
  const auto bit = [&](Fd f) { return registers_.field(f).bits != 0 && registers_.field(f).take(raw) != 0; };
  if (bit(Fd::AuxSwStatus_AuxSwHpdDiscon)) {
    result->outcome = AmdAuxOutcome::Disconnected;
    return S::Ok;
  }
  if (bit(Fd::AuxSwStatus_AuxSwRxTimeoutState) || bit(Fd::AuxSwStatus_AuxSwRxTimeout)) {
    result->outcome = AmdAuxOutcome::Timeout;
    return S::Ok;
  }
  const uint32_t reply_bytes = registers_.field(Fd::AuxSwStatus_AuxSwReplyByteCount).take(raw);
  if (bit(Fd::AuxSwStatus_AuxSwRxInvalidStop) || bit(Fd::AuxSwStatus_AuxSwRxRecvNoDet) || bit(Fd::AuxSwStatus_AuxSwRxRecvInvalidH) ||
      bit(Fd::AuxSwStatus_AuxSwRxRecvInvalidL) || reply_bytes == 0 || reply_bytes > 1 + kAuxMaxPayload) {
    result->outcome = AmdAuxOutcome::Invalid;
    return S::Ok;
  }
  // Step 7.
  const uint32_t readback = registers_.field(Fd::AuxSwData_AuxSwAutoincrementDisable).place(1) | registers_.field(Fd::AuxSwData_AuxSwDataRw).place(1);
  if (!registers_.write(R::AuxSwData, aux, readback)) [[unlikely]] return S::MissingRegister;
  uint8_t reply[1 + kAuxMaxPayload] = {};
  for (uint32_t i = 0; i < reply_bytes; ++i) {
    uint32_t value = 0;
    if (!registers_.read(R::AuxSwData, aux, &value)) [[unlikely]] return S::MissingRegister;
    reply[i] = uint8_t(data_field.take(value));
  }
  result->reply = reply[0] >> 4;
  result->data_bytes = reply_bytes - 1;
  // More data than asked for is not a reply to this request (an I2C write's ACK may carry one progress byte).
  const uint32_t room = is_read ? request.read_length : 1;
  if (result->data_bytes > room || (is_read && result->data_bytes > read.size())) {
    result->outcome = AmdAuxOutcome::Invalid;
    return S::Ok;
  }
  for (uint32_t i = 0; i < result->data_bytes && i < read.size(); ++i) read[i] = reply[1 + i];
  result->outcome = AmdAuxOutcome::Reply;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayAux::with_retries(uint32_t aux, const AmdAuxTransaction& request, ByteView read, AmdAuxResult* result) {
  uint32_t defers = 0, i2c_defers = 0, invalids = 0, timeouts = 0;
  uint64_t first_defer = 0;
  for (uint32_t attempt = 0; attempt < kHardAttemptLimit; ++attempt) {
    const S status = transact(aux, request, read, result);
    if (status != S::Ok) [[unlikely]] return status;
    switch (result->outcome) {
      case AmdAuxOutcome::Disconnected:
        return S::Failed;
      case AmdAuxOutcome::Timeout:
        if (++timeouts > kTimeoutRetries) return S::Timeout;
        continue;
      case AmdAuxOutcome::Invalid:
        if (++invalids > kInvalidRetries) return S::Failed;
        time_.delay_us(kRetryWaitUs);
        continue;
      case AmdAuxOutcome::Reply:
        break;
    }
    switch (result->reply) {
      case kAuxReplyAck:
        return S::Ok;
      case kAuxReplyDefer:
        if (defers++ == 0) first_defer = time_.now_us();
        if (defers >= kMinDefers && time_.now_us() - first_defer >= kDeferBudgetUs) return S::Timeout;
        time_.delay_us(kRetryWaitUs);
        continue;
      case kAuxReplyI2cDefer:
        if (++i2c_defers > kI2cDefers) return S::Timeout;
        time_.delay_us(kRetryWaitUs);
        continue;
      case kAuxReplyNack:
      case kAuxReplyI2cNack:
        return S::Failed;
      default:
        if (++invalids > kInvalidRetries) return S::Failed;   // an unknown reply code
        time_.delay_us(kRetryWaitUs);
        continue;
    }
  }
  return S::Timeout;
}

AmdDisplayStatus AmdDisplayAux::native_read(uint32_t aux, uint32_t address, ByteView out) {
  if (address > 0xFFFFF || out.size() > 0x100000 - address) [[unlikely]] return S::BadArgument;
  uint64_t done = 0;
  uint32_t empty_replies = 0;
  while (done < out.size()) {
    const uint32_t chunk = uint32_t(out.size() - done < kAuxMaxPayload ? out.size() - done : kAuxMaxPayload);
    AmdAuxTransaction request;
    request.command = kAuxNativeRead;
    request.address = uint32_t(address + done);
    request.read_length = chunk;
    AmdAuxResult result;
    const S status = with_retries(aux, request, out.subview(done, chunk), &result);
    if (status != S::Ok) [[unlikely]] return status;
    // An ACK may carry fewer bytes than asked for: carry on from there. An ACK with none is an invalid reply.
    if (result.data_bytes == 0) [[unlikely]] {
      if (++empty_replies > kInvalidRetries) return S::Failed;
      continue;
    }
    done += result.data_bytes;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayAux::native_write(uint32_t aux, uint32_t address, ConstByteView data) {
  if (address > 0xFFFFF || data.size() > 0x100000 - address) [[unlikely]] return S::BadArgument;
  uint64_t done = 0;
  while (done < data.size()) {
    const uint32_t chunk = uint32_t(data.size() - done < kAuxMaxPayload ? data.size() - done : kAuxMaxPayload);
    AmdAuxTransaction request;
    request.command = kAuxNativeWrite;
    request.address = uint32_t(address + done);
    request.write = data.subview(done, chunk);
    AmdAuxResult result;
    const S status = with_retries(aux, request, ByteView(), &result);
    if (status != S::Ok) [[unlikely]] return status;
    done += chunk;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayAux::i2c_chunk(uint32_t aux, uint8_t address, bool read, ByteView data) {
  AmdAuxTransaction request;
  request.command = uint8_t((read ? kAuxI2cRead : kAuxI2cWrite) | kAuxI2cMot);
  request.address = address;
  uint64_t done = 0;
  uint32_t empty_replies = 0;
  do {
    const uint32_t chunk = uint32_t(data.size() - done < kAuxMaxPayload ? data.size() - done : kAuxMaxPayload);
    AmdAuxResult result;
    uint8_t progress[1] = {};
    if (read) {
      request.read_length = chunk;   // 0: an address-only read
      request.write = ConstByteView();
      const S status = with_retries(aux, request, chunk ? data.subview(done, chunk) : ByteView(), &result);
      if (status != S::Ok) [[unlikely]] return status;
      if (chunk != 0 && result.data_bytes == 0) [[unlikely]] {
        if (++empty_replies > kInvalidRetries) return S::Failed;
        continue;
      }
      done += result.data_bytes;
    } else {
      request.read_length = 0;
      request.write = data.subview(done, chunk);
      S status = with_retries(aux, request, ByteView(progress, 1), &result);
      if (status != S::Ok) [[unlikely]] return status;
      // An I2C ACK with a byte M took only M bytes: poll with write-status requests every 300 us until all are taken.
      uint32_t taken = result.data_bytes == 1 ? progress[0] : chunk;
      for (uint32_t poll = 0; taken < chunk; ++poll) {
        if (poll >= kWriteStatusPolls) [[unlikely]] return S::Timeout;
        time_.delay_us(kWriteStatusWaitUs);
        AmdAuxTransaction status_request;
        status_request.command = uint8_t(kAuxI2cWriteStatus | kAuxI2cMot);
        status_request.address = address;
        if ((status = with_retries(aux, status_request, ByteView(progress, 1), &result)) != S::Ok) [[unlikely]] return status;
        taken = result.data_bytes == 1 ? progress[0] : chunk;
        if (taken > chunk) [[unlikely]] return S::Failed;
      }
      done += chunk;
    }
  } while (done < data.size());
  return S::Ok;
}

AmdDisplayStatus AmdDisplayAux::i2c_transfer(uint32_t aux, ArrayView<II2cBus::Message> messages) {
  if (messages.size() == 0) [[unlikely]] return S::BadArgument;
  for (const II2cBus::Message& m : messages) {
    if (m.address > 0x7F) [[unlikely]] return S::BadArgument;
  }
  S status = S::Ok;
  for (const II2cBus::Message& m : messages) {
    if ((status = i2c_chunk(aux, m.address, m.read, m.data)) != S::Ok) [[unlikely]] break;
  }
  // The stop: a zero-length transaction without MOT to the last address, whatever happened.
  const II2cBus::Message& last = messages[messages.size() - 1];
  AmdAuxTransaction stop;
  stop.command = last.read ? kAuxI2cRead : kAuxI2cWrite;
  stop.address = last.address;
  AmdAuxResult result;
  const S stopped = with_retries(aux, stop, ByteView(), &result);
  return status != S::Ok ? status : stopped;
}

bool AmdDisplayAuxChannel::dpcd_read(uint32_t address, ByteView out) {
  kernel::ScopedMutex guard(mutex_);
  if (engine_.acquire(aux_) != AmdDisplayStatus::Ok) [[unlikely]] return false;
  const bool ok = engine_.native_read(aux_, address, out) == AmdDisplayStatus::Ok;
  return engine_.release(aux_) == AmdDisplayStatus::Ok && ok;
}

bool AmdDisplayAuxChannel::dpcd_write(uint32_t address, ConstByteView data) {
  kernel::ScopedMutex guard(mutex_);
  if (engine_.acquire(aux_) != AmdDisplayStatus::Ok) [[unlikely]] return false;
  const bool ok = engine_.native_write(aux_, address, data) == AmdDisplayStatus::Ok;
  return engine_.release(aux_) == AmdDisplayStatus::Ok && ok;
}

bool AmdDisplayAuxChannel::transfer(ArrayView<Message> messages) {
  kernel::ScopedMutex guard(mutex_);
  if (engine_.acquire(aux_) != AmdDisplayStatus::Ok) [[unlikely]] return false;
  const bool ok = engine_.i2c_transfer(aux_, messages) == AmdDisplayStatus::Ok;
  return engine_.release(aux_) == AmdDisplayStatus::Ok && ok;
}

}  // namespace hardware::amd_display
