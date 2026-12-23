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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xReset.hpp"

namespace hardware::amd_navi2x {

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kBootloaderReady = 0x80000000u;

Navi2xResetStatus from_mode1(amd_core::Mode1Status status) {
  switch (status) {
    case amd_core::Mode1Status::kOk: return Navi2xResetStatus::kOk;
    case amd_core::Mode1Status::kSaveFailed: return Navi2xResetStatus::kSaveFailed;
    case amd_core::Mode1Status::kResetFailed: return Navi2xResetStatus::kResetFailed;
    case amd_core::Mode1Status::kRestoreFailed: return Navi2xResetStatus::kRestoreFailed;
    case amd_core::Mode1Status::kBootloaderTimeout: return Navi2xResetStatus::kBootloaderTimeout;
    case amd_core::Mode1Status::kMemsizeTimeout: return Navi2xResetStatus::kMemsizeTimeout;
  }
  return Navi2xResetStatus::kResetFailed;
}

// AmdgpuCore's mode-1 sequence reaches the platform and the SMU through this.
class Mode1Bridge final : public amd_core::IMode1Platform {
 public:
  explicit Mode1Bridge(AmdNavi2xReset& reset, const ResetContext& ctx) : reset_(reset), ctx_(ctx) {}
  void set_engine_hung_flag(bool hung) override { ctx_.platform->set_engine_hung_flag(hung); }
  bool save_pci_config() override { return ctx_.platform->save_pci_config(); }
  bool restore_pci_config() override { return ctx_.platform->restore_pci_config(); }
  void set_bus_master(bool enabled) override { ctx_.platform->set_bus_master(enabled); }
  // The SMU's Mode1Reset; the PSP's mode-1 command only when the SMU does not offer the message (a refusal is not retried elsewhere).
  bool send_mode1() override {
    if (ctx_.smu) {
      const amd_fw::SmuStatus status = ctx_.smu->mode1_reset();
      if (status == amd_fw::SmuStatus::Ok) return true;
      if (status != amd_fw::SmuStatus::NotSupported) [[unlikely]] return false;
    }
    if (!ctx_.psp) [[unlikely]] return false;
    return ctx_.psp->psp_mode1_reset();
  }
  bool wait_psp_bootloader() override { return reset_.wait_psp_bootloader(); }

 private:
  AmdNavi2xReset& reset_;
  const ResetContext& ctx_;
};
}  // namespace

const char* reset_method_name(Navi2xResetMethod method) {
  switch (method) {
    case Navi2xResetMethod::kMode1: return "mode 1";
    case Navi2xResetMethod::kMode2: return "mode 2";
    case Navi2xResetMethod::kBaco: return "BACO";
    case Navi2xResetMethod::kPci: return "PCI";
  }
  return "unknown";
}

const char* reset_status_name(Navi2xResetStatus status) {
  switch (status) {
    case Navi2xResetStatus::kOk: return "ok";
    case Navi2xResetStatus::kNotSupported: return "not supported";
    case Navi2xResetStatus::kHaltFailed: return "GFXHUB halt failed";
    case Navi2xResetStatus::kSaveFailed: return "PCI configuration save failed";
    case Navi2xResetStatus::kResetFailed: return "SMU refused the reset";
    case Navi2xResetStatus::kRestoreFailed: return "PCI configuration restore failed";
    case Navi2xResetStatus::kBootloaderTimeout: return "PSP bootloader did not return";
    case Navi2xResetStatus::kMemsizeTimeout: return "chip did not return";
    case Navi2xResetStatus::kHubRestoreFailed: return "GFXHUB restore failed";
  }
  return "unknown";
}

Navi2xResetMethod choose_reset_method(ResetMethod table, ResetOption option, bool baco_usable) {
  switch (option) {
    case ResetOption::kMode1: return Navi2xResetMethod::kMode1;
    case ResetOption::kMode2: return Navi2xResetMethod::kMode2;
    case ResetOption::kBaco: return Navi2xResetMethod::kBaco;
    case ResetOption::kPci: return Navi2xResetMethod::kPci;
    case ResetOption::kAuto: break;
  }
  switch (table) {
    case ResetMethod::kMode1: return Navi2xResetMethod::kMode1;
    case ResetMethod::kMode2: return Navi2xResetMethod::kMode2;
    case ResetMethod::kBacoOrMode1: break;
  }
  return baco_usable ? Navi2xResetMethod::kBaco : Navi2xResetMethod::kMode1;
}

bool reset_loses_vram(Navi2xResetMethod method) { return method != Navi2xResetMethod::kMode2; }

bool reset_needed_before_init(amd_core::AmdCoreMmio& mmio, uint32_t mp0_segment0, bool apu) {
  amd_core::ResetOnInitInputs in;
  in.soc = amd_core::SocClass::kNv;
  in.apu = apu;
  in.psp_sign_of_life = mmio.read(mp0_segment0 + kMp0C2pmsg81Offset);
  return in.psp_sign_of_life != kAllOnes && amd_core::need_reset_on_init(in);
}

