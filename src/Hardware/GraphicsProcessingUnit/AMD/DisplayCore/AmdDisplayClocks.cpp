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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClocks.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using V = AmdDisplayVersion;

constexpr uint32_t kDidMin = 0x08;
constexpr uint32_t kDidMax = 0x7F;
constexpr uint32_t kDidSlowest = 0x7F;
constexpr uint64_t kDispclkPollUs = 50, kDispclkTimeoutUs = 50 * 2000;
constexpr uint64_t kDppclkPollUs = 5, kDppclkTimeoutUs = 5 * 100;
constexpr uint32_t kS0i3Marker = 0x00120464;
constexpr uint32_t kPgStatusOff = 2;
constexpr uint64_t kSmuPollUs = 10, kSmuTimeoutUs = 10 * 200000;

bool is_dcn2x(V v) { return v == V::Dcn20 || v == V::Dcn201 || v == V::Dcn21; }
bool is_dcn35_family(V v) { return v == V::Dcn35 || v == V::Dcn351 || v == V::Dcn36; }

}  // namespace

uint32_t amd_display_dentist_quarters(uint32_t did) {
  if (did < kDidMin || did > kDidMax) [[unlikely]] return 0;
  if (did < 0x40) return did;
  if (did < 0x60) return 64 + 2 * (did - 0x40);
  if (did < 0x7E) return 128 + 4 * (did - 0x60);
  return 248 + 264 * (did - 0x7E);
}

uint32_t amd_display_dentist_clock_khz(uint32_t vco_khz, uint32_t did) {
  const uint32_t quarters = amd_display_dentist_quarters(did);
  if (quarters == 0) [[unlikely]] return 0;
  return uint32_t(uint64_t(vco_khz) * 4 / quarters);
}

uint32_t amd_display_dentist_did(uint32_t vco_khz, uint32_t target_khz) {
  if (target_khz == 0) return kDidMax;
  const uint64_t limit = uint64_t(vco_khz) * 4 / target_khz;   // the largest divider (in quarters) that still meets the target
  uint32_t best = kDidMin;
  for (uint32_t did = kDidMin; did <= kDidMax; ++did) {
    best = amd_display_dentist_quarters(did) <= limit ? did : best;   // quarters grow with the DID
  }
  return best;
}

int32_t amd_display_pg_domain(AmdDisplayVersion version, PgBlock block, uint32_t instance) {
  const V v = version;
  if (v == V::Dcn10 || v == V::Dcn101) {
    if (instance > 3) return -1;
    if (block == PgBlock::Hubp) return int32_t(2 * instance);
    if (block == PgBlock::Dpp) return int32_t(2 * instance + 1);
    return -1;
  }
  if (is_dcn2x(v) || v == V::Dcn30 || v == V::Dcn301 || v == V::Dcn302 || v == V::Dcn303) {
    if (instance > 5) return -1;
    if (block == PgBlock::Hubp) return int32_t(2 * instance);
    if (block == PgBlock::Dpp) return int32_t(2 * instance + 1);
    if (block == PgBlock::Dsc) return int32_t(16 + instance);
    return -1;
  }
  if (is_dcn35_family(v)) {
    switch (block) {
      case PgBlock::Hubp: case PgBlock::Dpp: return instance <= 3 ? int32_t(instance) : -1;
      case PgBlock::Dsc: return instance <= 3 ? int32_t(16 + instance) : -1;
      case PgBlock::IoClocks: return 22;
      case PgBlock::Planes: return 24;
      case PgBlock::Hpo: return 25;
    }
  }
  return -1;
}

ClockStatus AmdDisplayClocks::write_dispclk_did(uint32_t did) {
  if (!registers_.update_field(Fd::DentistDispclkCntl_DentistDispclkWdivider, 0, did)) [[unlikely]] return ClockStatus::MissingRegister;
  if (!registers_.poll_field(Fd::DentistDispclkCntl_DentistDispclkChgDone, 0, 1, time_, kDispclkTimeoutUs, kDispclkPollUs)) [[unlikely]]
    return ClockStatus::Timeout;
  return ClockStatus::Ok;
}

bool AmdDisplayClocks::fifo_correction_possible(ArrayView<const AmdDisplayActiveStream> streams) const {
  if (streams.size() == 0) return true;
  if (!registers_.has_field(Fd::DigFifoStatus_DigFifoCalAverageLevel) || !registers_.has_field(Fd::DispclkFreqChangeCntl_DccgFifoErrdetOvrEn) ||
      !registers_.has_field(Fd::OtgPixelRateCntl_OtgNAddPixel) || !registers_.has_field(Fd::OtgPixelRateCntl_OtgNDropPixel)) [[unlikely]]
    return false;
  for (const AmdDisplayActiveStream& stream : streams) {
    if (!registers_.has(R::DigFifoStatus, stream.dig) || !registers_.has(R::OtgPixelRateCntl, stream.otg)) [[unlikely]] return false;
  }
  return registers_.has(R::DispclkFreqChangeCntl);
}

