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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPspLoad.hpp"

namespace hardware::amd_navi1x {

using amd_fw::PspStatus;
using amd_fw::TaImage;
using amd_fw::UcodeId;

namespace {
constexpr uint64_t kFirmwareAlignment = 4096;   // 8.6.1: each image starts 4 KiB aligned, so the buffer does too
}  // namespace

amd_fw::PspLoadOptions psp_load_options(const ChipInfo& chip, const PspLoadContext& context) {
  amd_fw::PspLoadOptions options;
  options.apu = false;
  options.in_reset = context.in_reset;
  options.resume = context.resume;
  options.runtime_pm_baco = context.runtime_pm_baco;
  options.ras_enabled = false;
  options.display_hardware = chip.display.pipes != 0;
  options.xgmi_hive = false;
  options.memory_training = false;
  // The SR-IOV autoload ID of Navi 12 is not in the documents: the default (RLC_G, which a VF's list never holds) sends no AUTOLOAD_RLC, and
  // load() reports that as kIncomplete instead of guessing an image.
  options.sriov_autoload_id = UcodeId::RlcG;
  options.tas = options.display_hardware ? static_cast<uint8_t>(amd_fw::ta_bit(TaImage::Hdcp) | amd_fw::ta_bit(TaImage::Dtm)) : uint8_t{0};
  return options;
}

const char* psp_load_status_name(PspLoadStatus status) {
  switch (status) {
    case PspLoadStatus::kOk: return "ok";
    case PspLoadStatus::kNotPspPath: return "firmware not read for the PSP";
    case PspLoadStatus::kNoImages: return "firmware set incomplete";
    case PspLoadStatus::kLayout: return "firmware buffer layout";
    case PspLoadStatus::kNoMemory: return "no memory for the firmware buffer";
    case PspLoadStatus::kLoadFailed: return "PSP load failed";
    case PspLoadStatus::kIncomplete: return "PSP did not load every image";
  }
  return "unknown";
}

AmdNavi1xPspLoad::~AmdNavi1xPspLoad() { device_.release(buffer_); }

UniquePointer<IAmdNavi1xPspFirmware> create_psp_firmware(allocators::IAllocator& allocator, amd_fw::IAmdFwDevice& device, amd_fw::AmdFwPsp& psp,
                                                         amd_fw::IpVersion mp0) {
  return UniquePointer<IAmdNavi1xPspFirmware>(UniquePointer<AmdNavi1xPspLoad>::make(allocator, device, psp, mp0));
}

PspStatus AmdNavi1xPspLoad::train_memory() {
  // Never asked: psp_load_options() leaves memory_training off because Navi1x.md does not place the training data area.
  return PspStatus::NotSupported;
}

bool AmdNavi1xPspLoad::prepare_mp1_for_unload() {
  // Asked only on MP0 11.0.2 / 11.0.4 (7.2 step 10); no Navi 1x chip has either, so there is no SMU of that kind to tell.
  return false;
}

bool AmdNavi1xPspLoad::ta_started(TaImage ta, uint32_t, const amd_fw::GpuBuffer&) {
  // 8.9: HDCP and DTM have no initialisation of their own; the display driver talks to them later. No other TA is asked for.
  return ta == TaImage::Hdcp || ta == TaImage::Dtm;
}

PspLoadStatus AmdNavi1xPspLoad::place(const AmdNavi1xFirmware& firmware, bool virtual_function) {
  count_ = psp_images(firmware, virtual_function, ArrayView<PspImage>(images_, kMaxPspImages));
  if (count_ == 0) [[unlikely]] return PspLoadStatus::kNoImages;
  const ArrayView<const PspImage> images(images_, count_);
  uint32_t total = 0;
  if (!layout_psp_images(images, ArrayView<uint32_t>(offsets_, kMaxPspImages), &total)) [[unlikely]] return PspLoadStatus::kLayout;

  if (buffer_.valid() && buffer_.cpu.size() < total) device_.release(buffer_);   // a larger set than the first one
  if (!buffer_.valid()) {
    // 8.6.1: GTT on bare metal, VRAM under SR-IOV.
    const amd_fw::Placement where = virtual_function ? amd_fw::Placement::Vram : amd_fw::Placement::Gtt;
    if (!device_.allocate(total, kFirmwareAlignment, where, &buffer_)) [[unlikely]] return PspLoadStatus::kNoMemory;
  }
  if (buffer_.cpu.size() < total) [[unlikely]] return PspLoadStatus::kLayout;
  buffer_.cpu.fill(0);   // page tails and the padding of the RLC lists read as zero, also after an earlier, larger set
  if (!fill_psp_buffer(images, ArrayView<const uint32_t>(offsets_, count_), buffer_.cpu)) [[unlikely]] return PspLoadStatus::kLayout;

  for (uint32_t i = 0; i < count_; ++i) {
    const uint64_t offset = offsets_[i];
    if (buffer_.gpu_address > UINT64_MAX - offset) [[unlikely]] return PspLoadStatus::kLayout;
    const uint32_t bytes = images_[i].load_bytes;
    ucodes_[i] = amd_fw::PspUcode{images_[i].id, buffer_.gpu_address + offset, bytes};
  }
  device_.hdp_flush();   // the PSP reads what the CPU wrote
  return PspLoadStatus::kOk;
}

PspLoadStatus AmdNavi1xPspLoad::load(const ChipInfo& chip, const AmdNavi1xFirmware& firmware, const PspLoadContext& context) {
  report_ = amd_fw::PspLoadReport();
  psp_status_ = PspStatus::Ok;
  if (firmware.path() != LoadPath::kPsp) [[unlikely]] return PspLoadStatus::kNotPspPath;
  const PspLoadStatus placed = place(firmware, context.virtual_function);
  if (placed != PspLoadStatus::kOk) [[unlikely]] return placed;

  amd_fw::PspLoadInputs inputs;
  inputs.sos = firmware.present(Image::kSos) ? &firmware.sos() : nullptr;
  inputs.ta = firmware.present(Image::kTa) ? &firmware.ta() : nullptr;
  inputs.asd = firmware.present(Image::kAsd) ? firmware.asd() : ConstByteView();
  inputs.ucodes = ArrayView<const amd_fw::PspUcode>(ucodes_, count_);
  const amd_fw::PspLoadOptions options = psp_load_options(chip, context);
  psp_status_ = loader_.load(mp0_, context.virtual_function, inputs, options, &report_);
  if (psp_status_ != PspStatus::Ok) [[unlikely]] return PspLoadStatus::kLoadFailed;

  // What the RLC bring-up of 7.6 relies on: on bare metal RLC_G and (with an SMC image) the SMU went in, and where the variant autoloads
  // the RLC was told to start copying.
  if (!context.virtual_function) {
    if (!report_.loaded.has(UcodeId::RlcG)) [[unlikely]] return PspLoadStatus::kIncomplete;
    const bool smc_expected = firmware.present(Image::kSmc) && !context.runtime_pm_baco;
    if (smc_expected && !report_.smu_loaded && !report_.loaded.has(UcodeId::Smc)) [[unlikely]] return PspLoadStatus::kIncomplete;
  }
  if (psp_.traits().rlc_autoload && !report_.autoload_started) [[unlikely]] return PspLoadStatus::kIncomplete;
  return PspLoadStatus::kOk;
}

}  // namespace hardware::amd_navi1x
