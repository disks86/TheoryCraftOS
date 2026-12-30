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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareSet.hpp"

namespace hardware::amd_navi3x {

const char* firmware_file_name(FirmwareFile file) {
  switch (file) {
    case FirmwareFile::kPfp: return "PFP";
    case FirmwareFile::kMe: return "ME";
    case FirmwareFile::kMec: return "MEC";
    case FirmwareFile::kRlc: return "RLC";
    case FirmwareFile::kImu: return "IMU";
    case FirmwareFile::kMes: return "MES";
    case FirmwareFile::kMesKiq: return "MES KIQ";
    case FirmwareFile::kSdma: return "SDMA";
    case FirmwareFile::kGcToc: return "GC TOC";
    case FirmwareFile::kSos: return "PSP sOS";
    case FirmwareFile::kToc: return "PSP TOC";
    case FirmwareFile::kTa: return "PSP TA";
    case FirmwareFile::kSmu: return "SMU";
    case FirmwareFile::kCount: break;
  }
  return "none";
}

const char* firmware_set_error_name(FirmwareSetError error) {
  switch (error) {
    case FirmwareSetError::kNone: return "loaded";
    case FirmwareSetError::kNoName: return "no file name";
    case FirmwareSetError::kMissing: return "file missing";
    case FirmwareSetError::kBadImage: return "bad image";
    case FirmwareSetError::kNoMemory: return "out of memory";
  }
  return "unknown";
}

AmdNavi3xFirmwareSet::AmdNavi3xFirmwareSet(allocators::IAllocator& allocator)
    : files_{ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
             ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
             ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator)} {}
static_assert(kFirmwareFileCount == 13, "one ByteBuffer per file in the constructor");

ConstByteView AmdNavi3xFirmwareSet::file(FirmwareFile which) const {
  const uint32_t i = static_cast<uint32_t>(which);
  return i < kFirmwareFileCount ? files_[i].view() : ConstByteView();
}

ConstByteView AmdNavi3xFirmwareSet::asd() const { return has_ta_ ? ta_.image(amd_fw::TaImage::Asd).bytes : ConstByteView(); }

void AmdNavi3xFirmwareSet::clear() {
  for (ByteBuffer& f : files_) f.clear();
  gc_ = Gc11Firmware{};
  container_ = amd_fw::PspContainer{};
  ta_ = amd_fw::TaContainer{};
  smu_ = amd_fw::SmcHeader{};
  has_container_ = has_ta_ = loaded_ = false;
}

FirmwareSetError AmdNavi3xFirmwareSet::fail(FirmwareSetError error, FirmwareFile file, HeaderError header) {
  clear();
  failed_file_ = file;
  header_error_ = header;
  return error;
}

FirmwareSetError AmdNavi3xFirmwareSet::read(driver::IFirmwareSource& source, FirmwareFile file,
                                            ArrayView<const amd_core::FirmwareName> names, bool optional) {
  ByteBuffer& buffer = files_[static_cast<uint32_t>(file)];
  buffer.clear();
  for (const amd_core::FirmwareName& name : names) {
    if (source.read(name.view(), buffer)) return FirmwareSetError::kNone;
  }
  buffer.clear();
  if (optional) return FirmwareSetError::kNone;   // an optional file that is not installed is an ordinary outcome
  if (names.size() != 0) (void)failed_name_.assign(names[0].view());
  return FirmwareSetError::kMissing;
}

FirmwareSetError AmdNavi3xFirmwareSet::read_gc(driver::IFirmwareSource& source, FirmwareFile file, FirmwareEngine engine, bool optional) {
  FirmwareNames names;
  if (!firmware_names(engine, inputs_.gc, inputs_.sdma, inputs_.board, inputs_.variant, &names)) [[unlikely]] {
    return FirmwareSetError::kNoName;
  }
  return read(source, file, ArrayView<const amd_core::FirmwareName>(names.names, names.count), optional);
}

FirmwareSetError AmdNavi3xFirmwareSet::read_psp(driver::IFirmwareSource& source, FirmwareFile file, amd_fw::PspFile kind, bool optional) {
  amd_core::FirmwareName name;
  const amd_fw::DeviceId id{inputs_.board.device, inputs_.board.revision};
  if (!amd_fw::psp_file_name(fw_version(inputs_.mp0), amd_fw::Chip::Other, id, kind, inputs_.signing, &name)) [[unlikely]] {
    return FirmwareSetError::kNoName;
  }
  return read(source, file, ArrayView<const amd_core::FirmwareName>(&name, 1), optional);
}

