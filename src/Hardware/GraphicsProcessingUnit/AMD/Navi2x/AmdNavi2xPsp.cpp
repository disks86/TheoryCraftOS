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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPsp.hpp"
#include <initializer_list>
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi2x {

using amd_fw::HeaderError;
using amd_fw::PspStatus;
using amd_fw::UcodeId;

namespace {

amd_fw::IpVersion fw_ip(IpVersion v) { return amd_fw::ip(v.major, v.minor, v.revision); }

PspFwStatus from_psp(PspStatus status) { return status == PspStatus::Ok ? PspFwStatus::kOk : PspFwStatus::kPspFailed; }

}  // namespace

const char* fw_file_label(FwFile file) {
  switch (file) {
    case FwFile::kSos: return "PSP sOS";
    case FwFile::kToc: return "PSP TOC";
    case FwFile::kTa: return "PSP TA";
    case FwFile::kAsd: return "PSP ASD";
    case FwFile::kCap: return "PSP CAP";
    case FwFile::kSmc: return "SMU";
    case FwFile::kPfp: return "PFP";
    case FwFile::kMe: return "ME";
    case FwFile::kCe: return "CE";
    case FwFile::kMec: return "MEC";
    case FwFile::kMec2: return "MEC2";
    case FwFile::kRlc: return "RLC";
    case FwFile::kSdma: return "SDMA";
    case FwFile::kVcn: return "VCN";
    case FwFile::kDmcub: return "DMCUB";
    case FwFile::kCount: break;
  }
  return "none";
}

const char* psp_fw_status_name(PspFwStatus status) {
  switch (status) {
    case PspFwStatus::kOk: return "ok";
    case PspFwStatus::kMissingFile: return "firmware file missing";
    case PspFwStatus::kBadFile: return "firmware file malformed";
    case PspFwStatus::kNoMemory: return "out of memory";
    case PspFwStatus::kPspFailed: return "PSP failed";
    case PspFwStatus::kNotReady: return "not initialised";
    case PspFwStatus::kBadArgument: return "bad request";
  }
  return "unknown";
}

amd_fw::UcodeMask vf_skipped_images(IpVersion mp0) {
  amd_fw::UcodeMask mask;
  if (mp0.major == 11 && mp0.minor == 0 && mp0.revision == 7) {
    for (UcodeId id : {UcodeId::RlcG, UcodeId::RlcRestoreListCntl, UcodeId::RlcRestoreListGpmMem, UcodeId::RlcRestoreListSrmMem, UcodeId::Smc}) {
      mask.set(id);
    }
  }
  return mask;
}

UcodeId vf_autoload_image(IpVersion mp0) {
  return mp0.major == 11 && mp0.minor == 0 && mp0.revision == 7 ? UcodeId::CpMec2 : UcodeId::RlcG;
}

AmdNavi2xPsp::AmdNavi2xPsp(driver::IFirmwareSource& source, amd_fw::IAmdFwDevice& device, driver::ITimeSource& time,
                           allocators::IAllocator& allocator, amd_fw::IPspLoadHooks& hooks)
    : source_(source),
      device_(device),
      psp_(device, time),
      loader_(device, psp_, hooks),
      allocator_(allocator) {}

AmdNavi2xPsp::~AmdNavi2xPsp() { device_.release(buffer_); }

void AmdNavi2xPsp::reset_state() {
  ready_ = false;
  device_.release(buffer_);
  free_files();
  for (FirmwareVersion& v : versions_) v = FirmwareVersion{};
  sos_ = amd_fw::PspContainer{};
  ta_ = amd_fw::TaContainer{};
  rlc_ = RlcImages{};
  staged_count_ = 0;
  ucode_count_ = 0;
  inputs_ = amd_fw::PspLoadInputs{};
  options_ = amd_fw::PspLoadOptions{};
  psp_status_ = PspStatus::Ok;
  header_error_ = HeaderError::None;
  failed_file_ = FwFile::kCount;
  missing_name_.clear();
}

ByteBuffer& AmdNavi2xPsp::file_buffer(FwFile f) {
  Optional<ByteBuffer>& slot = files_[static_cast<uint32_t>(f)];
  if (!slot) slot.emplace(allocator_);
  ByteBuffer& b = slot.value();
  b.clear();
  return b;
}

void AmdNavi2xPsp::free_files() {
  for (Optional<ByteBuffer>& f : files_) f.reset();
}

CpFirmwareVersions AmdNavi2xPsp::cp_versions() const {
  CpFirmwareVersions v;
  v.me = version(FwFile::kMe).version;
  v.pfp = version(FwFile::kPfp).version;
  v.mec = version(FwFile::kMec).version;
  v.me_feature = version(FwFile::kMe).feature;
  return v;
}

namespace {

// The word after the common header of a parsed file (the feature of a standalone PSP v1 file); 0 when the file ends there.
uint32_t word_after_header(ConstByteView file) {
  if (file.size() < amd_fw::kCommonHeaderBytes) [[unlikely]] return 0;
  ByteReader reader(file.subview(amd_fw::kCommonHeaderBytes));
  const uint32_t value = reader.le32();
  return reader.ok() ? value : 0;
}

}  // namespace

PspFileVersions AmdNavi2xPsp::file_versions() const {
  using amd_core::InfoFirmware;
  PspFileVersions out;
  out.cp = cp_versions();
  out.sdma_version = version(FwFile::kSdma).version;
  const auto from = [&](FwFile f, InfoFirmware which) {
    const FirmwareVersion v = version(f);
    if (v.present) out.set(which, v.version, v.feature);
  };
  // The graphics images: ucode_version and the v1 header's feature version. GC 10.3 loads one MEC image for both MECs.
  from(FwFile::kMe, InfoFirmware::kMe);
  from(FwFile::kPfp, InfoFirmware::kPfp);
  from(FwFile::kCe, InfoFirmware::kCe);
  from(FwFile::kMec, InfoFirmware::kMec1);
  from(FwFile::kMec, InfoFirmware::kMec2);
  from(FwFile::kSdma, InfoFirmware::kSdma);
  from(FwFile::kSmc, InfoFirmware::kSmc);
  from(FwFile::kVcn, InfoFirmware::kVcn);
  from(FwFile::kDmcub, InfoFirmware::kDmcub);   // feature 0 (dmcub_psp_image)
  if (version(FwFile::kRlc).present) {
    from(FwFile::kRlc, InfoFirmware::kRlc);
    // The v2.1 save/restore lists and the v2.3 RLCP / RLCV parts, where the file carries them.
    if (!rlc_.restore_cntl.empty()) out.set(InfoFirmware::kRlcSrlc, rlc_.restore_cntl_version, rlc_.restore_cntl_feature);
    if (!rlc_.restore_gpm.empty()) out.set(InfoFirmware::kRlcSrlg, rlc_.restore_gpm_version, rlc_.restore_gpm_feature);
    if (!rlc_.restore_srm.empty()) out.set(InfoFirmware::kRlcSrls, rlc_.restore_srm_version, rlc_.restore_srm_feature);
    if (!rlc_.rlcp.empty()) out.set(InfoFirmware::kRlcp, rlc_.rlcp_version, rlc_.rlcp_feature);
    if (!rlc_.rlcv.empty()) out.set(InfoFirmware::kRlcv, rlc_.rlcv_version, rlc_.rlcv_feature);
  }
  // sOS: a v1 container gives the header version and the word after the header (the container's feature version); a v2 container
  // the sOS descriptor's version as both.
  if (version(FwFile::kSos).present) {
    const amd_fw::FirmwareImage& sos = sos_.image(amd_fw::PspImage::Sos);
    if (sos_.header.header_major == 1) {
      out.set(InfoFirmware::kSos, sos_.header.ucode_version, sos_.feature_version);
    } else {
      out.set(InfoFirmware::kSos, sos.version, sos.version);
    }
  }
  // The standalone v1 files: the header version and the word after the header.
  const auto standalone = [&](FwFile f, InfoFirmware which) {
    if (version(f).present) out.set(which, version(f).version, word_after_header(file(f)));
  };
  standalone(FwFile::kToc, InfoFirmware::kToc);
  standalone(FwFile::kCap, InfoFirmware::kCap);
  // The TA descriptors: their version as both. ASD comes from its own file where there is one (APUs), else from the TA container.
  if (version(FwFile::kTa).present) {
    struct Ta {
      amd_fw::TaImage image;
      InfoFirmware which;
    };
    static constexpr Ta kTas[] = {{amd_fw::TaImage::Asd, InfoFirmware::kAsd},       {amd_fw::TaImage::Xgmi, InfoFirmware::kTaXgmi},
                                  {amd_fw::TaImage::Ras, InfoFirmware::kTaRas},       {amd_fw::TaImage::Hdcp, InfoFirmware::kTaHdcp},
                                  {amd_fw::TaImage::Dtm, InfoFirmware::kTaDtm},       {amd_fw::TaImage::Rap, InfoFirmware::kTaRap},
                                  {amd_fw::TaImage::SecureDisplay, InfoFirmware::kTaSecureDisplay}};
    for (const Ta& ta : kTas) {
      const amd_fw::FirmwareImage& image = ta_.image(ta.image);
      if (image.present()) out.set(ta.which, image.version, image.version);
    }
  }
  standalone(FwFile::kAsd, InfoFirmware::kAsd);
  return out;
}

PspFwStatus AmdNavi2xPsp::read(FwFile which, const char* name, bool required, bool* found) {
  *found = false;
  FixedString<64> path;
  if (!firmware_path(name, &path)) [[unlikely]] {
    failed_file_ = which;
    return PspFwStatus::kBadArgument;
  }
  ByteBuffer& out = file_buffer(which);
  if (!source_.read(path.view(), out)) {
    out.clear();
    if (!required) return PspFwStatus::kOk;   // an optional image (MEC2, CAP) that is not installed
    failed_file_ = which;
    missing_name_ = path;
    return PspFwStatus::kMissingFile;
  }
  *found = true;
  return PspFwStatus::kOk;
}

bool AmdNavi2xPsp::add(UcodeId id, ConstByteView bytes) {
  if (bytes.empty()) return true;   // a part the file does not carry
  if (staged_count_ >= kMaxStagedImages || bytes.size() > UINT32_MAX) [[unlikely]] return false;
  staged_[staged_count_++] = StagedImage{id, bytes};
  return true;
}

PspFwStatus AmdNavi2xPsp::parse(const ChipInfo& chip, const PspFirmwareRequest& request) {
  const auto bad = [this](FwFile f, HeaderError e) {
    failed_file_ = f;
    header_error_ = e;
    return PspFwStatus::kBadFile;
  };
  const auto versioned = [this](FwFile f, const amd_fw::CommonHeader& h, uint32_t feature) {
    versions_[static_cast<uint32_t>(f)] = FirmwareVersion{true, h.ucode_version, feature};
  };
  amd_fw::CommonHeader header;
  ConstByteView payload;
  HeaderError e = HeaderError::None;

  // --- PSP files.
  if (have(FwFile::kSos)) {
    e = amd_fw::parse_psp_container(file(FwFile::kSos), amd_fw::PspContainerOptions{}, &sos_);
    if (e != HeaderError::None) [[unlikely]] return bad(FwFile::kSos, e);
    versioned(FwFile::kSos, sos_.header, sos_.feature_version);
    inputs_.sos = &sos_;
  } else if (have(FwFile::kToc)) {
    // The APUs' TOC file is a common header around the TOC the PSP sizes the TMR from (LOAD_TOC, 7.2 step 7); no bootloader stage.
    e = amd_fw::parse_common(file(FwFile::kToc), &header, &payload);
    if (e != HeaderError::None) [[unlikely]] return bad(FwFile::kToc, e);
    if (payload.empty()) [[unlikely]] return bad(FwFile::kToc, HeaderError::BadOffset);
    versioned(FwFile::kToc, header, 0);
    sos_.header = header;
    sos_.images[static_cast<uint32_t>(amd_fw::PspImage::Toc)] = amd_fw::FirmwareImage{payload, header.ucode_version};
    inputs_.sos = &sos_;
  }
  if (have(FwFile::kTa)) {
    e = amd_fw::parse_ta_container(file(FwFile::kTa), &ta_);
    if (e != HeaderError::None) [[unlikely]] return bad(FwFile::kTa, e);
    versioned(FwFile::kTa, ta_.header, 0);
    inputs_.ta = &ta_;
    inputs_.asd = ta_.image(amd_fw::TaImage::Asd).bytes;
  }
  if (have(FwFile::kAsd)) {
    e = amd_fw::parse_common(file(FwFile::kAsd), &header, &payload);
    if (e != HeaderError::None) [[unlikely]] return bad(FwFile::kAsd, e);
    if (payload.empty()) [[unlikely]] return bad(FwFile::kAsd, HeaderError::BadOffset);
    versioned(FwFile::kAsd, header, 0);
    inputs_.asd = payload;
  }
  if (have(FwFile::kCap)) {
    e = amd_fw::parse_common(file(FwFile::kCap), &header, &payload);
    if (e != HeaderError::None) [[unlikely]] return bad(FwFile::kCap, e);
    versioned(FwFile::kCap, header, 0);
    if (!add(UcodeId::Cap, payload)) [[unlikely]] return PspFwStatus::kNoMemory;
  }

  // --- SMU (discrete): the payload of the SMC header.
  if (have(FwFile::kSmc)) {
    amd_fw::SmcHeader smc;
    e = amd_fw::parse_smc(file(FwFile::kSmc), &smc);
    if (e != HeaderError::None) [[unlikely]] return bad(FwFile::kSmc, e);
    versioned(FwFile::kSmc, smc.header, 0);
    if (!add(UcodeId::Smc, smc.payload)) [[unlikely]] return PspFwStatus::kNoMemory;
  }

  // --- Graphics: CE, PFP and ME whole; MEC and MEC2 without their jump table, which is its own image (8.6.1).
  struct Cp {
    FwFile file;
    UcodeId code, jump_table;
  };
  static constexpr Cp kCp[] = {{FwFile::kCe, UcodeId::CpCe, UcodeId::Maximum},
                               {FwFile::kPfp, UcodeId::CpPfp, UcodeId::Maximum},
                               {FwFile::kMe, UcodeId::CpMe, UcodeId::Maximum},
                               {FwFile::kMec, UcodeId::CpMec1, UcodeId::CpMec1Jt},
                               {FwFile::kMec2, UcodeId::CpMec2, UcodeId::CpMec2Jt}};
  for (const Cp& cp : kCp) {
    if (!have(cp.file)) continue;   // only MEC2 may be absent here
    amd_fw::GfxV1 gfx;
    e = amd_fw::parse_gfx_v1(file(cp.file), &gfx);
    if (e != HeaderError::None) [[unlikely]] return bad(cp.file, e);
    versioned(cp.file, gfx.header, gfx.feature_version);
    ConstByteView code = gfx.payload;
    if (cp.jump_table != UcodeId::Maximum) {
      // The jump table is the tail of the payload: the code is everything before it.
      const uint64_t jt_bytes = gfx.jump_table.size();
      if (jt_bytes > code.size()) [[unlikely]] return bad(cp.file, HeaderError::BadOffset);
      code = code.first(code.size() - jt_bytes);
      if (!add(cp.jump_table, gfx.jump_table)) [[unlikely]] return PspFwStatus::kNoMemory;
    }
    if (!add(cp.code, code)) [[unlikely]] return PspFwStatus::kNoMemory;
  }
  e = parse_rlc_v2(file(FwFile::kRlc), &rlc_);
  if (e != HeaderError::None) [[unlikely]] return bad(FwFile::kRlc, e);
  {
    amd_fw::CommonHeader rlc_header;
    (void)amd_fw::parse_common(file(FwFile::kRlc), &rlc_header, nullptr);   // parsed once already by parse_rlc_v2
    versioned(FwFile::kRlc, rlc_header, rlc_.feature_version);
  }
  const struct {
    UcodeId id;
    ConstByteView bytes;
  } rlc_parts[] = {{UcodeId::RlcG, rlc_.g},
                   {UcodeId::RlcRestoreListCntl, rlc_.restore_cntl},
                   {UcodeId::RlcRestoreListGpmMem, rlc_.restore_gpm},
                   {UcodeId::RlcRestoreListSrmMem, rlc_.restore_srm},
                   {UcodeId::RlcIram, rlc_.iram},
                   {UcodeId::RlcDram, rlc_.dram},
                   {UcodeId::RlcP, rlc_.rlcp},
                   {UcodeId::RlcV, rlc_.rlcv},
                   {UcodeId::GlobalTapDelays, rlc_.tap_delays[0]},
                   {UcodeId::Se0TapDelays, rlc_.tap_delays[1]},
                   {UcodeId::Se1TapDelays, rlc_.tap_delays[2]},
                   {UcodeId::Se2TapDelays, rlc_.tap_delays[3]},
                   {UcodeId::Se3TapDelays, rlc_.tap_delays[4]}};
  for (const auto& p : rlc_parts) {
    if (!add(p.id, p.bytes)) [[unlikely]] return PspFwStatus::kNoMemory;
  }

  // --- SDMA 5.2: one file serves every instance (the loader sends only instance 0 where the PSP takes one image for all).
  e = amd_fw::parse_common(file(FwFile::kSdma), &header, &payload);
  if (e != HeaderError::None) [[unlikely]] return bad(FwFile::kSdma, e);
  if (payload.empty()) [[unlikely]] return bad(FwFile::kSdma, HeaderError::BadOffset);
  {
    ByteReader ext(file(FwFile::kSdma).subview(amd_fw::kCommonHeaderBytes));
    const uint32_t feature = ext.le32();   // SDMA v1.x: ucode_feature_version
    versioned(FwFile::kSdma, header, ext.ok() ? feature : 0);
  }
  static constexpr UcodeId kSdmaIds[] = {UcodeId::Sdma0, UcodeId::Sdma1, UcodeId::Sdma2, UcodeId::Sdma3};
  if (chip.sdma_instances > 4) [[unlikely]] return PspFwStatus::kBadArgument;
  for (uint32_t i = 0; i < chip.sdma_instances; ++i) {
    if (!add(kSdmaIds[i], payload)) [[unlikely]] return PspFwStatus::kNoMemory;
  }

  // --- VCN: the same image for every instance that is not harvested.
  if (have(FwFile::kVcn)) {
    e = amd_fw::parse_common(file(FwFile::kVcn), &header, &payload);
    if (e != HeaderError::None) [[unlikely]] return bad(FwFile::kVcn, e);
    if (payload.empty()) [[unlikely]] return bad(FwFile::kVcn, HeaderError::BadOffset);
    versioned(FwFile::kVcn, header, 0);
    static constexpr UcodeId kVcnIds[] = {UcodeId::Vcn, UcodeId::Vcn1};
    for (uint32_t i = 0; i < request.vcn_instances; ++i) {
      if (request.vcn_harvest & (1u << i)) continue;
      if (!add(kVcnIds[i], payload)) [[unlikely]] return PspFwStatus::kNoMemory;
    }
  }

  // --- DMCUB.
  if (have(FwFile::kDmcub)) {
    ConstByteView image;
    uint32_t dmcub_version = 0;
    e = dmcub_psp_image(file(FwFile::kDmcub), &image, &dmcub_version);
    if (e != HeaderError::None) [[unlikely]] return bad(FwFile::kDmcub, e);
    versions_[static_cast<uint32_t>(FwFile::kDmcub)] = FirmwareVersion{true, dmcub_version, 0};
    if (!add(UcodeId::Dmcub, image)) [[unlikely]] return PspFwStatus::kNoMemory;
  }
  return PspFwStatus::kOk;
}

PspFwStatus AmdNavi2xPsp::stage(bool virtual_function) {
  amd_fw::FirmwareBufferLayout layout;
  amd_fw::FirmwareBufferLayout::Placement places[kMaxStagedImages];
  for (uint32_t i = 0; i < staged_count_; ++i) {
    if (layout.add(static_cast<uint32_t>(staged_[i].bytes.size()), &places[i]) != amd_fw::LayoutError::None) [[unlikely]] {
      return PspFwStatus::kNoMemory;
    }
  }
  if (staged_count_ == 0) [[unlikely]] return PspFwStatus::kBadArgument;
  const amd_fw::Placement where = virtual_function ? amd_fw::Placement::Vram : amd_fw::Placement::Gtt;
  if (!device_.allocate(layout.total_bytes(), amd_fw::kFwPageBytes, where, &buffer_)) [[unlikely]] return PspFwStatus::kNoMemory;
  for (uint32_t i = 0; i < staged_count_; ++i) {
    ByteView target;
    if (!buffer_.cpu.try_subview(places[i].offset, places[i].bytes, &target) || !target.copy_from(staged_[i].bytes)) [[unlikely]] {
      device_.release(buffer_);
      return PspFwStatus::kNoMemory;
    }
    ucodes_[i] = amd_fw::PspUcode{staged_[i].id, buffer_.gpu_address + places[i].offset, places[i].bytes};
  }
  ucode_count_ = staged_count_;
  device_.hdp_flush();   // the PSP reads what the CPU wrote
  inputs_.ucodes = ucodes();
  return PspFwStatus::kOk;
}

PspFwStatus AmdNavi2xPsp::init(const ChipInfo& chip, const PspFirmwareRequest& request) {
  const PspFwStatus s = init_files(chip, request);
  // A failed init gives the host-side copies of the files back at once (they can be megabytes); the status fields stay for the report.
  if (s != PspFwStatus::kOk) [[unlikely]] free_files();
  return s;
}

PspFwStatus AmdNavi2xPsp::init_files(const ChipInfo& chip, const PspFirmwareRequest& request) {
  reset_state();
  mp0_ = fw_ip(request.mp0);
  sriov_ = request.virtual_function;
  if (request.vcn_instances > 2) [[unlikely]] return PspFwStatus::kBadArgument;   // VCN 3.x has at most two instances (1.3)
  psp_status_ = psp_.init(mp0_, sriov_);
  if (psp_status_ != PspStatus::Ok) [[unlikely]] return PspFwStatus::kPspFailed;

  const bool vf = request.virtual_function;
  const amd_fw::UcodeMask vf_skip = vf ? vf_skipped_images(request.mp0) : amd_fw::UcodeMask{};
  bool found = false;
  PspFwStatus s = PspFwStatus::kOk;
  // The PSP's own files: a virtual function has no bootloader and no TAs of its own (the host's PSP runs them); CAP on Navi 21 only.
  if (!vf) {
    if (chip.psp_sos) s = read(FwFile::kSos, chip.psp_sos, true, &found);
    if (s == PspFwStatus::kOk && chip.psp_toc) s = read(FwFile::kToc, chip.psp_toc, true, &found);
    if (s == PspFwStatus::kOk && chip.psp_ta) s = read(FwFile::kTa, chip.psp_ta, true, &found);
    if (s == PspFwStatus::kOk && chip.psp_asd) s = read(FwFile::kAsd, chip.psp_asd, true, &found);
  } else if (chip.psp_cap) {
    s = read(FwFile::kCap, chip.psp_cap, false, &found);   // optional (FirmwarePspSmu 8.1)
  }
  if (s == PspFwStatus::kOk && chip.smu_firmware && !vf_skip.has(UcodeId::Smc)) s = read(FwFile::kSmc, chip.smu_firmware, true, &found);
  // The graphics images.
  static constexpr struct {
    FwFile file;
    GfxImage image;
    bool required;
  } kGfx[] = {{FwFile::kPfp, GfxImage::kPfp, true}, {FwFile::kMe, GfxImage::kMe, true},   {FwFile::kCe, GfxImage::kCe, true},
              {FwFile::kMec, GfxImage::kMec, true}, {FwFile::kMec2, GfxImage::kMec2, false}, {FwFile::kRlc, GfxImage::kRlc, true}};
  for (const auto& g : kGfx) {
    if (s != PspFwStatus::kOk) break;
    FixedString<64> path;
    if (!graphics_firmware_name(chip, g.image, &path)) [[unlikely]] {
      failed_file_ = g.file;
      return PspFwStatus::kBadArgument;
    }
    // graphics_firmware_name() gives the whole "amdgpu/<prefix>_<image>.bin" path, so the source is asked directly.
    ByteBuffer& out = file_buffer(g.file);
    if (!source_.read(path.view(), out)) {
      out.clear();
      if (g.required) {
        failed_file_ = g.file;
        missing_name_ = path;
        s = PspFwStatus::kMissingFile;
      }
    }
  }
  if (s == PspFwStatus::kOk) s = read(FwFile::kSdma, chip.sdma_firmware, true, &found);
  // VCN when an instance is left (13); its image by version (GC 10.3.7 picks by the reported version).
  bool vcn_wanted = false;
  for (uint32_t i = 0; i < request.vcn_instances; ++i) vcn_wanted |= (request.vcn_harvest & (1u << i)) == 0;
  if (s == PspFwStatus::kOk && vcn_wanted) {
    const char* vcn = vcn_firmware(chip.chip, request.vcn);
    if (!vcn) [[unlikely]] {
      failed_file_ = FwFile::kVcn;
      return PspFwStatus::kBadArgument;
    }
    s = read(FwFile::kVcn, vcn, true, &found);
  }
  if (s == PspFwStatus::kOk && request.display) {
    const char* dmcub = dmcub_firmware(request.dcn, request.gc);
    if (!dmcub) [[unlikely]] {
      failed_file_ = FwFile::kDmcub;
      return PspFwStatus::kBadArgument;
    }
    s = read(FwFile::kDmcub, dmcub, true, &found);
  }
  if (s != PspFwStatus::kOk) [[unlikely]] return s;

  s = parse(chip, request);
  if (s != PspFwStatus::kOk) [[unlikely]] return s;
  s = stage(vf);
  if (s != PspFwStatus::kOk) [[unlikely]] return s;

  options_.apu = chip.apu;
  options_.ras_enabled = request.ras;
  options_.display_hardware = request.display;
  options_.memory_training = request.memory_training && !chip.apu;
  options_.skip = vf_skip;
  options_.sriov_autoload_id = vf_autoload_image(request.mp0);
  options_.tas = amd_fw::ta_bit(amd_fw::TaImage::Rap) | amd_fw::ta_bit(amd_fw::TaImage::SecureDisplay);
  if (request.ras) options_.tas |= amd_fw::ta_bit(amd_fw::TaImage::Ras);
  if (request.display) options_.tas |= amd_fw::ta_bit(amd_fw::TaImage::Hdcp) | amd_fw::ta_bit(amd_fw::TaImage::Dtm);
  ready_ = true;
  return PspFwStatus::kOk;
}

PspFwStatus AmdNavi2xPsp::load(bool in_reset, bool resume, amd_fw::PspLoadReport* report) {
  *report = amd_fw::PspLoadReport{};
  if (!ready_) [[unlikely]] return PspFwStatus::kNotReady;
  options_.in_reset = in_reset;
  options_.resume = resume;
  psp_status_ = loader_.load(mp0_, sriov_, inputs_, options_, report);
  return from_psp(psp_status_);
}

PspFwStatus AmdNavi2xPsp::suspend() {
  if (!ready_) [[unlikely]] return PspFwStatus::kNotReady;
  psp_status_ = loader_.suspend();
  return from_psp(psp_status_);
}

}  // namespace hardware::amd_navi2x
