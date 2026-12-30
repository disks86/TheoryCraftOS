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

// The device's PSP (AmdNavi2xFirmwareBlock.hpp): AmdNavi2xPsp, the load hooks of FirmwarePspSmu.md 7.2 and the bring-up block. This file
// includes the PSP's headers and nothing of the SMU's (integration request R2 of the status file).
//
// The hooks:
//   - memory training (8.11, 7.2 step 1): not offered. The training data area's VRAM offset is not in any document (AmdFwMemTraining.hpp
//     says the family unit reserves it), so the device never sets PspFirmwareRequest::memory_training and the hook answers NotSupported.
//   - the MP1 unload notice (7.2 step 10): asked only on MP0 11.0.2 / 11.0.4 in a reset with RAS; every GC 10.3 chip has MP0 11.0.7 or
//     later, 11.5 or 13.0, so it is never asked and refuses.
//   - the TAs of 8.9 the PSP starts (AmdNavi2xPsp: RAP and secure display always, HDCP and DTM with a display, RAS with RAS):
//       RAP             TA_CMD_RAP__INITIALIZE with method A, success is TA_RAP_STATUS__SUCCESS (1);
//       secure display  QUERY_TA, success is TA_SECUREDISPLAY_STATUS__SUCCESS and the answer 0xAB;
//       HDCP, DTM       nothing of their own (the display driver talks to them later): accepted;
//       RAS             its init flags go into the shared buffer before the load (AmdFwRasTa), which the loader's TA path cannot do; the
//                       device never asks for RAS (PspFirmwareRequest::ras), so it is refused here.
//     A refused TA is unloaded by the loader and reported in the load report; it does not fail the load.
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwTrustedApps.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPspBlock.hpp"