ClockStatus AmdDisplayClocks::fifo_correction(ArrayView<const AmdDisplayActiveStream> streams, bool add) {
  for (const AmdDisplayActiveStream& stream : streams) {
    uint32_t average = 0;
    if (!registers_.read_field(Fd::DigFifoStatus_DigFifoCalAverageLevel, stream.dig, &average)) [[unlikely]] return ClockStatus::MissingRegister;
    const int32_t level = int32_t(average / 4);
    const int32_t steps = add ? 12 - level : level - 4;
    if (!registers_.update_field(Fd::DispclkFreqChangeCntl_DccgFifoErrdetOvrEn, 0, 1)) [[unlikely]] return ClockStatus::MissingRegister;
    const Fd pixel = add ? Fd::OtgPixelRateCntl_OtgNAddPixel : Fd::OtgPixelRateCntl_OtgNDropPixel;
    const AmdDisplayRegisterMap::FieldValue clear[] = {{Fd::OtgPixelRateCntl_OtgNAddPixel, 0}, {Fd::OtgPixelRateCntl_OtgNDropPixel, 0}};
    for (int32_t i = 0; i < steps; ++i) {
      if (!registers_.update(R::OtgPixelRateCntl, stream.otg, clear, 2) || !registers_.update_field(pixel, stream.otg, 1)) [[unlikely]]
        return ClockStatus::MissingRegister;
    }
    if (!registers_.update_field(Fd::DispclkFreqChangeCntl_DccgFifoErrdetOvrEn, 0, 0)) [[unlikely]] return ClockStatus::MissingRegister;
  }
  return ClockStatus::Ok;
}

ClockStatus AmdDisplayClocks::read_dispclk_did(uint32_t* did) {
  if (!registers_.read_field(Fd::DentistDispclkCntl_DentistDispclkWdivider, 0, did)) [[unlikely]] return ClockStatus::MissingRegister;
  return ClockStatus::Ok;
}

ClockStatus AmdDisplayClocks::set_dispclk_did(uint32_t did, ArrayView<const AmdDisplayActiveStream> streams) {
  if (!is_dcn2x(version_)) [[unlikely]] return ClockStatus::NotSupported;   // later DCNs ask the SMU (AmdDisplaySmuMailbox)
  if (did < kDidMin || did > kDidMax) [[unlikely]] return ClockStatus::BadArgument;
  uint32_t current = 0;
  if (!registers_.read_field(Fd::DentistDispclkCntl_DentistDispclkWdivider, 0, &current)) [[unlikely]] return ClockStatus::MissingRegister;
  ClockStatus status = ClockStatus::Ok;
  if (current == kDidSlowest && did != kDidSlowest) {
    status = fifo_correction(streams, false);
  } else if (current != kDidSlowest && did == kDidSlowest) {
    status = write_dispclk_did(kDidSlowest - 1);
    if (status == ClockStatus::Ok) status = fifo_correction(streams, true);
  }
  if (status != ClockStatus::Ok) [[unlikely]] return status;
  return write_dispclk_did(did);
}

ClockStatus AmdDisplayClocks::set_dppclk_did(uint32_t did) {
  if (!is_dcn2x(version_)) [[unlikely]] return ClockStatus::NotSupported;
  if (did < kDidMin || did > kDidMax) [[unlikely]] return ClockStatus::BadArgument;
  if (!registers_.update_field(Fd::DentistDispclkCntl_DentistDppclkWdivider, 0, did)) [[unlikely]] return ClockStatus::MissingRegister;
  if (!registers_.poll_field(Fd::DentistDispclkCntl_DentistDppclkChgDone, 0, 1, time_, kDppclkTimeoutUs, kDppclkPollUs)) [[unlikely]]
    return ClockStatus::Timeout;
  return ClockStatus::Ok;
}

