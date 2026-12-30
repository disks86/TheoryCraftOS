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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9PspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9FwDevice.hpp"

namespace hardware::amd_gfx9 {
namespace {

constexpr UcodeId kSdmaIds[8] = {UcodeId::Sdma0, UcodeId::Sdma1, UcodeId::Sdma2, UcodeId::Sdma3,
                                 UcodeId::Sdma4, UcodeId::Sdma5, UcodeId::Sdma6, UcodeId::Sdma7};

// 8.1: the discrete parts whose SMU image the driver gives the PSP (the APUs keep theirs in the platform firmware; Aldebaran has none
// in 8.1's list).
constexpr bool loads_smc(Chip chip) {
  return chip == Chip::kVega10 || chip == Chip::kVega12 || chip == Chip::kVega20 || chip == Chip::kArcturus;
}
// 8.1: the chips with a `_cap` file.
constexpr bool has_cap(Chip chip) { return chip == Chip::kVega10 || chip == Chip::kAldebaran; }
// 8.1: Vega 10/12/20 have one SDMA file per engine.
constexpr bool sdma_file_per_engine(Chip chip) { return chip == Chip::kVega10 || chip == Chip::kVega12 || chip == Chip::kVega20; }

// The payload of a file with the common header of FirmwarePspSmu.md 8.2 and header major `major` (0: any). False: does not parse.
bool common_payload(ConstByteView file, uint16_t major, ConstByteView* payload, uint32_t* version) {
  amd_core::CommonFirmwareHeader common;
  if (amd_core::parse_common_header(file, &common) != FirmwareImageError::kNone) [[unlikely]] return false;
  if (major != 0 && common.header_major != major) [[unlikely]] return false;
  const uint32_t offset = common.ucode_array_offset_bytes, size = common.ucode_size_bytes;
  if (size == 0 || offset < amd_core::kCommonHeaderBytes || offset > file.size() || size > file.size() - offset) [[unlikely]] return false;
  *payload = file.subview(offset, size);
  if (version) *version = common.ucode_version;
  return true;
}

struct Parse {
  Firmware* failed;
  PspPlanError fail(PspPlanError error, Firmware which) const {
    if (failed) *failed = which;
    return error;
  }
};

class PlanBuilder {
 public:
  explicit PlanBuilder(PspPlan* plan) : plan_(plan) {}
  // A new placement holding `bytes`; returns its index.
  uint8_t place(ConstByteView bytes) {
    if (plan_->placements >= kMaxPspImages) [[unlikely]] {
      overflow = true;
      return 0;
    }
    sizes_[plan_->placements] = bytes;
    return static_cast<uint8_t>(plan_->placements++);
  }
  void add(UcodeId id, ConstByteView bytes, uint8_t placement) {
    if (plan_->count >= kMaxPspImages) [[unlikely]] {
      overflow = true;
      return;
    }
    plan_->images[plan_->count++] = PspImage{id, bytes, placement};
  }
  void add(UcodeId id, ConstByteView bytes) {
    const uint8_t p = place(bytes);
    add(id, bytes, p);
  }
  // The 4 KiB layout of every placement, in the order they were made.
  [[nodiscard]] PspPlanError lay_out() {
    amd_fw::FirmwareBufferLayout layout;
    for (uint32_t i = 0; i < plan_->placements; ++i) {
      const uint64_t size = sizes_[i].size();
      if (size == 0 || size > 0xFFFFFFFFu) [[unlikely]] return PspPlanError::kLayout;
      if (layout.add(static_cast<uint32_t>(size), &plan_->placement[i]) != amd_fw::LayoutError::None) [[unlikely]] return PspPlanError::kLayout;
    }
    plan_->buffer_bytes = layout.total_bytes();
    return PspPlanError::kNone;
  }
  bool overflow = false;

