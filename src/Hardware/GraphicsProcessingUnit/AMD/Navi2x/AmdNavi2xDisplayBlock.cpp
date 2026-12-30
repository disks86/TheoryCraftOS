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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDisplayBlock.hpp"

namespace hardware::amd_navi2x {

using S = amd_display::AmdDisplayStatus;

const char* display_block_step_name(DisplayBlockStep step) {
  switch (step) {
    case DisplayBlockStep::kNone: return "none";
    case DisplayBlockStep::kConfig: return "bad configuration";
    case DisplayBlockStep::kNoFirmware: return "no DMCUB file";
    case DisplayBlockStep::kFirmware: return "DMCUB file refused";
    case DisplayBlockStep::kOutOfMemory: return "out of memory";
    case DisplayBlockStep::kStart: return "start failed";
    case DisplayBlockStep::kSuspend: return "suspend while stopped";
    case DisplayBlockStep::kResume: return "resume failed";
  }
  return "?";
}

bool AmdNavi2xDisplayBlock::sw_init() {
  step_ = DisplayBlockStep::kNone;
  report_ = DisplayEngineReport{};
  status_ = S::Ok;
  if (dmub_.valid() || watermarks_.valid()) [[unlikely]] return fail(DisplayBlockStep::kConfig);   // a second software init
  if (config_.crystal_khz == 0 || config_.dentist_vco_khz == 0 || config_.vbios.size() > UINT32_MAX) [[unlikely]] {
    return fail(DisplayBlockStep::kConfig);
  }
  dmcub_file_ = platform_.dmcub_file();
  if (dmcub_file_.empty()) [[unlikely]] return fail(DisplayBlockStep::kNoFirmware);
  psp_version_ = platform_.psp_version();
  uint64_t bytes = 0;
  if (!dmub_buffer_bytes(dmcub_file_, static_cast<uint32_t>(config_.vbios.size()), &bytes) || bytes == 0) [[unlikely]] {
    dmcub_file_ = ConstByteView();
    return fail(DisplayBlockStep::kFirmware);
  }
  if (!memory_.allocate(bytes, kDmubBufferAlignment, amd_fw::Placement::Vram, &dmub_) || dmub_.cpu.size() < bytes) [[unlikely]] {
    sw_fini();
    return fail(DisplayBlockStep::kOutOfMemory);
  }
  if (!memory_.allocate(kWatermarkTableBytes, kWatermarkTableAlignment, amd_fw::Placement::Vram, &watermarks_) ||
      watermarks_.cpu.size() < kWatermarkTableBytes || watermarks_.gpu_address == 0) [[unlikely]] {
    sw_fini();
    return fail(DisplayBlockStep::kOutOfMemory);
  }
  return true;
}

DisplayEngineSetup AmdNavi2xDisplayBlock::setup() {
  DisplayEngineSetup s;
  s.crystal_khz = config_.crystal_khz;
  s.dentist_vco_khz = config_.dentist_vco_khz;
  s.links = &config_.links;
  s.dmcub_file = dmcub_file_;
  s.vbios = config_.vbios;
  s.dmub_memory = dmub_.cpu;
  s.dmub_gpu_address = dmub_.gpu_address;
  s.psp_version = psp_version_;
  s.watermark_table = watermarks_.cpu;
  s.watermark_gpu_address = watermarks_.gpu_address;
  s.seamless_boot = config_.seamless_boot;
  // The watermark table is written through BAR 0 and read by the PMFW (9.4: the HDP is flushed before the GPU side reads CPU writes).
  s.flush = &flush_;
  return s;
}

bool AmdNavi2xDisplayBlock::hw_init() {
  step_ = DisplayBlockStep::kNone;
  if (!dmub_.valid() || !watermarks_.valid()) [[unlikely]] return fail(DisplayBlockStep::kConfig);
  status_ = engine_.start(setup(), &report_);
  // The engine leaves every interrupt off, the pins disabled and the DMCUB in reset when it refuses.
  if (status_ != S::Ok) [[unlikely]] return fail(DisplayBlockStep::kStart);
  return true;
}

bool AmdNavi2xDisplayBlock::suspend() {
  step_ = DisplayBlockStep::kNone;
  status_ = engine_.suspend();
  if (status_ != S::Ok) [[unlikely]] return fail(DisplayBlockStep::kSuspend);
  return true;
}

bool AmdNavi2xDisplayBlock::resume() {
  step_ = DisplayBlockStep::kNone;
  status_ = engine_.resume(&report_);
  if (status_ != S::Ok) [[unlikely]] return fail(DisplayBlockStep::kResume);
  return true;
}

void AmdNavi2xDisplayBlock::sw_fini() {
  if (watermarks_.valid()) memory_.release(watermarks_);
  if (dmub_.valid()) memory_.release(dmub_);
  watermarks_ = amd_fw::GpuBuffer();
  dmub_ = amd_fw::GpuBuffer();
  dmcub_file_ = ConstByteView();
  psp_version_ = 0;
}

}  // namespace hardware::amd_navi2x