FirmwareSetError AmdNavi3xFirmwareSet::parse_gc() {
  Gc11Firmware& g = gc_;
  HeaderError e = cp_architecture(file(FirmwareFile::kPfp), &g.cp);
  if (e != HeaderError::None) [[unlikely]] return fail(FirmwareSetError::kBadImage, FirmwareFile::kPfp, e);
  const FirmwareFile cp_files[3] = {FirmwareFile::kPfp, FirmwareFile::kMe, FirmwareFile::kMec};
  amd_fw::GfxV2* rs64[3] = {&g.pfp, &g.me, &g.mec};
  amd_fw::GfxV1* f32[3] = {&g.pfp_f32, &g.me_f32, &g.mec_f32};
  for (uint32_t i = 0; i < 3; ++i) {
    // ME and MEC must be of the PFP's architecture: the parser of the other one refuses the header version.
    e = g.cp == CpArchitecture::kRs64 ? amd_fw::parse_gfx_v2(file(cp_files[i]), rs64[i]) : amd_fw::parse_gfx_v1(file(cp_files[i]), f32[i]);
    if (e != HeaderError::None) [[unlikely]] return fail(FirmwareSetError::kBadImage, cp_files[i], e);
  }
  e = parse_rlc_v2(file(FirmwareFile::kRlc), &g.rlc);
  if (e != HeaderError::None) [[unlikely]] return fail(FirmwareSetError::kBadImage, FirmwareFile::kRlc, e);
  g.has_imu = !file(FirmwareFile::kImu).empty();
  if (g.has_imu) {
    e = parse_imu_v1(file(FirmwareFile::kImu), &g.imu);
    if (e != HeaderError::None) [[unlikely]] return fail(FirmwareSetError::kBadImage, FirmwareFile::kImu, e);
  }
  e = amd_fw::parse_mes_v1(file(FirmwareFile::kMes), &g.mes_scheduler);
  if (e != HeaderError::None) [[unlikely]] return fail(FirmwareSetError::kBadImage, FirmwareFile::kMes, e);
  g.has_mes_kiq = !file(FirmwareFile::kMesKiq).empty();
  if (g.has_mes_kiq) {
    e = amd_fw::parse_mes_v1(file(FirmwareFile::kMesKiq), &g.mes_kiq);
    if (e != HeaderError::None) [[unlikely]] return fail(FirmwareSetError::kBadImage, FirmwareFile::kMesKiq, e);
  }
  e = parse_sdma_v2(file(FirmwareFile::kSdma), &g.sdma);
  if (e != HeaderError::None) [[unlikely]] return fail(FirmwareSetError::kBadImage, FirmwareFile::kSdma, e);
  return FirmwareSetError::kNone;
}

FirmwareSetError AmdNavi3xFirmwareSet::parse_psp() {
  const amd_fw::PspContainerOptions options;   // the auxiliary images are 13.0.2 / 13.0.6 matters, not GC 11's
  if (!file(FirmwareFile::kSos).empty()) {
    const HeaderError e = amd_fw::parse_psp_container(file(FirmwareFile::kSos), options, &container_);
    if (e != HeaderError::None) [[unlikely]] return fail(FirmwareSetError::kBadImage, FirmwareFile::kSos, e);
    has_container_ = true;
  } else if (!file(FirmwareFile::kToc).empty()) {
    // The v13 APUs have no `_sos` file, only `_toc` (FirmwarePspSmu.md 7.2 step 3 table, 8.1). Its layout is not spelled out: a file that
    // parses as a PSP container is taken as one; otherwise the payload of its common header (8.2) is the table of contents (status file).
    if (amd_fw::parse_psp_container(file(FirmwareFile::kToc), options, &container_) == HeaderError::None &&
        container_.image(amd_fw::PspImage::Toc).present()) {
      has_container_ = true;
    } else {
      container_ = amd_fw::PspContainer{};
      amd_fw::CommonHeader header;
      ConstByteView payload;
      const HeaderError e = amd_fw::parse_common(file(FirmwareFile::kToc), &header, &payload);
      if (e != HeaderError::None || payload.empty()) [[unlikely]] {
        return fail(FirmwareSetError::kBadImage, FirmwareFile::kToc, e == HeaderError::None ? HeaderError::BadOffset : e);
      }
      container_.header = header;
      container_.images[static_cast<uint32_t>(amd_fw::PspImage::Toc)] = amd_fw::FirmwareImage{payload, header.ucode_version};
      has_container_ = true;
    }
  }
  if (!file(FirmwareFile::kTa).empty()) {
    const HeaderError e = amd_fw::parse_ta_container(file(FirmwareFile::kTa), &ta_);
    if (e != HeaderError::None) [[unlikely]] return fail(FirmwareSetError::kBadImage, FirmwareFile::kTa, e);
    has_ta_ = true;
  }
  if (!file(FirmwareFile::kSmu).empty()) {
    const HeaderError e = amd_fw::parse_smc(file(FirmwareFile::kSmu), &smu_);
    if (e != HeaderError::None || smu_.payload.empty()) [[unlikely]] {
      return fail(FirmwareSetError::kBadImage, FirmwareFile::kSmu, e == HeaderError::None ? HeaderError::BadOffset : e);
    }
  }
  return FirmwareSetError::kNone;
}