namespace hardware::amd_navi2x {
namespace {

[[nodiscard]] bool put32(ByteView b, uint64_t at, uint32_t value) {
  if (at > b.size() || b.size() - at < 4) [[unlikely]] return false;
  for (uint32_t i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}

uint32_t get32(ConstByteView b, uint64_t at) {
  if (at > b.size() || b.size() - at < 4) [[unlikely]] return 0;
  uint32_t v = 0;
  for (uint32_t i = 0; i < 4; ++i) v |= uint32_t{b[at + i]} << (8 * i);
  return v;
}

[[nodiscard]] bool clear(ByteView b, uint64_t bytes) {
  if (bytes > b.size()) [[unlikely]] return false;
  b.first(bytes).fill(0);
  return true;
}

class Hooks final : public amd_fw::IPspLoadHooks {
 public:
  Hooks(amd_fw::IAmdFwDevice& device, AmdNavi2xPsp*& psp) : device_(device), psp_(psp) {}

  amd_fw::PspStatus train_memory() override { return amd_fw::PspStatus::NotSupported; }
  bool prepare_mp1_for_unload() override { return false; }
  bool ta_started(amd_fw::TaImage ta, uint32_t session, const amd_fw::GpuBuffer& shared) override {
    bool ok = false;
    switch (ta) {
      case amd_fw::TaImage::Hdcp:
      case amd_fw::TaImage::Dtm: ok = true; break;
      case amd_fw::TaImage::Rap: ok = start_rap(session, shared.cpu); break;
      case amd_fw::TaImage::SecureDisplay: ok = start_secure_display(session, shared.cpu); break;
      default: ok = false; break;
    }
    if (ok) started_ |= amd_fw::ta_bit(ta);
    return ok;
  }
  uint32_t started() const { return started_; }
  void forget() { started_ = 0; }

 private:
  [[nodiscard]] bool invoke(uint32_t session, uint32_t command) {
    if (!psp_) [[unlikely]] return false;
    device_.hdp_flush();   // the PSP reads what the CPU wrote into the shared buffer
    const amd_fw::PspStatus status = psp_->psp().invoke_ta(session, command);
    device_.hdp_invalidate();
    return status == amd_fw::PspStatus::Ok;
  }
  [[nodiscard]] bool start_rap(uint32_t session, ByteView b) {
    using namespace amd_fw::rap_layout;
    const uint32_t command = static_cast<uint32_t>(amd_fw::RapTaCommand::Initialize);
    if (!clear(b, kBytes) || !put32(b, kCommand, command) || !put32(b, kMethod, kMethodA)) [[unlikely]] return false;
    if (!invoke(session, command)) [[unlikely]] return false;
    return get32(b, kStatus) == static_cast<uint32_t>(amd_fw::RapTaStatus::Success);
  }
  [[nodiscard]] bool start_secure_display(uint32_t session, ByteView b) {
    using namespace amd_fw::securedisplay_layout;
    const uint32_t command = static_cast<uint32_t>(amd_fw::SecureDisplayTaCommand::QueryTa);
    // The status starts as a generic failure, so a TA that does not answer is not read as success.
    if (!clear(b, kBytes) || !put32(b, kStatus, static_cast<uint32_t>(amd_fw::SecureDisplayTaStatus::GenericFailure)) ||
        !put32(b, kCommand, command)) [[unlikely]] {
      return false;
    }
    if (!invoke(session, command)) [[unlikely]] return false;
    return get32(b, kStatus) == static_cast<uint32_t>(amd_fw::SecureDisplayTaStatus::Success) && get32(b, kOutput) == kQueryAnswer;
  }

  amd_fw::IAmdFwDevice& device_;
  AmdNavi2xPsp*& psp_;
  uint32_t started_ = 0;
};

// The bring-up block, telling the sink the file versions after a software init that read them.
class Block final : public IAmdNavi2xPspBlock {
 public:
  Block(AmdNavi2xPsp& psp, const ChipInfo& chip, const PspFirmwareRequest& request, Hooks& hooks, IFirmwareVersionSink* sink)
      : inner_(psp, chip, request), hooks_(hooks), sink_(sink) {}

  amd_core::BlockGroup group() const override { return inner_.group(); }
  [[nodiscard]] bool sw_init() override {
    if (!inner_.sw_init()) [[unlikely]] return false;
    if (sink_) sink_->firmware_read(inner_.psp().file_versions());
    return true;
  }
  [[nodiscard]] bool hw_init() override {
    hooks_.forget();
    return inner_.hw_init();
  }
  [[nodiscard]] bool late_init() override { return inner_.late_init(); }
  void set_clock_gating(bool enable) override { inner_.set_clock_gating(enable); }
  void set_power_gating(bool enable) override { inner_.set_power_gating(enable); }
  [[nodiscard]] bool suspend() override { return inner_.suspend(); }
  [[nodiscard]] bool resume() override {
    if (!inner_.loaded()) hooks_.forget();
    return inner_.resume();
  }
  void hw_fini() override { inner_.hw_fini(); }
  void sw_fini() override { inner_.sw_fini(); }
  void set_s0ix(bool s0ix) override { inner_.set_s0ix(s0ix); }
  bool loaded() const override { return inner_.loaded(); }
  bool smu_image_loaded() const override { return inner_.smu_image_loaded(); }
  bool for_virtual_function() const override { return inner_.for_virtual_function(); }
  uint64_t vcn_tmr_address(uint32_t instance) const override { return inner_.vcn_tmr_address(instance); }
  [[nodiscard]] bool vcn_image(uint32_t* ucode_bytes, uint32_t* ucode_version) const override {
    return inner_.vcn_image(ucode_bytes, ucode_version);
  }
  [[nodiscard]] bool load_vcn_sram(uint32_t instance, uint64_t address, uint32_t bytes) override {
    return inner_.load_vcn_sram(instance, address, bytes);
  }
  ConstByteView dmcub_file() const override { return inner_.dmcub_file(); }
  uint32_t psp_version() const override { return inner_.psp_version(); }

  const AmdNavi2xPspBlock& inner() const { return inner_; }

 private:
  AmdNavi2xPspBlock inner_;
  Hooks& hooks_;
  IFirmwareVersionSink* sink_;
};

class Owner final : public IAmdNavi2xPspOwner {
 public:
  Owner(allocators::IAllocator& allocator, driver::IFirmwareSource& source, amd_fw::IAmdFwDevice& device, driver::ITimeSource& time,
        const ChipInfo& chip, const PspFirmwareRequest& request, IFirmwareVersionSink* sink)
      : hooks_(device, psp_pointer_),
        psp_(source, device, time, allocator, hooks_),
        block_(psp_, chip, request, hooks_, sink) {
    psp_pointer_ = &psp_;
  }

  IAmdNavi2xPspBlock& block() override { return block_; }
  IPspMode1Reset& mode1() override { return psp_; }
  const char* status_name() const override { return psp_fw_status_name(block_.inner().status()); }
  StringView missing_file() const override { return psp_.missing_name(); }
  const char* failed_step_name() const override { return amd_fw::psp_load_step_name(block_.inner().report().failed_step); }
  uint32_t started_tas() const override { return hooks_.started(); }

 private:
  AmdNavi2xPsp* psp_pointer_ = nullptr;   // the hooks reach the PSP through this (it is built after them)
  Hooks hooks_;
  AmdNavi2xPsp psp_;
  Block block_;
};

}  // namespace

UniquePointer<IAmdNavi2xPspOwner> make_navi2x_psp(allocators::IAllocator& allocator, driver::IFirmwareSource& source,
                                                  amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, const ChipInfo& chip,
                                                  const PspFirmwareRequest& request, IFirmwareVersionSink* sink) {
  return UniquePointer<IAmdNavi2xPspOwner>::make_as<Owner>(allocator, allocator, source, device, time, chip, request, sink);
}

}  // namespace hardware::amd_navi2x
