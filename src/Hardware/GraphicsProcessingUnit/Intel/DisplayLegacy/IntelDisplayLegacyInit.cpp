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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInit.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint16_t kSequencerIndex = 0x3C4;
constexpr uint16_t kSequencerData = 0x3C5;
constexpr uint16_t kMiscOutputRead = 0x3CC;
constexpr uint16_t kMiscOutputWrite = 0x3C2;
constexpr uint8_t kSequencerClockingMode = 0x01;
constexpr uint8_t kScreenOff = 1u << 5;
constexpr uint8_t kMiscMemoryEnable = 1u << 1;
constexpr uint8_t kMiscColorAddressing = 1u << 0;
constexpr uint64_t kVgaScreenOffUs = 300;

void set_bits(const DisplayIo& io, uint32_t address, uint32_t bits) {
  io.mmio().write32(address, io.mmio().read32(address) | bits);
}

void cpu_clock_gating(const DisplayIo& io) {
  const Platform p = io.platform();
  switch (p) {
    case Platform::I965GM:
      io.write(reg::kDspclkGateD, 0);
      break;
    case Platform::G45:
    case Platform::GM45: {
      uint32_t gate = reg::kVrhunitClockGateDisable | reg::kOvrunitClockGateDisable | reg::kOvcunitClockGateDisable;
      if (p == Platform::GM45) gate |= reg::kDssunitClockGateDisable;
      io.write(reg::kDspclkGateD, gate);
      disable_trickle_feed(io);
      break;
    }
    case Platform::Ironlake:
      io.write(reg::kIlkDspclkGateD, reg::kIlkVrhunitClockGateDisable | reg::kIlkDpfcrunitClockGateDisable | reg::kIlkDpfcunitClockGateDisable |
                                         reg::kIlkDpfdunitClockGateEnable | reg::kIlkDparbunitClockGateEnable);
      (void)io.modify(reg::kIlkDisplayChicken2, 0, reg::kIlkDparbGate | reg::kIlkVsdpfdFull | reg::kIlkElpin409Select);
      set_bits(io, kDispArbCtl, kDispFbcWmDis);
      if (io.chip().mobile) (void)io.modify(reg::kIlkDisplayChicken1, 0, reg::kIlkFbcqDis);
      disable_trickle_feed(io);
      break;
    case Platform::SandyBridge:
      io.write(reg::kIlkDspclkGateD, reg::kIlkVrhunitClockGateDisable);
      (void)io.modify(reg::kIlkDspclkGateD, 0, reg::kIlkDparbunitClockGateEnable | reg::kIlkDpfdunitClockGateEnable);
      (void)io.modify(reg::kIlkDisplayChicken2, 0, reg::kIlkElpin409Select | reg::kIlkDparbGate | reg::kIlkVsdpfdFull);
      (void)io.modify(reg::kIlkDisplayChicken1, 0, reg::kIlkFbcqDis | reg::kIlkPabstretchDis);
      disable_trickle_feed(io);
      break;
    case Platform::IvyBridge:
      io.write(reg::kIlkDspclkGateD, reg::kIlkVrhunitClockGateDisable);
      (void)io.modify(reg::kIlkDisplayChicken1, 0, reg::kIlkFbcqDis);
      disable_trickle_feed(io);
      break;
    case Platform::Haswell:
    case Platform::Broadwell: {
      set_bits(io, kChickenPipesl1, kHswFbcqDis);
      (void)io.modify(reg::kChickenPar11, 0, reg::kHswMaskVblToPipeInSrd);
      const uint32_t unmask = p == Platform::Haswell ? kHswUnmaskVblToRegsInSrd : kBdwUnmaskVblToRegsInSrd;
      for (uint32_t pipe = 0; pipe < io.map().pipes(); ++pipe) set_bits(io, kChickenPipesl1 + pipe * kChickenPipesl1Stride, unmask);
      if (p == Platform::Broadwell) (void)io.modify(reg::kChickenPar21, 0, reg::kKvmConfigChangeNotificationSelect);
      break;
    }
    default:
      break;   // nothing in section 7.2 (Gen2, Gen3, i965G); Valleyview/Cherryview: display well initialisation
  }
}

