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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPspLoad.hpp"

namespace hardware::amd_fw {

namespace {

constexpr uint64_t kMiB = 1ull << 20;
constexpr uint64_t kPage = 0x1000;

constexpr bool at_least(IpVersion v, IpVersion floor) { return v.packed() >= floor.packed(); }

// Step 10: one SDMA image serves every instance on these MP0 versions.
bool one_sdma_image(IpVersion mp0) {
  return mp0.is(11, 0, 7) || mp0.is(11, 0, 11) || mp0.is(11, 0, 12) || mp0.is(15, 0, 0) || mp0.is(15, 0, 3) || mp0.is(15, 0, 5) ||
         mp0.is(15, 0, 8) || mp0.is(15, 0, 9);
}

bool sdma_instance_above_zero(UcodeId id) {
  const uint32_t i = static_cast<uint32_t>(id);
  return i >= static_cast<uint32_t>(UcodeId::Sdma1) && i <= static_cast<uint32_t>(UcodeId::Sdma7);
}

bool sriov_unsupported(uint32_t status) {
  return status == static_cast<uint32_t>(TeeError::ErrorNotSupported) || status == kPspErrUnknownCommand;
}

}  // namespace

const char* psp_load_step_name(PspLoadStep step) {
  switch (step) {
    case PspLoadStep::None: return "none";
    case PspLoadStep::Training: return "memory training";
    case PspLoadStep::Bootloader: return "bootloader";
    case PspLoadStep::Interrupt: return "interrupt";
    case PspLoadStep::Ring: return "ring";
    case PspLoadStep::Reservation: return "firmware reservation";
    case PspLoadStep::Toc: return "LOAD_TOC";
    case PspLoadStep::Tmr: return "TMR allocation";
    case PspLoadStep::CentralisedSmu: return "centralised PMFW";
    case PspLoadStep::SetupTmr: return "SETUP_TMR";
    case PspLoadStep::IpFirmware: return "LOAD_IP_FW";
    case PspLoadStep::Autoload: return "AUTOLOAD_RLC";
    case PspLoadStep::Asd: return "ASD";
    case PspLoadStep::RegList: return "register list";
  }
  return "?";
}

uint64_t default_tmr_bytes(IpVersion mp0) { return mp0.is(13, 0, 2) ? kTmrAldebaranBytes : kTmrDefaultBytes; }

bool tmr_setup_skipped(IpVersion mp0, const PspTraits& traits, bool sriov) {
  if (sriov) return at_least(mp0, ip(11, 0, 7));
  return traits.boot_time_tmr && traits.rlc_autoload;
}

uint16_t psp_fw_type(IpVersion mp0, UcodeId id) {
  const uint32_t i = static_cast<uint32_t>(id);
  if (i >= kUcodeIdCount) [[unlikely]] return kNoFwType;
  if (mp0.is(15, 0, 3)) return kUcodeFwType15_0_3[i];
  if (mp0.is(15, 0, 8)) return kUcodeFwType15_0_8[i];
  return kUcodeFwTypeCommon[i];
}

AmdFwPspLoader::~AmdFwPspLoader() {
  device_.release(tmr_);
  release_ta_buffers();
}

void AmdFwPspLoader::release_ta_buffers() {
  for (GpuBuffer& buffer : ta_shared_) device_.release(buffer);
}

void AmdFwPspLoader::warn(PspLoadReport* report, PspCommand command, UcodeId ucode, uint32_t status) {
  if (report->warning_count >= kPspMaxWarnings) {
    ++report->warnings_dropped;
    return;
  }
  report->warnings[report->warning_count++] = PspWarning{command, ucode, status};
}

PspStatus AmdFwPspLoader::soft(PspStatus status, const PspResponse& response, PspCommand command, PspLoadReport* report) {
  if (status != PspStatus::CommandFailed) return status;
  if (!(sriov_ && sriov_unsupported(response.status))) warn(report, command, UcodeId::Maximum, response.status);
  return PspStatus::Ok;
}

PspStatus AmdFwPspLoader::load(IpVersion mp0, bool sriov, const PspLoadInputs& inputs, const PspLoadOptions& options, PspLoadReport* report) {
  *report = PspLoadReport{};
  mp0_ = mp0;
  sriov_ = sriov;
  in_reset_ = options.in_reset;
  // A load starts every TA again: sessions of a previous run died with the PSP state.
  running_tas_ = 0;
  asd_running_ = false;
  const PspStatus status = run(inputs, options, report);
  if (status == PspStatus::Ok) {
    report->failed_step = PspLoadStep::None;
    return status;
  }
  // Failure clean-up (7.2): from step 10 on the TA shared buffers go; the KM ring always goes.
  if (report->failed_step >= PspLoadStep::IpFirmware) release_ta_buffers();
  if (psp_.ring_ready()) (void)psp_.ring_destroy();   // the load already failed; a ring that does not stop changes nothing for the caller
  return status;
}

PspStatus AmdFwPspLoader::run(const PspLoadInputs& inputs, const PspLoadOptions& options, PspLoadReport* report) {
  const PspTraits& traits = psp_.traits();

  // 1. Memory training.
  report->failed_step = PspLoadStep::Training;
  if (options.memory_training) {
    const PspStatus trained = hooks_.train_memory();
    if (trained != PspStatus::Ok) [[unlikely]] return trained;
  }

  // 2. The ring memory is AmdFwPsp's (allocated by init(); ring_create() zeroes the ring and the fence). An SR-IOV VF in reset keeps it:
  //    ring_create() stops the existing ring first.

  // 3. Bootloader stages, bare metal only.
  report->failed_step = PspLoadStep::Bootloader;
  if (!sriov_ && inputs.sos) {
    const PspStatus booted = psp_.run_bootloader(*inputs.sos);
    if (booted != PspStatus::Ok) [[unlikely]] return booted;
  }
  report->sos_version = psp_.sos_version();
  if (report->sos_version == 0 && inputs.sos) report->sos_version = inputs.sos->image(PspImage::Sos).version;

  // 4. The PSP interrupt (15.0.8).
  report->failed_step = PspLoadStep::Interrupt;
  if (traits.variant == PspVariant::V15_0_8) {
    const PspStatus enabled = psp_.interrupt_enable();
    if (enabled != PspStatus::Ok) [[unlikely]] return enabled;
  }

  // 5. The KM ring.
  report->failed_step = PspLoadStep::Ring;
  const PspStatus ring = psp_.ring_create();
  if (ring != PspStatus::Ok) [[unlikely]] return ring;

  // 6. The firmware reservation query.
  report->failed_step = PspLoadStep::Reservation;
  if (!options.in_reset && !options.resume && !sriov_) {
    const PspStatus reserved = reservation(report);
    if (reserved != PspStatus::Ok) [[unlikely]] return reserved;
  }

  // 7. TMR init: when there is no boot-time TMR or autoload is supported; not for an SR-IOV VF in reset (it keeps its TMR).
  if ((!traits.boot_time_tmr || traits.rlc_autoload) && !(sriov_ && options.in_reset)) {
    const PspStatus tmr = tmr_init(inputs, report);
    if (tmr != PspStatus::Ok) [[unlikely]] return tmr;
  }
  report->tmr_size = tmr_.valid() ? tmr_bytes_ : 0;

  // 8. A centralised PMFW is loaded before the TMR is armed.
  report->failed_step = PspLoadStep::CentralisedSmu;
  const bool centralised = traits.centralised_pmfw && !sriov_;
  if (centralised) {
    for (const PspUcode& ucode : inputs.ucodes) {
      if (ucode.id != UcodeId::Smc || ucode.size == 0 || options.skip.has(UcodeId::Smc)) continue;
      const PspStatus smu = load_smu(ucode, options, report);
      if (smu != PspStatus::Ok) [[unlikely]] return smu;
      break;
    }
  }

  // 9. SETUP_TMR / SETUP_VMR.
  report->failed_step = PspLoadStep::SetupTmr;
  if (!tmr_setup_skipped(mp0_, traits, sriov_)) {
    PspResponse response;
    const PspStatus setup = soft(psp_.setup_tmr(tmr_, tmr_bytes_, traits.boot_time_tmr, &response), response,
                                 sriov_ ? PspCommand::SetupVmr : PspCommand::SetupTmr, report);
    if (setup != PspStatus::Ok) [[unlikely]] return setup;
  }

  // 10. Every other image.
  report->failed_step = PspLoadStep::IpFirmware;
  const PspStatus images = load_non_psp(inputs, options, report);
  if (images != PspStatus::Ok) [[unlikely]] return images;

  // 11. The ASD.
  report->failed_step = PspLoadStep::Asd;
  const bool asd_wanted = !sriov_ && !inputs.asd.empty() && (options.display_hardware || !at_least(mp0_, ip(13, 0, 10)));
  if (asd_wanted) {
    PspResponse response;
    uint32_t session = 0;
    const PspStatus asd = soft(psp_.load_ta(inputs.asd, GpuBuffer{}, true, &session, &response), response, PspCommand::LoadAsd, report);
    if (asd != PspStatus::Ok) [[unlikely]] return asd;
    asd_running_ = true;
    asd_session_ = session;
    report->asd_loaded = true;
  }

  // 12. The RLC register list.
  report->failed_step = PspLoadStep::RegList;
  if (inputs.sos && inputs.sos->image(PspImage::Rl).present()) {
    PspResponse response;
    PspStatus rl = psp_.load_reg_list(inputs.sos->image(PspImage::Rl).bytes, &response);
    if (rl == PspStatus::CommandFailed && mp0_.is(13, 0, 2) && response.status == static_cast<uint32_t>(TeeError::ErrorCancel)) {
      report->reg_list_already_loaded = true;   // 13.0.2: "already loaded", not an error
      rl = PspStatus::Ok;
    }
    rl = soft(rl, response, PspCommand::LoadIpFw, report);
    if (rl != PspStatus::Ok) [[unlikely]] return rl;
  }

  // 13. The XGMI TA here only for an SR-IOV VF in reset on a hive (bare metal: the hive code starts it later). A failure is logged.
  if (sriov_ && options.in_reset && options.xgmi_hive && inputs.ta && inputs.ta->image(TaImage::Xgmi).present()) {
    start_ta(TaImage::Xgmi, inputs.ta->image(TaImage::Xgmi).bytes, report);
    report->xgmi_loaded = (running_tas_ & ta_bit(TaImage::Xgmi)) != 0;
  }

  // 14. RAS, HDCP, DTM, RAP, secure display. Failures are logged and do not fail the load.
  if (inputs.ta) {
    for (const TaImage ta : kStep14Tas) {
      if (!(options.tas & ta_bit(ta)) || !inputs.ta->image(ta).present()) continue;
      start_ta(ta, inputs.ta->image(ta).bytes, report);
    }
  }
  report->tas_loaded = running_tas_;
  return PspStatus::Ok;
}

PspStatus AmdFwPspLoader::reservation(PspLoadReport* report) {
  const bool queried = (mp0_.is(14, 0, 2) && report->sos_version >= 0x3B0E0D) || (mp0_.is(14, 0, 3) && report->sos_version >= 0x3A0E14);
  if (!queried) return PspStatus::Ok;
  uint64_t address = 0, ext_address = 0;
  uint32_t size = 0, ext_size = 0;
  PspStatus status = psp_.fw_reservation(PspCommand::FbFwReservAddr, &address, &size);
  if (status == PspStatus::CommandFailed) {
    warn(report, PspCommand::FbFwReservAddr, UcodeId::Maximum, 0);
    return PspStatus::Ok;   // a refused query reserves nothing
  }
  if (status != PspStatus::Ok) [[unlikely]] return status;
  status = psp_.fw_reservation(PspCommand::FbFwReservExtAddr, &ext_address, &ext_size);
  if (status == PspStatus::CommandFailed) {
    warn(report, PspCommand::FbFwReservExtAddr, UcodeId::Maximum, 0);
    return PspStatus::Ok;
  }
  if (status != PspStatus::Ok) [[unlikely]] return status;
  if (size == 0) return PspStatus::Ok;   // nothing reserved (also a PSP that does not know the query)
  // The region must sit at the very top of usable VRAM; anything else is not trusted (a warning, nothing reserved).
  const uint64_t vram = device_.vram_bytes();
  if (size > vram || address != vram - size) {
    report->reservation_misplaced = true;
    return PspStatus::Ok;
  }
  PspFwReservation& r = report->reservation;
  r.valid = true;
  r.address = address;
  r.size = (uint64_t{size} + kMiB - 1) & ~(kMiB - 1);
  r.ext_address = ext_address;
  r.ext_size = (uint64_t{ext_size} + kMiB - 1) & ~(kMiB - 1);
  return PspStatus::Ok;
}

PspStatus AmdFwPspLoader::tmr_init(const PspLoadInputs& inputs, PspLoadReport* report) {
  const PspTraits& traits = psp_.traits();
  uint64_t bytes = default_tmr_bytes(mp0_);
  report->failed_step = PspLoadStep::Toc;
  if (!sriov_ && inputs.sos && inputs.sos->image(PspImage::Toc).present()) {
    uint32_t tmr_size = 0;
    PspResponse response;
    const PspStatus toc = psp_.load_toc(inputs.sos->image(PspImage::Toc).bytes, &tmr_size, &response);
    if (toc == PspStatus::CommandFailed) {
      warn(report, PspCommand::LoadToc, UcodeId::Maximum, response.status);   // the default size stays
    } else if (toc != PspStatus::Ok) [[unlikely]] {
      return toc;
    } else {
      if (tmr_size == 0) [[unlikely]] return PspStatus::BadArgument;   // a TOC the PSP sized at nothing: no TMR could hold the images
      bytes = tmr_size;
    }
  }
  report->failed_step = PspLoadStep::Tmr;
  if (!tmr_.valid() && !traits.boot_time_tmr) {
    const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
    if (!device_.allocate(rounded, kTmrAlignment, Placement::VramOrGtt, &tmr_)) [[unlikely]] return PspStatus::NoMemory;
    tmr_bytes_ = bytes;
  }
  return PspStatus::Ok;
}

PspStatus AmdFwPspLoader::load_ucode(const PspUcode& ucode, PspLoadReport* report) {
  const uint16_t type = psp_fw_type(mp0_, ucode.id);
  if (type == kNoFwType) [[unlikely]] return PspStatus::BadArgument;   // an image this PSP has no firmware type for
  PspResponse response;
  const PspStatus status = psp_.load_ip_fw(ucode.gpu_address, ucode.size, type, &response);
  if (status == PspStatus::CommandFailed) {
    if (sriov_) {
      // A VF stops on a refused image, unless the PSP says it does not support it (then it is skipped).
      if (!sriov_unsupported(response.status)) [[unlikely]] return status;
      return PspStatus::Ok;
    }
    warn(report, PspCommand::LoadIpFw, ucode.id, response.status);
  } else if (status != PspStatus::Ok) [[unlikely]] {
    return status;
  }
  const uint32_t index = static_cast<uint32_t>(ucode.id);
  report->loaded.set(ucode.id);
  report->tmr_address[index] = response.firmware_address;
  return PspStatus::Ok;
}

PspStatus AmdFwPspLoader::load_smu(const PspUcode& smu, const PspLoadOptions& options, PspLoadReport* report) {
  // The PMFW kept running through runtime PM with BACO / BAMACO; a VF never loads it.
  if (options.runtime_pm_baco || sriov_) return PspStatus::Ok;
  if (options.in_reset && options.ras_enabled && (mp0_.is(11, 0, 2) || mp0_.is(11, 0, 4))) {
    report->prepared_mp1_for_unload = true;
    report->prepare_mp1_failed = !hooks_.prepare_mp1_for_unload();   // logged; the image is reloaded anyway
  }
  const PspStatus status = load_ucode(smu, report);
  if (status != PspStatus::Ok) [[unlikely]] return status;
  report->smu_loaded = true;
  return PspStatus::Ok;
}

PspStatus AmdFwPspLoader::load_non_psp(const PspLoadInputs& inputs, const PspLoadOptions& options, PspLoadReport* report) {
  const PspTraits& traits = psp_.traits();
  // The images by ID (each at most once).
  const PspUcode* by_id[kUcodeIdCount] = {};
  for (const PspUcode& ucode : inputs.ucodes) {
    const uint32_t index = static_cast<uint32_t>(ucode.id);
    if (index >= kUcodeIdCount || by_id[index]) [[unlikely]] return PspStatus::BadArgument;
    by_id[index] = &ucode;
  }
  const auto present = [&](UcodeId id) {
    const PspUcode* u = by_id[static_cast<uint32_t>(id)];
    return u && u->size != 0 && !options.skip.has(id);
  };
  const bool centralised = traits.centralised_pmfw && !sriov_;

  // The SMU first with autoload, unless the PMFW is centralised (then step 8 loaded it).
  if (traits.rlc_autoload && !centralised && present(UcodeId::Smc)) {
    const PspStatus smu = load_smu(*by_id[static_cast<uint32_t>(UcodeId::Smc)], options, report);
    if (smu != PspStatus::Ok) [[unlikely]] return smu;
  }

  // Then the P2S table, with the 13.0.6 / 13.0.14 sOS gate.
  if (present(UcodeId::P2sTable) && !options.runtime_pm_baco && !sriov_) {
    bool gated = false;
    if (mp0_.is(13, 0, 6) || mp0_.is(13, 0, 14)) gated = report->sos_version < (options.apu ? 0x0036013Du : 0x0036003Cu);
    if (!gated) {
      const PspStatus p2s = load_ucode(*by_id[static_cast<uint32_t>(UcodeId::P2sTable)], report);
      if (p2s != PspStatus::Ok) [[unlikely]] return p2s;
    }
  }

  // The v3.1 SMU reload quirk: the PMFW still runs, the image is not loaded again.
  bool smu_running = false;
  const bool reload_quirk = traits.variant == PspVariant::V3_1 && psp_.smu_firmware_running(&smu_running) && smu_running;
  const UcodeId autoload_after = sriov_ ? options.sriov_autoload_id : UcodeId::RlcG;

  for (uint32_t index = 0; index < kUcodeIdCount; ++index) {
    const UcodeId id = static_cast<UcodeId>(index);
    if (!present(id) || id == UcodeId::P2sTable) continue;
    const PspUcode& ucode = *by_id[index];
    if (id == UcodeId::Smc) {
      if (reload_quirk || traits.rlc_autoload || centralised) continue;
      const PspStatus smu = load_smu(ucode, options, report);
      if (smu != PspStatus::Ok) [[unlikely]] return smu;
      continue;
    }
    if (traits.rlc_autoload && (id == UcodeId::CpMec1Jt || id == UcodeId::CpMec2Jt)) continue;
    if (one_sdma_image(mp0_) && sdma_instance_above_zero(id)) continue;
    if (mp0_.is(15, 0, 8) && (id == UcodeId::ImuI || id == UcodeId::ImuD)) continue;
    const PspStatus status = load_ucode(ucode, report);
    if (status != PspStatus::Ok) [[unlikely]] return status;
    if (traits.rlc_autoload && id == autoload_after) {
      report->failed_step = PspLoadStep::Autoload;
      PspResponse response;
      const PspStatus started = soft(psp_.autoload_rlc(&response), response, PspCommand::AutoloadRlc, report);
      if (started != PspStatus::Ok) [[unlikely]] return started;
      report->autoload_started = true;
      report->failed_step = PspLoadStep::IpFirmware;
    }
  }
  return PspStatus::Ok;
}

void AmdFwPspLoader::start_ta(TaImage ta, ConstByteView image, PspLoadReport* report) {
  const uint32_t index = static_cast<uint32_t>(ta);
  GpuBuffer& shared = ta_shared_[index];
  if (!shared.valid() && !device_.allocate(kTaSharedBytes, kPage, Placement::VramOrGtt, &shared)) [[unlikely]] {
    report->tas_failed |= ta_bit(ta);
    return;
  }
  shared.cpu.fill(0);
  device_.hdp_flush();
  uint32_t session = 0;
  PspResponse response;
  const PspStatus loaded = soft(psp_.load_ta(image, shared, false, &session, &response), response, PspCommand::LoadTa, report);
  if (loaded != PspStatus::Ok) [[unlikely]] {
    report->tas_failed |= ta_bit(ta);
    return;
  }
  if (!hooks_.ta_started(ta, session, shared)) [[unlikely]] {
    (void)psp_.unload_ta(session);   // the TA did not start; whether the unload is answered changes nothing for the caller
    report->tas_failed |= ta_bit(ta);
    return;
  }
  sessions_[index] = session;
  running_tas_ |= ta_bit(ta);
}

PspStatus AmdFwPspLoader::suspend() {
  if (!psp_.ring_ready()) [[unlikely]] return PspStatus::NoRing;
  // The TAs (XGMI first, then step 14's), then the ASD. A non-zero answer is a warning; a PSP that does not answer stops the suspend.
  constexpr TaImage kOrder[] = {TaImage::Xgmi, TaImage::Ras, TaImage::Hdcp, TaImage::Dtm, TaImage::Rap, TaImage::SecureDisplay};
  for (const TaImage ta : kOrder) {
    if (!(running_tas_ & ta_bit(ta))) continue;
    const PspStatus status = psp_.unload_ta(sessions_[static_cast<uint32_t>(ta)]);
    if (status != PspStatus::Ok && status != PspStatus::CommandFailed) [[unlikely]] return status;
    running_tas_ = static_cast<uint8_t>(running_tas_ & ~ta_bit(ta));
  }
  if (asd_running_) {
    const PspStatus status = psp_.unload_ta(asd_session_);
    if (status != PspStatus::Ok && status != PspStatus::CommandFailed) [[unlikely]] return status;
    asd_running_ = false;
  }
  if (!tmr_setup_skipped(mp0_, psp_.traits(), sriov_)) {
    const PspStatus status = psp_.destroy_tmr();
    if (status != PspStatus::Ok && status != PspStatus::CommandFailed) [[unlikely]] return status;
  }
  if (psp_.traits().variant == PspVariant::V15_0_8) {
    const PspStatus status = psp_.interrupt_disable();
    if (status != PspStatus::Ok) [[unlikely]] return status;
  }
  return psp_.ring_destroy();
}

}  // namespace hardware::amd_fw