bool AmdNavi2xReset::wait_psp_bootloader() {
  amd_fw::PspTraits traits;
  amd_fw::PspRegisterMap map;
  const amd_fw::IpVersion mp0 = fw_version(ctx_.mp0);
  if (!ctx_.fw_device || !amd_fw::psp_traits(mp0, &traits) || !amd_fw::psp_registers(mp0, false, &map) ||
      !map.has(amd_fw::PspReg::C2p35)) [[unlikely]] {
    return false;
  }
  uint64_t offset = 0;
  if (!amd_fw::register_offset(*ctx_.fw_device, map.name(amd_fw::PspReg::C2p35), &offset)) [[unlikely]] return false;
  const uint32_t retries = traits.ready_retries ? traits.ready_retries : 1;
  for (uint32_t retry = 0; retry < retries; ++retry) {
    if (ctx_.mmio->wait(static_cast<uint32_t>(offset / 4), traits.ready_mask, kBootloaderReady, kPspBootloaderPollsPerRetry)) return true;
  }
  return false;
}

bool AmdNavi2xReset::wait_chip_back() {
  for (uint32_t i = 0; i < kChipBackPolls; ++i) {
    if (ctx_.mmio->read(ctx_.memsize_word) != kAllOnes) return true;
    ctx_.mmio->time().delay_us(1);
  }
  return false;
}

Navi2xResetStatus AmdNavi2xReset::mode1() {
  if ((!ctx_.smu && !ctx_.psp) || !ctx_.platform || !ctx_.mmio) [[unlikely]] return Navi2xResetStatus::kNotSupported;
  Mode1Bridge bridge(*this, ctx_);
  return from_mode1(amd_core::mode1_reset(*ctx_.mmio, bridge, ctx_.memsize_word, kChipBackPolls));
}

Navi2xResetStatus AmdNavi2xReset::mode2(bool* smu_refused) {
  *smu_refused = false;
  if (!ctx_.smu || !ctx_.platform || !ctx_.mmio) [[unlikely]] return Navi2xResetStatus::kNotSupported;
  IResetPlatform& p = *ctx_.platform;
  p.set_engine_hung_flag(true);   // 1.
  p.set_bus_master(false);        // 2.
  if (!p.save_pci_config()) [[unlikely]] {   // 3.
    p.set_bus_master(true);
    return Navi2xResetStatus::kSaveFailed;
  }
  *smu_refused = ctx_.smu->mode2_reset() != amd_fw::SmuStatus::Ok;   // 4. reported, the sequence goes on
  if (!p.restore_pci_config()) [[unlikely]] return Navi2xResetStatus::kRestoreFailed;   // 5.
  if (!wait_chip_back()) [[unlikely]] return Navi2xResetStatus::kMemsizeTimeout;       // 6.
  p.set_engine_hung_flag(false);                                                          // 7.
  return *smu_refused ? Navi2xResetStatus::kResetFailed : Navi2xResetStatus::kOk;
}

Navi2xResetStatus AmdNavi2xReset::baco() {
  if (!ctx_.smu) [[unlikely]] return Navi2xResetStatus::kNotSupported;
  const bool doorbell_off = ctx_.ras_active && ctx_.nbio;
  if (doorbell_off) ctx_.nbio->set_doorbell_interrupt(false);
  const amd_fw::SmuStatus status = ctx_.smu->power().baco_reset(ctx_.ras_active);
  if (doorbell_off) ctx_.nbio->set_doorbell_interrupt(true);
  if (status == amd_fw::SmuStatus::NotSupported) [[unlikely]] return Navi2xResetStatus::kNotSupported;
  if (status != amd_fw::SmuStatus::Ok) [[unlikely]] return Navi2xResetStatus::kResetFailed;
  return Navi2xResetStatus::kOk;
}

Navi2xResetStatus AmdNavi2xReset::reset(Navi2xResetMethod method, ResetReport* report) {
  *report = ResetReport{};
  report->method = method;
  report->vram_lost = reset_loses_vram(method);
  // 15.1: the GFXHUB is halted before every reset; mode 2 loses its registers, so they are saved first.
  if (ctx_.gfxhub) {
    if (method == Navi2xResetMethod::kMode2) {
      if (ctx_.gfxhub->save(&saved_) != HubStatus::kOk) [[unlikely]] return Navi2xResetStatus::kHaltFailed;
      report->hub_saved = true;
    }
    if (ctx_.gfxhub->halt() != HubStatus::kOk) [[unlikely]] return Navi2xResetStatus::kHaltFailed;
  }
  Navi2xResetStatus status = Navi2xResetStatus::kNotSupported;
  switch (method) {
    case Navi2xResetMethod::kMode1: status = mode1(); break;
    case Navi2xResetMethod::kMode2: status = mode2(&report->smu_refused); break;
    case Navi2xResetMethod::kBaco: status = baco(); break;
    case Navi2xResetMethod::kPci:
      status = ctx_.platform && ctx_.platform->pci_function_reset() ? Navi2xResetStatus::kOk : Navi2xResetStatus::kNotSupported;
      break;
  }
  // The GFXHUB registers go back once the chip answers again (a refused mode-2 message still ran the sequence).
  const bool chip_back = status == Navi2xResetStatus::kOk || (method == Navi2xResetMethod::kMode2 && status == Navi2xResetStatus::kResetFailed);
  if (report->hub_saved && chip_back) {
    if (ctx_.gfxhub->restore(saved_, ctx_.fb_start, ctx_.fb_end) != HubStatus::kOk) [[unlikely]] return Navi2xResetStatus::kHubRestoreFailed;
  }
  return status;
}

}  // namespace hardware::amd_navi2x