 private:
  PspPlan* plan_;
  ConstByteView sizes_[kMaxPspImages];
};

// CE / PFP / ME: the payload without its jump table (the first payload - jt_size dwords).
bool cp_code(const GfxFirmware& f, ConstByteView* out) {
  const uint64_t words = f.words();
  if (f.jt_size >= words) [[unlikely]] return false;   // nothing but a jump table: no code
  *out = f.ucode.first((words - f.jt_size) * 4);
  return true;
}
// MEC: the code before the jump table, and the jump table (empty when jt_size is 0).
bool mec_parts(const GfxFirmware& f, ConstByteView* code, ConstByteView* jump_table) {
  if (f.jt_offset == 0) [[unlikely]] return false;   // no code before the table
  *code = f.ucode.first(uint64_t{f.jt_offset} * 4);
  *jump_table = f.jt_size == 0 ? ConstByteView() : f.ucode.subview(uint64_t{f.jt_offset} * 4, uint64_t{f.jt_size} * 4);
  return true;
}

}  // namespace

const char* psp_plan_error_name(PspPlanError error) {
  switch (error) {
    case PspPlanError::kNone: return "none";
    case PspPlanError::kMissingImage: return "missing image";
    case PspPlanError::kBadImage: return "bad image";
    case PspPlanError::kTooMany: return "too many images";
    case PspPlanError::kLayout: return "layout overflow";
    case PspPlanError::kBufferTooSmall: return "buffer too small";
    case PspPlanError::kNoPsp: return "no PSP variant";
  }
  return "unknown";
}

CpVersions Gfx9Firmware::versions() const {
  CpVersions v;
  v.me = me.version;
  v.me_feature = me.feature_version;
  v.pfp = pfp.version;
  v.pfp_feature = pfp.feature_version;
  v.mec = mec.version;
  v.mec_feature = mec.feature_version;
  v.rlc = rlc.version;
  v.rlc_feature = rlc.feature_version;
  v.rlc_v2_1 = rlc.v2_1();
  return v;
}

bool loads_vcn1(Chip chip) {
  const Video video = chip_info(chip).video;
  return video == Video::kVcn1_0 || video == Video::kVcn1_0_1;
}

bool loads_uvd7(Chip chip) {
  const Video video = chip_info(chip).video;
  return video == Video::kUvd7Vce4 || video == Video::kUvd7x2Vce4_1;
}

uint32_t uvd7_instances(Chip chip) {
  if (!loads_uvd7(chip)) return 0;
  return chip_info(chip).video == Video::kUvd7x2Vce4_1 ? 2u : 1u;
}

const PspImage* PspPlan::find(UcodeId id) const {
  for (uint32_t i = 0; i < count; ++i) {
    if (images[i].id == id) return &images[i];
  }
  return nullptr;
}

PspPlanError parse_firmware(Chip chip, const Gfx9FirmwareFiles& files, bool sriov, Gfx9Firmware* out, Firmware* failed) {
  const Parse p{failed};
  const ChipInfo& info = chip_info(chip);
  Gfx9Firmware f;
  if (info.graphics) {
    const ConstByteView* gfx_files[3] = {&files.pfp, &files.me, &files.ce};
    GfxFirmware* gfx[3] = {&f.pfp, &f.me, &f.ce};
    constexpr Firmware kNames[3] = {Firmware::kPfp, Firmware::kMe, Firmware::kCe};
    for (uint32_t k = 0; k < 3; ++k) {
      if (gfx_files[k]->empty()) [[unlikely]] return p.fail(PspPlanError::kMissingImage, kNames[k]);
      if (parse_gfx_firmware(*gfx_files[k], gfx[k]) != FirmwareImageError::kNone) [[unlikely]] return p.fail(PspPlanError::kBadImage, kNames[k]);
    }
    f.has_graphics = true;
  }
  if (files.mec.empty()) [[unlikely]] return p.fail(PspPlanError::kMissingImage, Firmware::kMec);
  if (parse_gfx_firmware(files.mec, &f.mec) != FirmwareImageError::kNone) [[unlikely]] return p.fail(PspPlanError::kBadImage, Firmware::kMec);
  if (has_mec2_image(chip) && !files.mec2.empty()) {
    if (parse_gfx_firmware(files.mec2, &f.mec2) != FirmwareImageError::kNone) [[unlikely]] return p.fail(PspPlanError::kBadImage, Firmware::kMec2);
    f.has_mec2 = true;
  }
  if (files.rlc.empty()) [[unlikely]] return p.fail(PspPlanError::kMissingImage, Firmware::kRlc);
  if (parse_rlc_firmware(files.rlc, &f.rlc) != FirmwareImageError::kNone) [[unlikely]] return p.fail(PspPlanError::kBadImage, Firmware::kRlc);

  f.sdma_files = sdma_file_per_engine(chip) ? 2 : 1;
  constexpr Firmware kSdmaNames[2] = {Firmware::kSdma0, Firmware::kSdma1};
  for (uint32_t k = 0; k < f.sdma_files; ++k) {
    if (files.sdma[k].empty()) [[unlikely]] return p.fail(PspPlanError::kMissingImage, kSdmaNames[k]);
    // SDMA v1.x (FirmwarePspSmu.md 8.3): the PSP takes the whole payload.
    if (!common_payload(files.sdma[k], 1, &f.sdma[k], &f.sdma_version[k])) [[unlikely]] return p.fail(PspPlanError::kBadImage, kSdmaNames[k]);
  }
  if (loads_smc(chip) && !sriov) {
    if (files.smc.empty()) [[unlikely]] return p.fail(PspPlanError::kMissingImage, Firmware::kSmc);
    if (!common_payload(files.smc, 0, &f.smc, nullptr)) [[unlikely]] return p.fail(PspPlanError::kBadImage, Firmware::kSmc);
  }
  if (has_cap(chip) && sriov && !files.cap.empty()) {
    if (!common_payload(files.cap, 0, &f.cap, nullptr)) [[unlikely]] return p.fail(PspPlanError::kBadImage, Firmware::kCap);
  }
  // VideoCodecs.md 8.2: the common header, the image the ucode_size_bytes at the array offset. A bad file is recorded, not fatal (D59).
  if (loads_vcn1(chip) && !files.vcn.empty() && !common_payload(files.vcn, 0, &f.vcn, &f.vcn_version)) [[unlikely]] {
    f.vcn = ConstByteView();
    f.vcn_version = 0;
    f.vcn_bad = true;
  }
  if (loads_uvd7(chip) && !files.uvd.empty() && !common_payload(files.uvd, 0, &f.uvd, &f.uvd_version)) [[unlikely]] {
    f.uvd = ConstByteView();
    f.uvd_version = 0;
    f.uvd_bad = true;
  }
  *out = f;
  return PspPlanError::kNone;
}

PspPlanError plan_psp_images(Chip chip, const Gfx9Firmware& fw, PspPlan* out) {
  *out = PspPlan();
  if (!psp_supported(chip)) [[unlikely]] return PspPlanError::kNoPsp;   // no PSP variant to send the plan to (G-PSP1200)
  PlanBuilder b(out);
  const ChipInfo& info = chip_info(chip);
  if (!fw.cap.empty()) b.add(UcodeId::Cap, fw.cap);
  // SDMA: one placement per file, one ID per engine.
  const uint32_t engines = info.ip.sdma_count < 8 ? info.ip.sdma_count : 8;
  if (fw.sdma_files == 0 || fw.sdma[0].empty() || (fw.sdma_files == 2 && fw.sdma[1].empty())) [[unlikely]] return PspPlanError::kMissingImage;
  if (fw.sdma_files == 2) {
    for (uint32_t e = 0; e < engines && e < 2; ++e) b.add(kSdmaIds[e], fw.sdma[e]);
  } else {
    const uint8_t shared = b.place(fw.sdma[0]);
    for (uint32_t e = 0; e < engines; ++e) b.add(kSdmaIds[e], fw.sdma[0], shared);
  }
  if (info.graphics) {
    if (!fw.has_graphics) [[unlikely]] return PspPlanError::kMissingImage;
    ConstByteView ce, pfp, me;
    if (!cp_code(fw.ce, &ce) || !cp_code(fw.pfp, &pfp) || !cp_code(fw.me, &me)) [[unlikely]] return PspPlanError::kBadImage;
    b.add(UcodeId::CpCe, ce);
    b.add(UcodeId::CpPfp, pfp);
    b.add(UcodeId::CpMe, me);
  }
  ConstByteView code, table;
  if (!mec_parts(fw.mec, &code, &table)) [[unlikely]] return PspPlanError::kBadImage;
  b.add(UcodeId::CpMec1, code);
  if (!table.empty()) b.add(UcodeId::CpMec1Jt, table);
  if (fw.has_mec2 && has_mec2_image(chip)) {
    if (!mec_parts(fw.mec2, &code, &table)) [[unlikely]] return PspPlanError::kBadImage;
    b.add(UcodeId::CpMec2, code);
    if (!table.empty()) b.add(UcodeId::CpMec2Jt, table);
  }
  const RlcFirmware& rlc = fw.rlc;
  if (rlc.ucode.empty()) [[unlikely]] return PspPlanError::kMissingImage;
  if (rlc.v2_1() && !rlc.restore_list_cntl.empty() && !rlc.restore_list_gpm.empty() && !rlc.restore_list_srm.empty()) {
    b.add(UcodeId::RlcRestoreListCntl, rlc.restore_list_cntl);
    b.add(UcodeId::RlcRestoreListGpmMem, rlc.restore_list_gpm);
    b.add(UcodeId::RlcRestoreListSrmMem, rlc.restore_list_srm);
  }
  b.add(UcodeId::RlcG, rlc.ucode);
  if (!fw.smc.empty()) b.add(UcodeId::Smc, fw.smc);
  if (!fw.vcn.empty() && loads_vcn1(chip)) b.add(UcodeId::Vcn, fw.vcn);
  if (!fw.uvd.empty() && loads_uvd7(chip)) {
    // One image for both instances of Vega 20 (8.1 names one `_uvd` file): UVD, then UVD1 from the same placement.
    const uint8_t uvd = b.place(fw.uvd);
    b.add(UcodeId::Uvd, fw.uvd, uvd);
    if (uvd7_instances(chip) == 2) b.add(UcodeId::Uvd1, fw.uvd, uvd);
  }
  if (b.overflow) [[unlikely]] return PspPlanError::kTooMany;
  return b.lay_out();
}

PspPlanError fill_psp_buffer(const PspPlan& plan, ByteView buffer, uint64_t gpu_address, ArrayView<amd_fw::PspUcode> out) {
  if (buffer.size() < plan.buffer_bytes || out.size() < plan.count) [[unlikely]] return PspPlanError::kBufferTooSmall;
  if (gpu_address > ~uint64_t{0} - plan.buffer_bytes) [[unlikely]] return PspPlanError::kLayout;
  buffer.first(plan.buffer_bytes).fill(0);
  for (uint32_t i = 0; i < plan.count; ++i) {
    const PspImage& image = plan.images[i];
    if (image.placement >= plan.placements) [[unlikely]] return PspPlanError::kLayout;
    const amd_fw::FirmwareBufferLayout::Placement& place = plan.placement[image.placement];
    ByteView slot;
    if (image.bytes.size() > place.bytes || !buffer.try_subview(place.offset, image.bytes.size(), &slot)) [[unlikely]] {
      return PspPlanError::kBufferTooSmall;
    }
    if (!slot.copy_from(image.bytes)) [[unlikely]] return PspPlanError::kBufferTooSmall;
    out[i].id = image.id;
    out[i].gpu_address = gpu_address + place.offset;
    out[i].size = static_cast<uint32_t>(image.bytes.size());
  }
  return PspPlanError::kNone;
}

amd_fw::IpVersion psp_version(Chip chip) { return fw_version(chip_info(chip).ip.mp0); }

bool psp_supported(Chip chip) {
  amd_fw::PspTraits traits;
  return amd_fw::psp_traits(psp_version(chip), &traits);
}

amd_fw::PspLoadOptions psp_load_options(Chip chip, const PspLoadContext& context) {
  const ChipInfo& info = chip_info(chip);
  amd_fw::PspLoadOptions options;
  options.apu = info.apu;
  options.in_reset = context.in_reset;
  options.resume = context.resume;
  options.runtime_pm_baco = context.runtime_pm_baco;
  options.ras_enabled = context.ras_enabled && info.ras;
  options.display_hardware = info.display != Display::kNone;
  options.xgmi_hive = context.xgmi_hive && info.xgmi;
  options.memory_training = false;
  options.sriov_autoload_id = UcodeId::RlcG;
  if (context.sriov) options.skip.set(UcodeId::Smc);   // the SMU belongs to the host (D39)
  uint8_t tas = amd_fw::ta_bit(amd_fw::TaImage::Rap);
  if (options.ras_enabled) tas |= amd_fw::ta_bit(amd_fw::TaImage::Ras);
  if (options.display_hardware) {
    tas |= amd_fw::ta_bit(amd_fw::TaImage::Hdcp) | amd_fw::ta_bit(amd_fw::TaImage::Dtm) | amd_fw::ta_bit(amd_fw::TaImage::SecureDisplay);
  }
  options.tas = tas;
  return options;
}

}  // namespace hardware::amd_gfx9