void pch_clock_gating(const DisplayIo& io, const ClockGatingInputs& inputs) {
  switch (io.chip().pch) {
    case Pch::IbexPeak:
      io.write(reg::kSouthDspclkGateD, reg::kPchDplsunitClockGateDisable);
      break;
    case Pch::CougarPoint:
      io.write(reg::kSouthDspclkGateD, reg::kPchDplsunitClockGateDisable | reg::kPchDplunitClockGateDisable | reg::kPchCpunitClockGateDisable);
      (void)io.modify(reg::kSouthChicken2, 0, reg::kDplsEdpPpsFixDis);
      for (uint32_t pipe = 0; pipe < io.map().pipes(); ++pipe) {
        const uint32_t clear = reg::kTransChicken2FdiPolarityReversed | reg::kTransChicken2DisableDeepColorCounter |
                               reg::kTransChicken2DisableDeepColorModeswitch;
        const uint32_t set = reg::kTransChicken2TimingOverride | (inputs.fdi_rx_polarity_reversed ? reg::kTransChicken2FdiPolarityReversed : 0u);
        (void)io.modify(reg::kTransChicken2, clear, set, pipe);
        io.write(reg::kTransChicken1, reg::kTransChicken1Dp0unitGcDisable, pipe);
      }
      break;
    case Pch::LynxPointH:
    case Pch::LynxPointLp:
      if (io.chip().pch == Pch::LynxPointLp) (void)io.modify(reg::kSouthDspclkGateD, 0, reg::kPchLpPartitionLevelDisable);
      (void)io.modify(reg::kTransChicken1, 0, reg::kTransChicken1Dp0unitGcDisable, 0);
      break;
    case Pch::None:
      break;
  }
}

}  // namespace

void disable_trickle_feed(const DisplayIo& io) {
  for (uint32_t pipe = 0; pipe < io.map().pipes(); ++pipe) {
    (void)io.modify(reg::kDspcntr, 0, reg::kDispTrickleFeedDisable, pipe);
    io.write(reg::kDspsurf, io.read(reg::kDspsurf, pipe), pipe);
    io.post(reg::kDspsurf, pipe);
  }
}

DisplayStatus apply_clock_gating(const DisplayIo& io, const ClockGatingInputs& inputs) {
  if (is_vlv_or_chv(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;   // display well initialisation does it
  cpu_clock_gating(io);
  pch_clock_gating(io, inputs);
  return DisplayStatus::Ok;
}

const reg::Reg& vga_control_register(Platform platform) {
  if (is_vlv_or_chv(platform)) return reg::kVlvVgacntrl;
  return is_gmch(platform) ? reg::kVgacntrl : reg::kCpuVgacntrl;
}

void rewrite_vga_disable(const DisplayIo& io) {
  const reg::Reg& control = vga_control_register(io.platform());
  io.write(control, reg::kVgaDispDisable);
  io.post(control);
}

DisplayStatus disable_vga_plane(const DisplayIo& io, IVgaPorts* ports, bool* screen_off_skipped) {
  if (screen_off_skipped) *screen_off_skipped = false;
  const reg::Reg& control = vga_control_register(io.platform());
  const bool already_off = (io.read(control) & reg::kVgaDispDisable) != 0;
  // 1. Already disabled with decoding off: only the final write. Otherwise steps 2 to 4 with VGA decoding routed to the device.
  const bool decoding = ports && ports->decoding_enabled();
  if (!already_off || decoding) {
    if (ports && ports->acquire()) {
      ports->out8(kSequencerIndex, kSequencerClockingMode);
      const uint8_t clocking = ports->in8(kSequencerData);
      ports->out8(kSequencerData, static_cast<uint8_t>(clocking | kScreenOff));
      const uint8_t misc = ports->in8(kMiscOutputRead);
      ports->out8(kMiscOutputWrite, static_cast<uint8_t>(misc & ~(kMiscMemoryEnable | kMiscColorAddressing)));
      ports->release();
      io.delay_us(kVgaScreenOffUs);
    } else if (screen_off_skipped) {
      *screen_off_skipped = true;
    }
  }
  // 5.
  rewrite_vga_disable(io);
  return DisplayStatus::Ok;
}

}  // namespace hardware::intel_display_legacy