ClockStatus AmdDisplayClocks::set_dpp_dto(uint32_t pipe, uint32_t requested_khz, uint32_t reference_khz) {
  if (pipe > 5) [[unlikely]] return ClockStatus::BadArgument;
  // DPPCLK<n>_DTO_ENABLE of DPPCLK_DTO_CTRL: the generated fields are per pipe (Dppclk0DtoEnable .. Dppclk5DtoEnable).
  static constexpr Fd kEnable[] = {Fd::DppclkDtoCtrl_Dppclk0DtoEnable, Fd::DppclkDtoCtrl_Dppclk1DtoEnable, Fd::DppclkDtoCtrl_Dppclk2DtoEnable,
                                   Fd::DppclkDtoCtrl_Dppclk3DtoEnable, Fd::DppclkDtoCtrl_Dppclk4DtoEnable, Fd::DppclkDtoCtrl_Dppclk5DtoEnable};
  if (!registers_.has(R::DppclkDtoParam, pipe) || !registers_.has_field(kEnable[pipe])) [[unlikely]] return ClockStatus::MissingRegister;
  if (requested_khz == 0) return registers_.update_field(kEnable[pipe], 0, 0) ? ClockStatus::Ok : ClockStatus::MissingRegister;
  if (reference_khz == 0) [[unlikely]] return ClockStatus::BadArgument;
  const uint64_t phase_wanted = (uint64_t(requested_khz) * 255 + reference_khz - 1) / reference_khz;
  const uint32_t phase = phase_wanted > 0xFF ? 0xFF : uint32_t(phase_wanted);
  const AmdDisplayRegisterMap::FieldValue param[] = {{Fd::DppclkDtoParam_DppclkNDtoPhase, phase}, {Fd::DppclkDtoParam_DppclkNDtoModulo, 0xFF}};
  uint32_t value = 0;
  if (!registers_.compose(R::DppclkDtoParam, param, 2, &value) || !registers_.write(R::DppclkDtoParam, pipe, value)) [[unlikely]]
    return ClockStatus::MissingRegister;
  return registers_.update_field(kEnable[pipe], 0, 1) ? ClockStatus::Ok : ClockStatus::MissingRegister;
}

ClockStatus AmdDisplayClocks::init_timer_dividers(bool* skipped) {
  if (skipped != nullptr) *skipped = false;
  if (!is_dcn2x(version_)) [[unlikely]] return ClockStatus::NotSupported;
  uint32_t microsecond = 0x00120264, millisecond = 0x001186A0;   // 100 MHz reference
  if (version_ == V::Dcn21) {
    uint32_t current = 0;
    if (!registers_.read(R::MicrosecondTimeBaseDiv, 0, &current)) [[unlikely]] return ClockStatus::MissingRegister;
    if (current == kS0i3Marker) {
      if (skipped != nullptr) *skipped = true;
      return ClockStatus::Ok;   // the S0i3 marker must survive (section 16)
    }
    microsecond = 0x00120230;   // 48 MHz reference
    millisecond = 0x0010BB80;
  }
  if (!registers_.write(R::MicrosecondTimeBaseDiv, 0, microsecond) || !registers_.write(R::MillisecondTimeBaseDiv, 0, millisecond) ||
      !registers_.write(R::DispclkFreqChangeCntl, 0, 0x0E01003C)) [[unlikely]]
    return ClockStatus::MissingRegister;
  if (registers_.has(R::RefclkCntl) && !registers_.write(R::RefclkCntl, 0, 0)) [[unlikely]] return ClockStatus::MissingRegister;
  return ClockStatus::Ok;
}

ClockStatus AmdDisplayClocks::power_gate(uint32_t domain, bool off, uint32_t timeout_us) {
  // The field names are DOMAIN<n>_POWER_GATE in most companions and DOMAIN_POWER_GATE in some: take the one the version has.
  const Fd gate = registers_.has_field(Fd::DomainPgConfig_DomainNPowerGate) ? Fd::DomainPgConfig_DomainNPowerGate : Fd::DomainPgConfig_DomainPowerGate;
  const Fd forceon = registers_.has_field(Fd::DomainPgConfig_DomainNPowerForceon) ? Fd::DomainPgConfig_DomainNPowerForceon
                                                                                  : Fd::DomainPgConfig_DomainPowerForceon;
  const Fd status = registers_.has_field(Fd::DomainPgStatus_DomainNPgfsmPwrStatus) ? Fd::DomainPgStatus_DomainNPgfsmPwrStatus
                                                                                   : Fd::DomainPgStatus_DomainPgfsmPwrStatus;
  if (!registers_.has(R::DomainPgConfig, domain) || !registers_.has(R::DomainPgStatus, domain) || !registers_.has_field(gate)) [[unlikely]]
    return ClockStatus::MissingRegister;
  if (is_dcn35_family(version_) && registers_.has_field(forceon)) {
    uint32_t forced = 0;
    if (!registers_.read_field(forceon, domain, &forced)) [[unlikely]] return ClockStatus::MissingRegister;
    if (forced == 1) return ClockStatus::Ok;   // forced on: the domain is not gated
  }
  uint32_t request = 0;
  const bool has_request = registers_.read_field(Fd::DcIpRequestCntl_IpRequestEn, 0, &request);
  if (has_request && !registers_.update_field(Fd::DcIpRequestCntl_IpRequestEn, 0, 1)) [[unlikely]] return ClockStatus::MissingRegister;
  ClockStatus result = ClockStatus::Ok;
  if (!registers_.update_field(gate, domain, off ? 1 : 0)) [[unlikely]] {
    result = ClockStatus::MissingRegister;
  } else if (!registers_.poll_field(status, domain, off ? kPgStatusOff : 0, time_, timeout_us, 1)) [[unlikely]] {
    result = ClockStatus::Timeout;
  }
  if (has_request && !registers_.update_field(Fd::DcIpRequestCntl_IpRequestEn, 0, request)) [[unlikely]] return ClockStatus::MissingRegister;
  return result;
}