FirmwareSetError AmdNavi3xFirmwareSet::load(driver::IFirmwareSource& source, const FirmwareSetInputs& inputs) {
  clear();
  failed_file_ = FirmwareFile::kCount;
  failed_name_.clear();
  header_error_ = HeaderError::None;
  if (!inputs.chip || inputs.load == amd_core::FirmwareLoadMethod::kSmu) [[unlikely]] return fail(FirmwareSetError::kNoName, FirmwareFile::kCount);
  inputs_ = inputs;
  const bool psp = inputs.load == amd_core::FirmwareLoadMethod::kPsp;

  struct GcRead {
    FirmwareFile file;
    FirmwareEngine engine;
    bool optional;
  };
  const GcRead gc_reads[] = {
      {FirmwareFile::kPfp, FirmwareEngine::kPfp, false},
      {FirmwareFile::kMe, FirmwareEngine::kMe, false},
      {FirmwareFile::kMec, FirmwareEngine::kMec, false},
      {FirmwareFile::kRlc, FirmwareEngine::kRlc, false},
      {FirmwareFile::kImu, FirmwareEngine::kImu, imu_file_optional(*inputs.chip, psp)},
      {FirmwareFile::kMes, FirmwareEngine::kMesScheduler, false},
      {FirmwareFile::kMesKiq, FirmwareEngine::kMesKiq, true},   // without `_mes1` the KIQ is the legacy one (7.5)
      {FirmwareFile::kSdma, FirmwareEngine::kSdma, false},
  };
  for (const GcRead& r : gc_reads) {
    const FirmwareSetError e = read_gc(source, r.file, r.engine, r.optional);
    if (e != FirmwareSetError::kNone) [[unlikely]] {
      const amd_core::FirmwareName name = failed_name_;
      (void)fail(e, r.file);
      failed_name_ = name;
      return e;
    }
  }
  // The backdoor auto-load copies the TOC into its buffer (8.4); only Navi 31 has a GC TOC file.
  if (inputs.load == amd_core::FirmwareLoadMethod::kRlcBackdoorAuto) {
    FirmwareNames names;
    if (firmware_names(FirmwareEngine::kToc, inputs.gc, inputs.sdma, inputs.board, inputs.variant, &names)) {
      const FirmwareSetError e = read(source, FirmwareFile::kGcToc, ArrayView<const amd_core::FirmwareName>(names.names, names.count), false);
      if (e != FirmwareSetError::kNone) [[unlikely]] {
        const amd_core::FirmwareName name = failed_name_;
        (void)fail(e, FirmwareFile::kGcToc);
        failed_name_ = name;
        return e;
      }
    }
  }

  if (psp) {
    // The discrete chips boot their PSP from `_sos`; the APUs have only `_toc`. One of the two is needed.
    struct PspRead {
      FirmwareFile file;
      amd_fw::PspFile kind;
      bool optional;
    };
    const PspRead psp_reads[] = {
        {FirmwareFile::kSos, amd_fw::PspFile::Sos, inputs.chip->apu},
        {FirmwareFile::kToc, amd_fw::PspFile::Toc, true},
        {FirmwareFile::kTa, amd_fw::PspFile::Ta, true},
    };
    for (const PspRead& r : psp_reads) {
      const FirmwareSetError e = read_psp(source, r.file, r.kind, r.optional);
      if (e != FirmwareSetError::kNone) [[unlikely]] {
        const amd_core::FirmwareName name = failed_name_;
        (void)fail(e, r.file);
        failed_name_ = name;
        return e;
      }
    }
    if (file(FirmwareFile::kSos).empty() && file(FirmwareFile::kToc).empty()) [[unlikely]] {
      amd_core::FirmwareName name;
      const amd_fw::DeviceId id{inputs.board.device, inputs.board.revision};
      (void)amd_fw::psp_file_name(fw_version(inputs.mp0), amd_fw::Chip::Other, id, amd_fw::PspFile::Toc, inputs.signing, &name);
      (void)fail(FirmwareSetError::kMissing, FirmwareFile::kToc);
      failed_name_ = name;
      return FirmwareSetError::kMissing;
    }
    // The SMU image: the discrete chips' PMFW comes from the driver (smu_file_name has no name for the APUs').
    amd_core::FirmwareName smu_name;
    const amd_fw::DeviceId id{inputs.board.device, inputs.board.revision};
    if (amd_fw::smu_file_name(amd_fw::Chip::Other, fw_version(inputs.mp1), id, false, inputs.signing, &smu_name)) {
      const FirmwareSetError e = read(source, FirmwareFile::kSmu, ArrayView<const amd_core::FirmwareName>(&smu_name, 1), false);
      if (e != FirmwareSetError::kNone) [[unlikely]] {
        (void)fail(e, FirmwareFile::kSmu);
        failed_name_ = smu_name;
        return e;
      }
    } else if (!inputs.chip->apu) [[unlikely]] {
      return fail(FirmwareSetError::kNoName, FirmwareFile::kSmu);
    }
  }

  FirmwareSetError e = parse_gc();
  if (e != FirmwareSetError::kNone) [[unlikely]] return e;
  if (psp) {
    e = parse_psp();
    if (e != FirmwareSetError::kNone) [[unlikely]] return e;
  }
  loaded_ = true;
  return FirmwareSetError::kNone;
}

}  // namespace hardware::amd_navi3x
