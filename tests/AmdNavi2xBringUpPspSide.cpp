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

// The PSP half of AmdNavi2xBringUpTest (FakeAmdNavi2xPspSide.hpp).
#include <stdlib.h>
#include <string.h>
#include "FakeAmdFwGpu.hpp"
#include "FakeAmdFwPsp.hpp"
#include "FakeAmdNavi2xPspFiles.hpp"
#include "FakeAmdNavi2xPspSide.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPspBlock.hpp"

namespace navi2xpspside {

namespace {

using namespace hardware::amd_navi2x;
namespace fw = hardware::amd_fw;

class HeapAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t rounded = (size + alignment - 1) / alignment * alignment;
    return aligned_alloc(alignment, rounded ? rounded : alignment);
  }
  void deallocate(void* p) override { free(p); }
};

hardware::driver::MemoryFirmwareSource navi21_source(navi2xpsp::Files& files, Fault fault) {
  navi2xpsp::discrete_files(files, "sienna_cichlid");
  if (fault == Fault::kMissingSos) files.remove("sienna_cichlid_sos.bin");
  return files.source();
}

PspFirmwareRequest request_for(bool virtual_function) {
  PspFirmwareRequest r = navi2xpsp::navi21_request();
  r.virtual_function = virtual_function;
  return r;
}

class Side final : public PspSide {
 public:
  Side(Fault fault, bool virtual_function)
      : source_(navi21_source(files_, fault)),
        psp_(source_, gpu_, time_, heap_, hooks_),
        block_(psp_, *chip_info(Chip::kNavi21), request_for(virtual_function)) {
    navi2xpsp::set_psp_segments(gpu_);
    fw::PspRegisters regs;
    if (!fw::resolve_psp_registers(gpu_, fw::ip(11, 0, 7), virtual_function, &regs)) abort();
    fake_ = std::make_unique<amd_fw_test::FakeAmdFwPsp>(gpu_, regs, virtual_function);
    fake_->image_bytes = 0x40;
    if (fault == Fault::kRingRefused) fake_->ring_status = 1;
    fake_->respond = [this](const amd_fw_test::FakeAmdFwPsp::Command& c, uint8_t* r) {
      if (c.id == navi2xpsp::kLoadTa || c.id == navi2xpsp::kLoadAsd) {
        const uint32_t s = 0x100 + sessions_++;
        memcpy(r + 4, &s, 4);
      }
      if (on_command) on_command();
    };
  }

  IAmdNavi2xPspBlock& block() override { return block_; }
  size_t commands() const override { return fake_->commands.size(); }
  uint32_t commands_of(uint32_t id) const override {
    uint32_t n = 0;
    for (const auto& c : fake_->commands) n += c.id == id;
    return n;
  }
  int trainings() const override { return hooks_.trainings; }
  bool psp_ready() const override { return psp_.ready(); }
  bool buffer_valid() const override { return psp_.firmware_buffer().valid(); }
  bool loaded_pfp() const override { return block_.report().loaded.has(fw::UcodeId::CpPfp); }
  bool status_ok() const override { return block_.status() == PspFwStatus::kOk; }
  bool status_missing_file() const override { return block_.status() == PspFwStatus::kMissingFile; }
  bool status_psp_failed() const override { return block_.status() == PspFwStatus::kPspFailed; }
  bool failed_at_ring() const override { return block_.report().failed_step == fw::PspLoadStep::Ring; }
  bool report_clean() const override { return block_.report().failed_step == fw::PspLoadStep::None; }

 private:
  amd_fw_test::FakeAmdFwGpu gpu_;
  drivertest::FakeDriverTime time_;
  HeapAllocator heap_;
  navi2xpsp::Hooks hooks_;
  navi2xpsp::Files files_;
  hardware::driver::MemoryFirmwareSource source_;
  AmdNavi2xPsp psp_;
  AmdNavi2xPspBlock block_;
  std::unique_ptr<amd_fw_test::FakeAmdFwPsp> fake_;
  uint32_t sessions_ = 0;
};

}  // namespace

std::unique_ptr<PspSide> make_navi21_psp_side(Fault fault, bool virtual_function) {
  return std::make_unique<Side>(fault, virtual_function);
}

}  // namespace navi2xpspside