ClockStatus AmdDisplayClocks::power_gate_block(PgBlock block, uint32_t instance, bool off) {
  const int32_t domain = amd_display_pg_domain(version_, block, instance);
  if (domain < 0) [[unlikely]] return ClockStatus::NotSupported;
  const bool long_wait = is_dcn35_family(version_) && (block == PgBlock::Hubp || block == PgBlock::Dpp || block == PgBlock::Dsc);
  return power_gate(uint32_t(domain), off, long_wait ? 10000 : 1000);
}

uint64_t AmdDisplaySmuMailbox::message_offset() const {
  switch (kind_) {
    case SmuMailboxKind::Apu: return (0x16000ull + 0x283) * 4;
    case SmuMailboxKind::DiscreteGpu: return 0x1628Aull * 4;
    case SmuMailboxKind::Dalsmc: return 0x162A2ull * 4;
  }
  return 0;
}
uint64_t AmdDisplaySmuMailbox::argument_offset(uint32_t index) const {
  switch (kind_) {
    case SmuMailboxKind::Apu: return (0x16000ull + 0x293) * 4;
    case SmuMailboxKind::DiscreteGpu: return 0x16273ull * 4;
    case SmuMailboxKind::Dalsmc: return (0x162A4ull + (index & 3)) * 4;
  }
  return 0;
}
uint64_t AmdDisplaySmuMailbox::response_offset() const {
  switch (kind_) {
    case SmuMailboxKind::Apu: return (0x16000ull + 0x29B) * 4;
    case SmuMailboxKind::DiscreteGpu: return 0x16274ull * 4;
    case SmuMailboxKind::Dalsmc: return 0x162A3ull * 4;
  }
  return 0;
}

ClockStatus AmdDisplaySmuMailbox::send(uint32_t message, uint32_t argument, uint32_t* value) {
  const uint32_t arguments[4] = {argument, 0, 0, 0};
  return send4(message, arguments, value);
}

ClockStatus AmdDisplaySmuMailbox::send4(uint32_t message, const uint32_t (&arguments)[4], uint32_t* value) {
  const bool dalsmc = kind_ == SmuMailboxKind::Dalsmc;
  if (!dalsmc && (arguments[1] | arguments[2] | arguments[3]) != 0) [[unlikely]] return ClockStatus::BadArgument;
  if (message == 0) [[unlikely]] return ClockStatus::BadArgument;
  auto responded = [&](uint32_t* response) {
    return driver::IRegisterSpace::poll(time_, kSmuTimeoutUs, kSmuPollUs, [&] {
      *response = mmio_.read32(response_offset());
      return *response != 0;
    });
  };
  uint32_t response = 0;
  // The previous message never finished: the APU and dGPU paths give up, DALSMC sends anyway (Dcn60.md 5.1 step 6).
  if (!responded(&response) && !dalsmc) [[unlikely]] return ClockStatus::Busy;
  mmio_.write32(response_offset(), 0);
  const uint32_t count = dalsmc ? 4 : 1;
  for (uint32_t i = 0; i < count; ++i) mmio_.write32(argument_offset(i), arguments[i]);
  mmio_.write32(message_offset(), message);
  if (!responded(&response)) [[unlikely]] return ClockStatus::Timeout;
  switch (response) {
    case 1:
      if (value != nullptr) *value = mmio_.read32(argument_offset(0));
      return ClockStatus::Ok;
    case 0xFF:
      if (kind_ == SmuMailboxKind::Apu) mmio_.write32(response_offset(), 1);   // so the next message does not wait on it
      return ClockStatus::Failed;
    case 0xFE: return ClockStatus::UnknownCommand;
    case 0xFD: return ClockStatus::Rejected;
    case 0xFC: return ClockStatus::Busy;
    default: return ClockStatus::Failed;
  }
}

}  // namespace hardware::amd_display
