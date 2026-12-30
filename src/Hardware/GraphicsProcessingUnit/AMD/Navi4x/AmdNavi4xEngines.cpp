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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xImu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"

namespace hardware::amd_navi4x {

// The graphics-core files of the direct and backdoor paths (the PSP path keeps them in a PspFileSet), and the parsed images of either.
struct AmdNavi4xEngines::Gc12Files {
  explicit Gc12Files(allocators::IAllocator& allocator)
      : pfp(allocator), me(allocator), mec(allocator), rlc(allocator), imu(allocator), sdma(allocator), mes(allocator), mes1(allocator),
        toc(allocator) {}
  ByteBuffer pfp, me, mec, rlc, imu, sdma, mes, mes1, toc;
  Rs64Image pfp_image, me_image, mec_image;
  RlcImage rlc_image;
  ImuImage imu_image;
  SdmaImage sdma_image;
  MesImage mes_image[kMesPipes];
};

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

bool power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

}  // namespace

const char* firmware_load_name(FirmwareLoad load) {
  switch (load) {
    case FirmwareLoad::kPsp: return "PSP";
    case FirmwareLoad::kBackdoor: return "RLC backdoor autoload";
    case FirmwareLoad::kDirect: return "direct";
  }
  return "?";
}

const char* engine_step_name(EngineStep step) {
  switch (step) {
    case EngineStep::kNone: return "running";
    case EngineStep::kConfig: return "bad configuration";
    case EngineStep::kNoFirmware: return "no firmware";
    case EngineStep::kBadFirmware: return "bad firmware";
    case EngineStep::kCommon: return "common set-up";
    case EngineStep::kMemory: return "memory controller";
    case EngineStep::kInterrupts: return "interrupt handler";
    case EngineStep::kPsp: return "PSP";
    case EngineStep::kSmu: return "SMU";
    case EngineStep::kImu: return "IMU";
    case EngineStep::kAutoload: return "RLC autoload";
    case EngineStep::kGfxLoad: return "graphics firmware load";
    case EngineStep::kAutoloadWait: return "autoload did not finish";
    case EngineStep::kTopology: return "topology";
    case EngineStep::kGfxhub: return "GFXHUB flush";
    case EngineStep::kRlc: return "RLC";
    case EngineStep::kCp: return "command processor";
    case EngineStep::kMes: return "MES";
    case EngineStep::kKernelRings: return "kernel rings";
    case EngineStep::kRingTest: return "ring test";
    case EngineStep::kSdmaLoad: return "SDMA firmware load";
    case EngineStep::kSdma: return "SDMA";
    case EngineStep::kClockGating: return "clock gating";
    case EngineStep::kOutOfMemory: return "out of memory";
    case EngineStep::kResetNeeded: return "reset needed";
    case EngineStep::kNotReady: return "not ready";
    case EngineStep::kSuspend: return "suspend refused";
  }
  return "failed";
}

AmdNavi4xEngines::AmdNavi4xEngines(AmdNavi4xMmio& mmio, amd_core::AmdCoreMmio& core, driver::IRegisterSpace& doorbells,
                                   driver::IRegisterSpace& aperture, allocators::IAllocator& allocator, IIhBusMaster& bus)
    : mmio_(mmio),
      core_(core),
      doorbells_(doorbells),
      aperture_(aperture),
      allocator_(allocator),
      vram_access_(core, &aperture, 0),
      hdp_(hdp_remap(mmio, 4096, false)),
      memory_(mmio, aperture, allocator, hdp_, false),
      ih_(mmio, allocator, &doorbells, bus, memory_.hub(Hub::kGfx), memory_.hub(Hub::kMm)),
      banks_(mmio),
      gfx_index_(mmio),
      safe_mode_(mmio),
      lsdma_(mmio, amd_core::IpVersion{}),
      athub_(mmio),
      gart_saved_(allocator),
      video_file_(allocator),
      recovery_(cs_, static_cast<IAmdNavi4xRingRecoveryHost&>(*this)),
      cs_(allocator, mmio, memory_.tlb(), mmio.time(), static_cast<IAmdNavi4xCsHost&>(*this)) {
  memory_.tlb().set_gfxoff(&gfxoff_);   // 15.2: a direct GFXHUB flush keeps the core on
}

AmdNavi4xCpRing* AmdNavi4xEngines::compute_ring(uint32_t index) const {
  return index < compute_count_ && compute_[index] ? compute_[index].get() : nullptr;
}

AmdNavi4xSdmaRing* AmdNavi4xEngines::sdma_ring(uint32_t engine) const {
  return engine < kSdmaEngines && sdma_[engine] ? sdma_[engine].get() : nullptr;
}

bool AmdNavi4xEngines::attach_interrupts(driver::IInterruptLines& lines, uint32_t line) {
  if (!running_ || lines_ != nullptr) [[unlikely]] return false;
  if (!ih_.attach(lines, line)) return false;   // no way to deliver it: polling stays
  lines_ = &lines;
  return true;
}

EngineEvents AmdNavi4xEngines::events() const {
  EngineEvents e;
  e.end_of_pipe = __atomic_load_n(&end_of_pipe_, __ATOMIC_RELAXED);
  e.unmatched_end_of_pipe = __atomic_load_n(&unmatched_, __ATOMIC_RELAXED);
  e.queue_errors = __atomic_load_n(&queue_errors_, __ATOMIC_RELAXED);
  e.sdma_traps = __atomic_load_n(&sdma_traps_, __ATOMIC_RELAXED);
  e.user_fences = __atomic_load_n(&user_fences_, __ATOMIC_RELAXED);
  e.vm_faults = __atomic_load_n(&vm_faults_, __ATOMIC_RELAXED);
  e.ras = __atomic_load_n(&ras_, __ATOMIC_RELAXED);
  e.ecc_queries = __atomic_load_n(&ecc_queries_, __ATOMIC_RELAXED);
  e.fatal_events = athub_.events();
  e.ring_reset_failed = __atomic_load_n(&ring_reset_failed_, __ATOMIC_ACQUIRE);
  e.reset_requested = athub_.fatal() || e.ring_reset_failed;
  e.queue_recoveries = recovery_.queue_recoveries();
  e.pipe_recoveries = recovery_.pipe_recoveries();
  return e;
}

UcodeContext AmdNavi4xEngines::ucode_context() {
  return UcodeContext{mmio_, banks_, memory_.vram(), aperture_, memory_.plan(), hdp_};
}

CpRingContext AmdNavi4xEngines::ring_context() {
  CpRingContext c;
  c.mmio = &mmio_;
  c.core = &core_;
  c.allocator = &allocator_;
  c.gart = &memory_.gart();
  c.writeback = writeback_ ? writeback_->get() : nullptr;
  c.doorbells = &doorbells_;
  return c;
}

EngineStep AmdNavi4xEngines::fail(EngineStep step, EngineReport& r) {
  stop();
  r.step = step;
  return step;
}

// --- 14.3: the interrupt sink ----------------------------------------------------------------------------------------------------------------

void AmdNavi4xEngines::end_of_pipe(const IrqDecoded& irq, const amd_core::IvEntry&) {
  __atomic_fetch_add(&end_of_pipe_, 1, __ATOMIC_RELAXED);
  AmdNavi4xCpRing* ring = nullptr;
  if (irq.me == kMeGfx && irq.pipe == 0 && irq.queue == 0) {
    ring = gfx_ring();
  } else if (irq.me == kMeMec) {
    for (uint32_t i = 0; i < compute_count_; ++i) {
      if (compute_ring_pipe(i) == irq.pipe && compute_ring_queue(i) == irq.queue) ring = compute_ring(i);
    }
  }
  // A user queue's end of pipe (or a ring not up any more) has no kernel fence to complete.
  if (ring == nullptr || ring->fences() == nullptr) {
    __atomic_fetch_add(&unmatched_, 1, __ATOMIC_RELAXED);
    return;
  }
  (void)ring->fences()->process();
}

void AmdNavi4xEngines::queue_error(const IrqDecoded&, const amd_core::IvEntry&) { __atomic_fetch_add(&queue_errors_, 1, __ATOMIC_RELAXED); }
// The SDMA kernel rings are waited on by polling their write-back fences (AmdNavi4xSdmaRing); the trap only counts.
void AmdNavi4xEngines::sdma_trap(const IrqDecoded&) { __atomic_fetch_add(&sdma_traps_, 1, __ATOMIC_RELAXED); }
void AmdNavi4xEngines::sdma_user_fence(const IrqDecoded&) { __atomic_fetch_add(&user_fences_, 1, __ATOMIC_RELAXED); }
void AmdNavi4xEngines::vm_fault(const VmFaultReport&) { __atomic_fetch_add(&vm_faults_, 1, __ATOMIC_RELAXED); }
// 15.8: the DF ECC interrupt runs the UMC query; the ATHUB event's handler does nothing (its status is checked after each pass).
void AmdNavi4xEngines::ras(const amd_core::IvEntry& iv) {
  __atomic_fetch_add(&ras_, 1, __ATOMIC_RELAXED);
  if (iv.client != ih_client::kDf || iv.source != ih_source::kEcc || !umc_) return;
  (void)umc_->query();
  __atomic_fetch_add(&ecc_queries_, 1, __ATOMIC_RELAXED);
}

void AmdNavi4xEngines::ring_pass_done() { (void)athub_.check(); }

void AmdNavi4xEngines::video(const amd_core::IvEntry& iv) {
  AmdNavi4xVideo* v = video_ ? video_.get() : nullptr;
  if (v != nullptr) (void)v->handle_interrupt(iv);   // not running: ignored (handle_interrupt checks)
}

// --- 18 step 15: the video engines' host --------------------------------------------------------------------------------------------------------

amd_fw::SmuStatus AmdNavi4xEngines::video_power(VideoPower which, uint32_t instance) {
  AmdNavi4xSmu* s = smu();
  amd_fw::AmdFwSmuControl* control = s ? s->control() : nullptr;
  if (control == nullptr) return amd_fw::SmuStatus::NotSupported;
  using amd_fw::swsmu::Message;
  const Message message = which == VideoPower::kVcnUp     ? Message::PowerUpVcn
                          : which == VideoPower::kVcnDown ? Message::PowerDownVcn
                          : which == VideoPower::kJpegUp  ? Message::PowerUpJpeg
                                                          : Message::PowerDownJpeg;
  // The argument names the instance in bits 31:16 (status file: not in the document; 0 for instance 0, the only one Navi 4x lists).
  return control->mailbox().send(message, instance << 16);
}

bool AmdNavi4xEngines::allocate_vcpu(uint64_t bytes, amd_fw::GpuBuffer* out) {
  return ensure_fw_device() && fw_device_->allocate(bytes, 4096, amd_fw::Placement::Gtt, out);
}

void AmdNavi4xEngines::release_vcpu(amd_fw::GpuBuffer& buffer) {
  if (fw_device_) fw_device_->release(buffer);
}

void AmdNavi4xEngines::set_video_client(IAmdNavi4xVideoClient* client) {
  video_client_ = client;
  if (video_) video_->set_client(client, client ? static_cast<IAmdNavi4xVideoWork*>(this) : nullptr);
}

// H6b: the sessions' work memory in CPU-visible video memory (below the plan's visible limit, which the GART table closes at the top), at
// MC address vram_start + offset and CPU physical address BAR 0 + offset. Asked for by the client in video_up() (the bring-up, before
// running() turns true); suspend and stop take it back through the client's video_down() before the VRAM allocator forgets everything.
bool AmdNavi4xEngines::allocate_video_work(uint64_t bytes, VideoWorkMemory* out) {
  *out = VideoWorkMemory();
  if (inputs_.video_mapper == nullptr || bytes == 0 || bytes % kVideoWorkAlignment != 0) [[unlikely]] return false;
  const MemoryPlan& plan = memory_.plan();
  const Optional<uint64_t> offset = memory_.vram().allocate(bytes, kVideoWorkAlignment);
  if (!offset.has_value()) [[unlikely]] return false;
  const uint64_t o = offset.value();
  if (o > plan.visible_bytes || bytes > plan.visible_bytes - o || inputs_.aperture_physical > UINT64_MAX - o - bytes ||
      plan.mc.vram_start > UINT64_MAX - o - bytes) [[unlikely]] {
    (void)memory_.vram().release(o);
    return false;
  }
  out->mapper = inputs_.video_mapper;
  out->gpu = plan.mc.vram_start + o;
  out->physical = inputs_.aperture_physical + o;
  out->bytes = bytes;
  out->vram_offset = o;
  __atomic_fetch_add(&video_work_bytes_, bytes, __ATOMIC_RELAXED);
  return true;
}

void AmdNavi4xEngines::release_video_work(VideoWorkMemory& memory) {
  if (!memory.valid()) return;
  (void)memory_.vram().release(memory.vram_offset);
  __atomic_fetch_sub(&video_work_bytes_, memory.bytes, __ATOMIC_RELAXED);
  memory = VideoWorkMemory();
}

amd_video::AmdVideoPsp* AmdNavi4xEngines::video_psp() {
  // The SRAM images of the DPG starts are replayed by the security OS: only while it runs (the PSP load path). The direct and backdoor
  // paths start no PSP, so the DPG writes go through the LMA window there.
  return psp_ && psp_->running() ? static_cast<amd_video::AmdVideoPsp*>(psp_.get()) : nullptr;
}

void AmdNavi4xEngines::read_video_firmware(driver::IFirmwareSource& firmware) {
  video_report_ = VideoReport();
  video_report_.step = VideoStep::kAbsent;
  FirmwareName name;
  // Optional (8.1): without the file the GPU runs without video.
  if (!firmware_name(inputs_.firmware, Image::kVcn, &name) || !firmware.read(name.view(), video_file_)) return;
  video_ = UniquePointer<AmdNavi4xVideo>::make(allocator_, mmio_, doorbells_, allocator_, static_cast<IAmdNavi4xVideoHost&>(*this));
  if (!video_) [[unlikely]] {
    video_report_.step = VideoStep::kOutOfMemory;
    return;
  }
  if (video_->set_firmware(video_file_.view(), &video_report_) != VideoStep::kNone) [[unlikely]] {
    video_.reset();
    return;
  }
  video_->set_client(video_client_, video_client_ ? static_cast<IAmdNavi4xVideoWork*>(this) : nullptr);
}

VideoInputs AmdNavi4xEngines::video_inputs() {
  VideoInputs v;
  const amd_core::DiscoveryTable* table = inputs_.table;
  for (uint32_t i = 0; table != nullptr && i < kMaxVcnInstances; ++i) {
    const amd_core::IpEntry* entry = table->find(amd_core::Ip::kVcn, i);
    if (entry == nullptr) continue;
    if (i == 0) v.vcn = amd_video::IpVersion{entry->version.major, entry->version.minor, entry->version.revision};
    VideoInstanceInput& in = v.instance[i];
    in.present = ((inputs_.vcn_harvest >> i) & 1) == 0;
    in.base_count = entry->base_count < kVcnSegments ? entry->base_count : kVcnSegments;
    for (uint32_t b = 0; b < in.base_count; ++b) in.bases[b] = entry->base[b];
    // VCN_INFO's codec fuses, matched by instance number (the bits are those of amd_video::kCodecDisable*).
    for (uint32_t k = 0; table->vcn.present && k < table->vcn.instances && k < 4; ++k) {
      if (table->vcn.instance[k].number == i) in.codec_disable = table->vcn.instance[k].fuse & 0xF;
    }
  }
  v.gb_addr_config = mmio_.read(reg::kGbAddrConfig);
  const MemoryPlan& plan = memory_.plan();
  v.agp_identity = plan.agp_identity();
  v.agp_end = plan.mc.agp_end;
  v.psp_load = config_.load == FirmwareLoad::kPsp;
  if (v.psp_load && psp_) v.psp_tmr = psp_->last_load().tmr_address[static_cast<uint32_t>(amd_fw::UcodeId::Vcn)];
  // 13.1: VCN uses dynamic power gating on both chips, JPEG on Navi 48 (GC 12.0.1) only.
  v.vcn_dpg = true;
  v.jpeg_dpg = inputs_.gc.major == 12 && inputs_.gc.minor == 0 && inputs_.gc.revision == 1;
  return v;
}

void AmdNavi4xEngines::video_up(bool resume) {
  if (!video_) return;   // no file (kAbsent) or a bad one (kBadFirmware): video_report_ already says so
  const VideoInputs v = video_inputs();
  if (resume && video_->suspended()) {
    (void)video_->resume(&video_report_, &v);
  } else if (!resume) {
    (void)video_->start(v, &video_report_);
  }
}

// --- 15.8 ---------------------------------------------------------------------------------------------------------------------------------------

void AmdNavi4xEngines::ras_up() {
  if (!config_.ras || !ras_supported(inputs_.mp0, false)) return;
  if (inputs_.table != nullptr && !umc_) {
    UmcLayout layout;
    if (umc_layout(*inputs_.table, &layout) == UmcStatus::kOk) umc_ = UniquePointer<AmdNavi4xUmc>::make(allocator_, mmio_, layout);
  }
  if (umc_) umc_->init();   // (out of memory: no counters, as on a part without UMC entries)
  if (config_.ras_df) athub_.enable(true);
}

void AmdNavi4xEngines::ras_down() {
  if (athub_.enabled()) athub_.enable(false);
}

// --- firmware ----------------------------------------------------------------------------------------------------------------------------------

EngineStep AmdNavi4xEngines::read_firmware(driver::IFirmwareSource& firmware, EngineReport& r) {
  const FirmwareTarget& target = inputs_.firmware;
  auto missing = [&](Image image) {
    r.image = image;
    if (!firmware_name(target, image, &r.name)) r.name.clear();
    return fail(EngineStep::kNoFirmware, r);
  };
  if (config_.load == FirmwareLoad::kPsp) {
    // The unified MES image when it is there (8.1 "used when enabled"), else the two separate images.
    psp_files_ = UniquePointer<PspFileSet>::make(allocator_, allocator_);
    if (!psp_files_) [[unlikely]] return fail(EngineStep::kOutOfMemory, r);
    Image absent = Image::kPfp;
    unified_mes_ = true;
    if (!psp_files_->read(firmware, target, true, &absent)) {
      if (absent != Image::kUniMes) return missing(absent);
      unified_mes_ = false;
      if (!psp_files_->read(firmware, target, false, &absent)) return missing(absent);
    }
    read_video_firmware(firmware);
    return EngineStep::kNone;
  }
  files_ = UniquePointer<Gc12Files>::make(allocator_, allocator_);
  if (!files_) [[unlikely]] return fail(EngineStep::kOutOfMemory, r);
  Gc12Files& f = *files_;
  auto read = [&](Image image, ByteBuffer& into) {
    FirmwareName name;
    return firmware_name(target, image, &name) && firmware.read(name.view(), into);
  };
  struct Wanted {
    Image image;
    ByteBuffer* into;
  };
  const Wanted wanted[] = {{Image::kPfp, &f.pfp}, {Image::kMe, &f.me}, {Image::kMec, &f.mec}, {Image::kRlc, &f.rlc},
                           {Image::kImu, &f.imu}, {Image::kSdma, &f.sdma}};
  for (const Wanted& w : wanted) {
    if (!read(w.image, *w.into)) return missing(w.image);
  }
  unified_mes_ = read(Image::kUniMes, f.mes);
  if (!unified_mes_) {
    if (!read(Image::kMes, f.mes)) return missing(Image::kMes);
    if (!read(Image::kMes1, f.mes1)) return missing(Image::kMes1);
  }
  if (config_.load == FirmwareLoad::kBackdoor && !read(Image::kToc, f.toc)) return missing(Image::kToc);
  read_video_firmware(firmware);
  return EngineStep::kNone;
}

EngineStep AmdNavi4xEngines::parse_firmware(EngineReport& r) {
  if (!files_) {
    files_ = UniquePointer<Gc12Files>::make(allocator_, allocator_);
    if (!files_) [[unlikely]] return fail(EngineStep::kOutOfMemory, r);
  }
  Gc12Files& f = *files_;
  ConstByteView pfp = f.pfp.view(), me = f.me.view(), mec = f.mec.view(), rlc = f.rlc.view(), imu = f.imu.view(), sdma = f.sdma.view(),
                mes = f.mes.view(), mes1 = f.mes1.view();
  if (psp_files_) {
    const PspFiles v = psp_files_->views();
    pfp = v.pfp, me = v.me, mec = v.mec, rlc = v.rlc, imu = v.imu, sdma = v.sdma, mes = v.mes, mes1 = v.mes1;
  }
  auto bad = [&](Image image) {
    r.image = image;
    return fail(EngineStep::kBadFirmware, r);
  };
  if (parse_rs64(pfp, &f.pfp_image) != HeaderError::None) [[unlikely]] return bad(Image::kPfp);
  if (parse_rs64(me, &f.me_image) != HeaderError::None) [[unlikely]] return bad(Image::kMe);
  if (parse_rs64(mec, &f.mec_image) != HeaderError::None) [[unlikely]] return bad(Image::kMec);
  if (parse_rlc(rlc, &f.rlc_image) != HeaderError::None) [[unlikely]] return bad(Image::kRlc);
  if (parse_imu(imu, &f.imu_image) != HeaderError::None) [[unlikely]] return bad(Image::kImu);
  if (parse_sdma(sdma, &f.sdma_image) != HeaderError::None) [[unlikely]] return bad(Image::kSdma);
  if (parse_mes(mes, &f.mes_image[kMesPipeScheduler]) != HeaderError::None) [[unlikely]] {
    return bad(unified_mes_ ? Image::kUniMes : Image::kMes);
  }
  if (unified_mes_) {
    f.mes_image[kMesPipeKiq] = f.mes_image[kMesPipeScheduler];
  } else if (parse_mes(mes1, &f.mes_image[kMesPipeKiq]) != HeaderError::None) [[unlikely]] {
    return bad(Image::kMes1);
  }
  versions_.pfp = f.pfp_image.header.ucode_version;
  versions_.me = f.me_image.header.ucode_version;
  versions_.mec = f.mec_image.header.ucode_version;
  versions_.rlc = f.rlc_image.header.ucode_version;
  versions_.imu = f.imu_image.version;
  versions_.sdma = f.sdma_image.header.ucode_version;
  versions_.pfp_feature = f.pfp_image.feature_version;
  versions_.me_feature = f.me_image.feature_version;
  versions_.mec_feature = f.mec_image.feature_version;
  versions_.rlc_feature = f.rlc_image.feature_version;
  versions_.sdma_feature = f.sdma_image.feature_version;
  versions_.rlc_srlc = f.rlc_image.save_restore_cntl.version;
  versions_.rlc_srlc_feature = f.rlc_image.save_restore_cntl.feature_version;
  versions_.rlc_srlg = f.rlc_image.save_restore_gpm.version;
  versions_.rlc_srlg_feature = f.rlc_image.save_restore_gpm.feature_version;
  versions_.rlc_srls = f.rlc_image.save_restore_srm.version;
  versions_.rlc_srls_feature = f.rlc_image.save_restore_srm.feature_version;
  for (uint32_t pipe = 0; pipe < kMesPipes; ++pipe) {
    versions_.mes[pipe] = f.mes_image[pipe].code_version;
    versions_.mes_feature[pipe] = f.mes_image[pipe].data_version;
  }
  return EngineStep::kNone;
}

// --- 7.2 step 1, section 4 -------------------------------------------------------------------------------------------------------------------

EngineStep AmdNavi4xEngines::common_up(EngineReport& r) {
  // 15.3 (every Navi 4x is a discrete card). False only without a PCIE block, where ASPM stays as the firmware set it.
  (void)program_aspm(mmio_, inputs_.pcie);
  clear_no_soft_reset_strap(mmio_);
  program_hdp_remap(mmio_, hdp_);
  if (!set_doorbell_aperture(mmio_, true)) [[unlikely]] return fail(EngineStep::kCommon, r);
  common_ = true;
  return EngineStep::kNone;
}

void AmdNavi4xEngines::common_down() {
  if (selfring_) set_selfring_aperture(mmio_, false, inputs_.doorbell_bus);
  selfring_ = false;
  if (common_) (void)set_doorbell_aperture(mmio_, false);
  common_ = false;
}

// --- 7.2 step 4, 8.2 ---------------------------------------------------------------------------------------------------------------------------

bool AmdNavi4xEngines::ensure_fw_device() {
  if (fw_device_) return true;
  FwSegments segments = fw_segments(mmio_.bases());
  if (inputs_.table) fw_segments_add_discovery(segments, *inputs_.table);
  fw_device_ = UniquePointer<AmdNavi4xFwDevice>::make(allocator_, mmio_, allocator_, memory_.gart(), hdp_, segments, inputs_.vram_bytes);
  return static_cast<bool>(fw_device_);
}

EngineStep AmdNavi4xEngines::psp_up(bool resume, EngineReport& r, bool from_baco) {
  if (!psp_) {
    if (ensure_fw_device()) psp_ = UniquePointer<AmdNavi4xPsp>::make(allocator_, *fw_device_, allocator_, mmio_.time());
    if (!psp_) [[unlikely]] return fail(EngineStep::kOutOfMemory, r);
  }
  PspStartConfig c;
  c.mp0 = inputs_.mp0;
  c.unified_mes = unified_mes_;
  c.display_hardware = config_.display_hardware;
  c.resume = resume;
  c.runtime_pm_baco = from_baco;   // the PMFW kept running through BACO: its image is not loaded again
  // 15.8: with RAS active (ras_up() made the UMC counters) the RAS TA runs too, covering UMC and, with ras_df, DF.
  c.ras = inputs_.ras_ta;
  c.ras.enabled = umc_ != nullptr;
  c.ras.df = config_.ras_df;
  const uint32_t instances = umc_ ? umc_->layout().instances : 0;
  c.ras.active_umc_mask = instances >= 64 ? ~uint64_t{0} : (uint64_t{1} << instances) - 1;
  c.training.enabled = inputs_.memory_training;
  c.training.area_offset = inputs_.training_area.offset;
  c.training.vram = &vram_access_;
  // 18 step 15: the VCN microcode goes to the PSP with the other images (AMDGPU_UCODE_ID_VCN).
  PspPlanImage video_image;
  if (video_ && video_->has_firmware()) {
    video_image.id = amd_fw::UcodeId::Vcn;
    video_image.bytes = video_->psp_image();
    c.extra = ArrayView<const PspPlanImage>(&video_image, 1);
  }
  PspBootReport report;
  r.psp = psp_->start(psp_files_->views(), c, &report);
  r.psp_load = report.load.failed_step;
  r.training_operations = report.training_operations;
  r.training_step = report.training_step;
  if (r.psp != PspBootError::kNone) [[unlikely]] {
    if (r.psp == PspBootError::kBadFile) r.image = report.file;
    return fail(EngineStep::kPsp, r);
  }
  return EngineStep::kNone;
}

// --- 7.2 step 5 ---------------------------------------------------------------------------------------------------------------------------------

EngineStep AmdNavi4xEngines::smu_up(bool resume, EngineReport& r) {
  if (!smu_) {
    if (ensure_fw_device())
      smu_device_ = UniquePointer<AmdNavi4xSmuDevice>::make(allocator_, *fw_device_, memory_.vram(), aperture_, memory_.plan(), allocator_);
    if (smu_device_) smu_ = UniquePointer<AmdNavi4xSmu>::make(allocator_, *smu_device_, allocator_, mmio_.time());
    if (!smu_) [[unlikely]] return fail(EngineStep::kOutOfMemory, r);
  }
  SmuStartReport report;
  if (resume) {
    r.smu = smu_->resume(&report);
  } else {
    IpVersion thm;
    const amd_core::IpEntry* entry = inputs_.table ? inputs_.table->find(amd_core::Ip::kThm, 0) : nullptr;
    if (entry) thm = entry->version;
    SmuConfig c;
    c.psp_loaded = config_.load == FirmwareLoad::kPsp;
    c.scpm = config_.scpm;
    c.display_driver = config_.display_hardware;
    for (uint32_t i = 0; i < kDpmClocks; ++i) c.boot_mhz[i] = inputs_.boot_mhz[i];
    r.smu = smu_->start(inputs_.firmware.mp1, thm, c, &report);
  }
  r.smu_status = report.smu;
  r.smu_start = report.start.failed_step;
  if (r.smu != SmuStep::kNone) [[unlikely]] return fail(EngineStep::kSmu, r);
  return EngineStep::kNone;
}

void AmdNavi4xEngines::smu_down() {
  if (smu_) smu_->stop();
}

// --- 7.3 -----------------------------------------------------------------------------------------------------------------------------------------

EngineStep AmdNavi4xEngines::gfx_up(bool resume, EngineReport& r) {
  Gc12Files& f = *files_;
  UcodeContext context = ucode_context();
  const MemoryPlan& plan = memory_.plan();
  gfx_started_ = true;   // from here the engines may run: stop() halts them

  // Step 1.
  if (config_.load == FirmwareLoad::kBackdoor) {
    if (!program_imu_rlc_ram(mmio_, plan.mc.vram_start, plan.mc.vram_end)) [[unlikely]] return fail(EngineStep::kImu, r);
    if (!autoload_.built()) {
      AutoloadImages images;
      images.pfp = &f.pfp_image;
      images.me = &f.me_image;
      images.mec = &f.mec_image;
      images.rlc = &f.rlc_image;
      images.sdma = &f.sdma_image;
      images.mes[0] = &f.mes_image[kMesPipeScheduler];
      images.mes[1] = &f.mes_image[kMesPipeKiq];
      r.ucode = autoload_.build(context, f.toc.view(), images);
      if (r.ucode != UcodeStatus::kOk) [[unlikely]] return fail(EngineStep::kAutoload, r);
    }
    r.ucode = autoload_.program_bootloader(mmio_);
    // 8.4 step 5 (with DPM the IMU runs in the debug mode of discrete cards, 16.3).
    if (r.ucode == UcodeStatus::kOk) r.ucode = autoload_.start(mmio_, config_.dpm, &f.imu_image, true);
    if (r.ucode != UcodeStatus::kOk) [[unlikely]] return fail(EngineStep::kAutoload, r);
  } else if (config_.load == FirmwareLoad::kDirect) {
    imu_load(mmio_, f.imu_image);
    imu_setup(mmio_, true);   // 16.3: the IMU runs in debug mode on discrete cards (8.3 step 2)
    if (!imu_start(mmio_)) [[unlikely]] return fail(EngineStep::kImu, r);
    disable_gpa_mode(mmio_);
  }
  // Step 2.
  if (config_.load != FirmwareLoad::kDirect && !wait_autoload_complete(mmio_)) [[unlikely]] return fail(EngineStep::kAutoloadWait, r);
  // Step 3.
  GoldenContext golden;
  golden.silicon_revision = inputs_.silicon_revision;
  golden.emulation = config_.emulation;
  (void)apply_golden(mmio_, golden);
  // Step 4 (7.6).
  TopologyLimits limits;
  limits.shader_engines = inputs_.gc_info.num_se;
  limits.arrays_per_engine = inputs_.gc_info.num_sa_per_se;
  limits.max_cu_per_array = inputs_.gc_info.max_cu_per_sa;
  limits.rb_per_engine = inputs_.gc_info.num_rb_per_se;
  if (!read_topology(mmio_, gfx_index_, limits, &topology_)) [[unlikely]] return fail(EngineStep::kTopology, r);
  // Step 5.
  if (config_.load != FirmwareLoad::kDirect) {
    program_rs64_start(mmio_, banks_, Rs64Engine::kPfp, f.pfp_image.start_address);
    program_rs64_start(mmio_, banks_, Rs64Engine::kMe, f.me_image.start_address);
    program_rs64_start(mmio_, banks_, Rs64Engine::kMec, f.mec_image.start_address, kMaxMecPipes);
  }
  // Step 6: both hubs were enabled with the memory controller (7.2 step 2); the core is powered now, so its TLB is flushed.
  memory_.tlb().set_gfx_powered(true);
  if (memory_.tlb().flush(Hub::kGfx, 0) != HubStatus::kOk) [[unlikely]] return fail(EngineStep::kGfxhub, r);
  // Step 7: the constants (the engines never run on a virtual function: the device stops at identification, 15.9), then SH_MEM.
  program_gfx_constants(mmio_, false, kGcLimits.gfx_pipes_used == 1);
  program_sh_mem(mmio_, banks_, 8);
  // Step 8.
  s2a_program_gfx(mmio_);
  // Step 9.
  EngineStep step = rlc_up(r);
  if (step != EngineStep::kNone) [[unlikely]] return step;
  // Step 10.
  step = cp_up(resume, r);
  if (step != EngineStep::kNone) [[unlikely]] return step;
  // Step 11.
  set_cp_fault_interrupts(mmio_, true);
  return EngineStep::kNone;
}

EngineStep AmdNavi4xEngines::rlc_up(EngineReport& r) {
  const bool direct = config_.load == FirmwareLoad::kDirect;
  // When the PSP (or the autoload) started the RLC it keeps running: steps 4 and 5 only.
  if (direct) {
    rlc_stop(mmio_);
    rlc_prepare(mmio_);
    rlc_direct_load(mmio_, files_->rlc_image);
  }
  if (!clear_state_.placed()) {
    r.memory = clear_state_.place(mmio_, memory_.vram(), aperture_, memory_.plan(), hdp_);
    if (r.memory != MemoryStatus::kOk) [[unlikely]] return fail(EngineStep::kRlc, r);
  }
  if (!clear_state_.program(mmio_)) [[unlikely]] return fail(EngineStep::kRlc, r);
  if (direct) {
    rlc_start(mmio_, gfxoff_used());
  } else {
    rlc_enable_srm(mmio_);
  }
  return EngineStep::kNone;
}

EngineStep AmdNavi4xEngines::cp_up(bool resume, EngineReport& r) {
  Gc12Files& f = *files_;
  UcodeContext context = ucode_context();
  // 7.3.2 step 1 (discrete card), step 2.
  set_gui_idle_interrupts(mmio_, false);
  if (config_.load == FirmwareLoad::kDirect && direct_.cp().count() == 0) {
    r.ucode = direct_.load_cp(context, f.pfp_image, f.me_image, f.mec_image, kMaxMecPipes);
    if (r.ucode != UcodeStatus::kOk) [[unlikely]] return fail(EngineStep::kGfxLoad, r);
  }
  // Steps 3-5.
  program_cp_doorbell_ranges(mmio_);
  if (!gfx_unhalt(mmio_)) [[unlikely]] return fail(EngineStep::kCp, r);
  mec_unhalt(mmio_);
  program_cp_constants(mmio_, kGcLimits.hw_contexts);

  // Step 6 (7.4).
  if (!writeback_) {
    writeback_ = UniquePointer<AmdNavi4xWriteback>::make(allocator_, allocator_, memory_.gart());
    if (!writeback_) [[unlikely]] return fail(EngineStep::kOutOfMemory, r);
    r.cp = writeback_->initialize();
    if (r.cp != CpStatus::kOk) [[unlikely]] return fail(EngineStep::kMes, r);
  }
  if (!mes_) {
    mes_ = UniquePointer<AmdNavi4xMes>::make(allocator_, ring_context(), banks_);
    if (!mes_) [[unlikely]] return fail(EngineStep::kOutOfMemory, r);
  }
  if (config_.load == FirmwareLoad::kDirect && direct_.mes().count() == 0) {
    r.ucode = direct_.load_mes(context, f.mes_image[kMesPipeScheduler], f.mes_image[kMesPipeKiq]);
    if (r.ucode != UcodeStatus::kOk) [[unlikely]] return fail(EngineStep::kGfxLoad, r);
  }
  MesStartConfig mes;
  mes.unified = unified_mes_;
  mes.program_start = config_.load != FirmwareLoad::kPsp;
  for (uint32_t pipe = 0; pipe < kMesPipes; ++pipe) mes.start[pipe] = f.mes_image[pipe].code_start_address;
  for (uint32_t level = 0; level < 5; ++level) mes.aggregated_doorbells[level] = amd_core::mes_aggregated_doorbell(kMesAggregatedDoorbellFirst, level);
  mes.first_compute_vmid = 8;
  mes.kernel_compute_rings = compute_count_;
  mes.emulation = config_.emulation;
  r.cp = mes_->start(mes);
  if (r.cp != CpStatus::kOk) [[unlikely]] {
    r.mes_step = mes_->failed_step();
    return fail(EngineStep::kMes, r);
  }
  mes_up_ = true;
  // 6.7 / 9.4: TLB flush requests go through the firmware from now on (MISC on the pipe amd_core routes it to; INV_TLBS when the
  // firmware offers it).
  {
    amd_core::AmdCoreMes* misc = amd_core::mes_pipe_for(amd_core::MesCommand::kMisc, unified_mes_) == amd_core::MesPipe::kKiq
                                     ? mes_->kiq()
                                     : mes_->scheduler();
    memory_.tlb().set_firmware(misc, feature_gates().mes_pasid_tlb_flush ? mes_->kiq() : nullptr);
  }
  // Steps 7 and 8.
  return kernel_rings_up(resume, r);
}

EngineStep AmdNavi4xEngines::kernel_rings_up(bool resume, EngineReport& r) {
  const CpRingContext context = ring_context();
  AmdNavi4xCpRing* rings[1 + kMaxKernelComputeRings] = {};
  if (!resume) {
    gfx_ = UniquePointer<AmdNavi4xCpRing>::make(allocator_, context, CpRingKind::kGfx, doorbell::kGfxRing0);
    if (!gfx_) [[unlikely]] return fail(EngineStep::kOutOfMemory, r);
    r.cp = gfx_->initialize(config_.gfx_ring_dwords);
    if (r.cp == CpStatus::kOk) r.cp = gfx_->build_descriptor(0);
    if (r.cp != CpStatus::kOk) [[unlikely]] return fail(EngineStep::kKernelRings, r);
    for (uint32_t i = 0; i < compute_count_; ++i) {
      compute_[i] = UniquePointer<AmdNavi4xCpRing>::make(allocator_, context, CpRingKind::kCompute, doorbell::kComputeRing0 + i);
      if (!compute_[i]) [[unlikely]] return fail(EngineStep::kOutOfMemory, r);
      r.cp = compute_[i]->initialize(config_.compute_ring_dwords);
      if (r.cp == CpStatus::kOk) r.cp = compute_[i]->build_descriptor(0);
      if (r.cp != CpStatus::kOk) [[unlikely]] return fail(EngineStep::kKernelRings, r);
    }
  }
  rings[0] = gfx_.get();
  for (uint32_t i = 0; i < compute_count_; ++i) rings[1 + i] = compute_[i].get();
  // 15.5 resume: the descriptors come back from the copies kept at the first initialisation, the rings cleared.
  if (resume) {
    for (uint32_t i = 0; i <= compute_count_; ++i) {
      r.cp = rings[i]->restore_after_reset();
      if (r.cp != CpStatus::kOk) [[unlikely]] {
        r.ring = i;
        return fail(EngineStep::kKernelRings, r);
      }
    }
  }
  // 7.3.2 step 7: ADD_QUEUE with map_legacy_kq (unified) or MAP_QUEUES on the KIQ.
  for (uint32_t i = 0; i <= compute_count_; ++i) {
    const uint32_t pipe = i == 0 ? 0 : compute_ring_pipe(i - 1), queue = i == 0 ? 0 : compute_ring_queue(i - 1);
    r.cp = mes_->map_kernel_ring(*rings[i], pipe, queue);
    if (r.cp != CpStatus::kOk) [[unlikely]] {
      r.ring = i;
      r.mes_step = "map kernel ring";
      return fail(EngineStep::kKernelRings, r);
    }
    rings_mapped_ = true;
  }
  // Step 8 (10.7).
  for (uint32_t i = 0; i <= compute_count_; ++i) {
    r.cp = rings[i]->ring_test();
    if (r.cp == CpStatus::kOk) r.cp = rings[i]->ib_test();
    if (r.cp != CpStatus::kOk) [[unlikely]] {
      r.ring = i;
      return fail(EngineStep::kRingTest, r);
    }
  }
  return EngineStep::kNone;
}

void AmdNavi4xEngines::unmap_kernel_rings() {
  if (!rings_mapped_ || !mes_ || !mes_->running()) {
    rings_mapped_ = false;
    return;
  }
  for (uint32_t i = 0; i < compute_count_; ++i) {
    if (compute_[i] && compute_[i]->initialized()) (void)mes_->unmap_kernel_ring(*compute_[i], compute_ring_pipe(i), compute_ring_queue(i));
  }
  if (gfx_ && gfx_->initialized()) (void)mes_->unmap_kernel_ring(*gfx_, 0, 0);
  rings_mapped_ = false;
}

// --- 7.5 -----------------------------------------------------------------------------------------------------------------------------------------

EngineStep AmdNavi4xEngines::sdma_up(bool resume, EngineReport& r) {
  if (config_.load == FirmwareLoad::kDirect && direct_.sdma().count() == 0) {
    UcodeContext context = ucode_context();
    r.ucode = direct_.load_sdma(context, files_->sdma_image);
    if (r.ucode != UcodeStatus::kOk) [[unlikely]] return fail(EngineStep::kSdmaLoad, r);
  }
  // Step 2: un-halt; step 3 per engine (queue 0 and its ring test); step 4 the trap (AmdNavi4xSdmaRing::start).
  for (uint32_t e = 0; e < kSdmaEngines; ++e) sdma_set_halt(mmio_, e, false);
  sdma_up_ = true;
  for (uint32_t e = 0; e < kSdmaEngines; ++e) {
    r.ring = e;
    if (!resume) {
      sdma_[e] = UniquePointer<AmdNavi4xSdmaRing>::make(allocator_, mmio_, allocator_, memory_.gart(), doorbells_, e);
      if (!sdma_[e]) [[unlikely]] return fail(EngineStep::kOutOfMemory, r);
      r.sdma = sdma_[e]->initialize(config_.sdma_ring_dwords);
      if (r.sdma != SdmaStatus::kOk) [[unlikely]] return fail(EngineStep::kSdma, r);
    }
    r.sdma = sdma_[e]->start(false);
    if (r.sdma == SdmaStatus::kOk) r.sdma = sdma_[e]->ring_test();
    if (r.sdma == SdmaStatus::kOk) r.sdma = sdma_[e]->ib_test();
    if (r.sdma != SdmaStatus::kOk) [[unlikely]] return fail(EngineStep::kSdma, r);
  }
  r.ring = 0;
  return EngineStep::kNone;
}

void AmdNavi4xEngines::sdma_down() {
  if (!sdma_up_) return;
  for (uint32_t e = 0; e < kSdmaEngines; ++e) sdma_set_trap(mmio_, e, false);
  sdma_stop(mmio_);   // RB_ENABLE and IB_ENABLE of queue 0 cleared on both engines, then HALT
  sdma_up_ = false;
}

// --- 15.1 ------------------------------------------------------------------------------------------------------------------------------------------

EngineStep AmdNavi4xEngines::clock_gating_up(EngineReport& r) {
  if (!config_.clock_gating) return EngineStep::kNone;
  if (!set_gfx_clock_gating(mmio_, safe_mode_, true)) [[unlikely]] return fail(EngineStep::kClockGating, r);
  gating_ = true;
  set_mmhub_clock_gating(mmio_, true);
  set_athub_clock_gating(mmio_, true, true);
  set_ih_clock_gating(mmio_, true);
  set_hdp_memory_power(mmio_, true);
  lsdma_.set_memory_power(true);
  return EngineStep::kNone;
}

// --- 7.3 reverse -----------------------------------------------------------------------------------------------------------------------------------

void AmdNavi4xEngines::gfx_down() {
  if (gating_) {
    (void)set_gfx_clock_gating(mmio_, safe_mode_, false);   // refused safe mode leaves gating as it is; the halt below still runs
    set_mmhub_clock_gating(mmio_, false);
    set_athub_clock_gating(mmio_, false, false);
    set_ih_clock_gating(mmio_, false);
    set_hdp_memory_power(mmio_, false);
    lsdma_.set_memory_power(false);
  }
  gating_ = false;
  if (!gfx_started_) return;
  set_cp_fault_interrupts(mmio_, false);
  unmap_kernel_rings();
  memory_.tlb().set_firmware(nullptr, nullptr);   // flushes are direct again before the MES goes
  if (mes_) mes_->stop();
  mes_up_ = false;
  gfx_halt(mmio_);
  mec_halt(mmio_);
  set_gui_idle_interrupts(mmio_, false);
  if (config_.load != FirmwareLoad::kPsp) rlc_stop(mmio_);
  memory_.tlb().set_gfx_powered(false);
  gfx_started_ = false;
}

void AmdNavi4xEngines::release_buffers() {
  // The video engines' buffers first: their VCPU buffers belong to fw_device_.
  if (video_) {
    video_->stop();
    video_->release();
  }
  video_.reset();
  video_file_.clear();
  for (UniquePointer<AmdNavi4xSdmaRing>& ring : sdma_) ring.reset();
  for (UniquePointer<AmdNavi4xCpRing>& ring : compute_) ring.reset();
  gfx_.reset();
  mes_.reset();
  if (writeback_) writeback_->shutdown();
  writeback_.reset();
  AmdNavi4xVram& vram = memory_.vram();
  clear_state_.release(vram);
  direct_.release(vram);
  autoload_.release(vram);
  if (smu_) smu_->stop();
  smu_.reset();
  smu_device_.reset();
  if (psp_) psp_->stop();
  psp_.reset();
  fw_device_.reset();
  psp_files_.reset();
  files_.reset();
  gart_saved_.clear();
  compute_count_ = 0;
}

FeatureGates AmdNavi4xEngines::feature_gates() const {
  amd_navi4x::FirmwareVersions v;
  v.me = versions_.me;
  v.pfp = versions_.pfp;
  v.mec = versions_.mec;
  v.sdma = versions_.sdma;
  v.mes = mes_ ? mes_->version_word(kMesPipeScheduler) : 0;   // 8.1 compares the scheduler version word's low bits
  v.unified_mes = unified_mes_;
  v.virtual_function = false;
  return amd_navi4x::feature_gates(v);
}

bool AmdNavi4xEngines::gfxoff_used() const {
  // 15.2: GFXOFF needs the PMFW with FEATURE_GFXOFF enabled; the configuration may keep it off.
  return config_.gfxoff && smu() && smu()->gfxoff_supported();
}

void AmdNavi4xEngines::gfxoff_up() {
  if (!gfxoff_used()) return;
  gfxoff_.attach(*smu_);
  (void)gfxoff_.release_bring_up();   // attached just above: cannot be kNotAttached; a refused Allow leaves the core on (counted)
}

void AmdNavi4xEngines::stop() {
  // Submissions end first (ENODEV for what is queued or in flight): the rings go below.
  cs_.stop();
  // The core kept on for the teardown's register accesses (15.2).
  gfxoff_.detach();
  // Out of BACO first: the blocks below are told to stop through registers of a powered chip.
  if (runtime_suspended_ && smu_) (void)smu_->exit_baco(inputs_.bios_scratch0);
  runtime_suspended_ = false;
  if (video_) video_->stop();   // 15.4: before the SMU that powers its tiles down (its buffers go in release_buffers)
  sdma_down();
  gfx_down();
  smu_down();
  if (psp_) psp_->stop();
  ras_down();
  if (ih_up_ || lines_ != nullptr) ih_.shutdown(lines_);
  lines_ = nullptr;
  ih_up_ = false;
  umc_.reset();   // after the IH: its handler may still have been querying
  release_buffers();
  if (memory_up_) {
    memory_.disable();
    memory_.release();
  }
  memory_up_ = false;
  common_down();
  running_ = suspended_ = runtime_suspended_ = false;
}

// --- start ---------------------------------------------------------------------------------------------------------------------------------------

EngineStep AmdNavi4xEngines::start(const EngineInputs& inputs, driver::IFirmwareSource& firmware, const EngineConfig& config,
                                   EngineReport* report) {
  EngineReport local;
  EngineReport& r = report ? *report : local;
  r = EngineReport();
  if (running_ || suspended_) [[unlikely]] {
    r.step = EngineStep::kNotReady;
    return r.step;
  }
  inputs_ = inputs;
  config_ = config;
  __atomic_store_n(&gpu_resets_, inputs.gpu_resets, __ATOMIC_RELAXED);
  __atomic_store_n(&ring_reset_failed_, false, __ATOMIC_RELAXED);
  inputs_.memory_training = inputs.memory_training && config.load == FirmwareLoad::kPsp;   // the PSP bootloader trains
  vram_access_.set_vram_bytes(inputs.vram_bytes);
  lsdma_.set_version(inputs.lsdma);
  const bool rings_ok = power_of_two(config.gfx_ring_dwords) && power_of_two(config.compute_ring_dwords) &&
                        power_of_two(config.sdma_ring_dwords) && config.compute_rings != 0;
  if (!rings_ok || inputs.doorbell_bar_bytes < kMesDoorbellPageEnd || inputs.vram_bytes == 0) [[unlikely]] return fail(EngineStep::kConfig, r);
  compute_count_ = kernel_compute_rings(config.compute_rings);
  if (compute_count_ > kMaxKernelComputeRings) compute_count_ = kMaxKernelComputeRings;

  EngineStep step = read_firmware(firmware, r);
  if (step == EngineStep::kNone) step = parse_firmware(r);
  if (step != EngineStep::kNone) [[unlikely]] return step;

  // 7.2 step 1.
  step = common_up(r);
  if (step != EngineStep::kNone) [[unlikely]] return step;
  // Step 2.
  r.memory = memory_.init(inputs.gc, inputs.pci_revision, config.reserved_vram);
  memory_up_ = true;
  // FirmwarePspSmu 8.11: the PSP writes the training data area; nothing else may be placed there.
  if (r.memory == MemoryStatus::kOk && inputs_.memory_training &&
      !memory_.vram().reserve(inputs_.training_area.offset, inputs_.training_area.bytes)) [[unlikely]] {
    r.memory = MemoryStatus::kBadLayout;
  }
  if (r.memory == MemoryStatus::kOk) r.memory = memory_.enable();
  if (r.memory != MemoryStatus::kOk) [[unlikely]] return fail(EngineStep::kMemory, r);
  // Step 3.
  IhConfig ih;
  ih.dummy_page = memory_.dummy_page();
  ih.direct_firmware_load = config.load == FirmwareLoad::kDirect;
  ih.msi = config.msi;
  ras_up();   // 15.8: the counters are set before the ECC interrupt can arrive
  r.ih = ih_.init(ih, *this);
  ih_up_ = true;
  if (r.ih != IhStatus::kOk) [[unlikely]] return fail(EngineStep::kInterrupts, r);
  // Step 4.
  if (config.load == FirmwareLoad::kPsp) {
    step = psp_up(false, r);
    if (step != EngineStep::kNone) [[unlikely]] return step;
  }
  // Step 5. Step 6 (display) is DisplayCore's.
  if (smu_wanted()) {
    step = smu_up(false, r);
    if (step != EngineStep::kNone) [[unlikely]] return step;
  }
  // Step 7 (MES inside it, step 10).
  step = gfx_up(false, r);
  if (step != EngineStep::kNone) [[unlikely]] return step;
  // Step 8.
  step = sdma_up(false, r);
  if (step != EngineStep::kNone) [[unlikely]] return step;
  // 18 step 12; the self-ring aperture after all blocks are up (7.2 step 1).
  step = clock_gating_up(r);
  if (step != EngineStep::kNone) [[unlikely]] return step;
  video_up(false);   // 18 step 15 (a failure leaves video off: video_report())
  set_selfring_aperture(mmio_, true, inputs.doorbell_bus);
  selfring_ = true;
  running_ = true;
  gfxoff_up();   // 18 step 12: once everything works
  cs_up();
  return EngineStep::kNone;
}

// --- 15.5 ------------------------------------------------------------------------------------------------------------------------------------------

EngineStep AmdNavi4xEngines::suspend(EngineReport* report) {
  EngineReport local;
  EngineReport& r = report ? *report : local;
  r = EngineReport();
  if (!running_) [[unlikely]] {
    r.step = EngineStep::kNotReady;
    return r.step;
  }
  return suspend_blocks(r);
}

bool AmdNavi4xEngines::runtime_pm_available() const {
  // A BACO that the PMFW supports (15.4), a running SMU to send it, and the BIOS scratch registers the exit clears.
  return running_ && smu_ && smu_->running() && smu_->baco_usable() && inputs_.bios_scratch0 != 0;
}

EngineStep AmdNavi4xEngines::runtime_suspend(bool audio, EngineReport* report) {
  EngineReport local;
  EngineReport& r = report ? *report : local;
  r = EngineReport();
  if (!running_) [[unlikely]] {
    r.step = EngineStep::kNotReady;
    return r.step;
  }
  if (!runtime_pm_available()) [[unlikely]] {
    r.smu_status = amd_fw::SmuStatus::NotSupported;
    r.step = EngineStep::kSmu;
    return r.step;   // nothing was touched: the engines keep running
  }
  // The S3 order of 15.5 (the PMFW keeps its features, 15.10), then the chip powered off with the bus kept (FirmwarePspSmu 15.8).
  const EngineStep step = suspend_blocks(r);
  if (step != EngineStep::kNone) [[unlikely]] return step;
  r.smu_status = smu_->enter_baco(audio);
  if (r.smu_status != amd_fw::SmuStatus::Ok) [[unlikely]] {
    // Suspended as for S3: resume() brings the blocks back (the chip was never powered down).
    r.step = EngineStep::kSmu;
    return r.step;
  }
  runtime_suspended_ = true;
  return EngineStep::kNone;
}

EngineStep AmdNavi4xEngines::runtime_resume(EngineReport* report) {
  EngineReport local;
  EngineReport& r = report ? *report : local;
  r = EngineReport();
  if (!suspended_ || !runtime_suspended_) [[unlikely]] {
    r.step = EngineStep::kNotReady;
    return r.step;
  }
  r.smu_status = smu_->exit_baco(inputs_.bios_scratch0);
  if (r.smu_status != amd_fw::SmuStatus::Ok) [[unlikely]] {
    runtime_suspended_ = false;
    suspended_ = false;
    return fail(EngineStep::kSmu, r);
  }
  runtime_suspended_ = false;
  return resume_blocks(true, r);
}

EngineStep AmdNavi4xEngines::suspend_blocks(EngineReport& r) {
  // Reverse of 7.2: SDMA, GFX (interrupts, kernel queues through MES, MES, halts, GUI idle, GFXHUB powered off), PSP, IH, GMC, SoC.
  // Submitted jobs finish first and emission stops; queued jobs wait for the resume (15.5).
  cs_.suspend(config_.suspend_drain_us);
  // The core kept on first (15.2): the teardown writes its registers.
  gfxoff_.detach();
  if (video_) video_->suspend();   // its jobs failed, the tiles powered down while the SMU still runs
  sdma_down();
  gfx_down();
  if (smu_ && smu_->running() && smu_->suspend() != amd_fw::SmuStatus::Ok) [[unlikely]] return fail(EngineStep::kSuspend, r);
  if (psp_) {
    r.psp = psp_->suspend();
    if (r.psp != PspBootError::kNone) [[unlikely]] return fail(EngineStep::kSuspend, r);
  }
  ras_down();
  ih_.disable();
  // Video memory loses its contents in S3: the GART table is kept in system memory; what else the unit keeps there (the clear-state
  // buffer, the direct-load and autoload firmware) is placed again on resume.
  if (!memory_.gart().save(gart_saved_)) [[unlikely]] return fail(EngineStep::kOutOfMemory, r);
  memory_.disable();
  common_down();
  common_ = false;
  running_ = false;
  suspended_ = true;
  return EngineStep::kNone;
}

EngineStep AmdNavi4xEngines::resume(EngineReport* report) {
  EngineReport local;
  EngineReport& r = report ? *report : local;
  r = EngineReport();
  if (!suspended_ || runtime_suspended_) [[unlikely]] {   // out of BACO only through runtime_resume()
    r.step = EngineStep::kNotReady;
    return r.step;
  }
  return resume_blocks(false, r);
}

EngineStep AmdNavi4xEngines::resume_blocks(bool from_baco, EngineReport& r) {
  suspended_ = false;
  // 15.5 SoC common: a security OS that kept running across S3 means the whole chip is reset first (15.4; status file B4). Out of BACO
  // the driver itself powered the chip down and no system firmware ran on it, so the check is for S3 only.
  if (!from_baco && sos_changed_across_resume(mmio_)) [[unlikely]] return fail(EngineStep::kResetNeeded, r);
  if (mmio_.read(reg::kRccDev0Epf0RccConfigMemsize) == kAllOnes) [[unlikely]] return fail(EngineStep::kMemory, r);
  EngineStep step = common_up(r);
  if (step != EngineStep::kNone) [[unlikely]] return step;
  if (!memory_.gart().restore(gart_saved_.view())) [[unlikely]] return fail(EngineStep::kMemory, r);
  gart_saved_.clear();
  r.memory = memory_.enable();
  if (r.memory != MemoryStatus::kOk) [[unlikely]] return fail(EngineStep::kMemory, r);
  AmdNavi4xVram& vram = memory_.vram();
  clear_state_.release(vram);
  direct_.release(vram);
  autoload_.release(vram);
  ras_up();   // the counters and the event enable again (S3 loses them)
  r.ih = ih_.resume();
  if (r.ih != IhStatus::kOk) [[unlikely]] return fail(EngineStep::kInterrupts, r);
  if (config_.load == FirmwareLoad::kPsp) {
    step = psp_up(true, r, from_baco);
    if (step != EngineStep::kNone) [[unlikely]] return step;
  }
  if (smu_wanted()) {
    step = smu_up(true, r);
    if (step != EngineStep::kNone) [[unlikely]] return step;
  }
  step = gfx_up(true, r);
  if (step == EngineStep::kNone) step = sdma_up(true, r);
  if (step == EngineStep::kNone) step = clock_gating_up(r);
  if (step != EngineStep::kNone) [[unlikely]] return step;
  video_up(true);
  set_selfring_aperture(mmio_, true, inputs_.doorbell_bus);
  selfring_ = true;
  running_ = true;
  gfxoff_up();
  // 15.5: video memory is taken as lost across a suspend; the rings came back empty, so what was left in flight is cancelled.
  __atomic_fetch_add(&vram_losses_, 1, __ATOMIC_RELAXED);
  cs_.resume();
  return EngineStep::kNone;
}

int AmdNavi4xEngines::host_runtime_resume() {
  // A submission wakes the GPU from runtime suspend (BACO) first.
  if (!runtime_suspended_) return running_ ? 0 : amd_core::uapi_err::kEnodev;
  return runtime_resume() == EngineStep::kNone ? 0 : kCsEio;
}

void AmdNavi4xEngines::cs_up() {
  if (!config_.command_submission) return;
  AmdNavi4xCpRing* compute[kMaxKernelComputeRings] = {};
  uint32_t n = 0;
  for (uint32_t i = 0; i < compute_count_; ++i) {
    if (AmdNavi4xCpRing* ring = compute_ring(i)) compute[n++] = ring;
  }
  CsDeviceConfig c;
  c.cleaner_shader = feature_gates().cleaner_shader;
  c.enforce_isolation = config_.enforce_isolation;
  c.timeouts = config_.job_timeouts;
  c.timeout = &recovery_;   // 15.4: a hung kernel ring is reset rather than lost
  // A failure leaves submissions off (cs_device() null; INFO accel_working 0): the engines themselves work.
  (void)cs_.start(gfx_ring(), ArrayView<AmdNavi4xCpRing* const>(compute, n), c);
}

// --- 15.4 recovery of a hung kernel ring ------------------------------------------------------------------------------------------------------

Optional<KernelRingSlot> AmdNavi4xEngines::slot_of(const AmdNavi4xCpRing& ring) const {
  // Where kernel_rings_up() mapped it: the graphics ring on pipe 0 queue 0, compute ring i on compute_ring_pipe / compute_ring_queue.
  if (gfx_ && gfx_.get() == &ring) return KernelRingSlot{gfx_.get(), 0, 0};
  for (uint32_t i = 0; i < compute_count_; ++i) {
    if (compute_[i] && compute_[i].get() == &ring) return KernelRingSlot{compute_[i].get(), compute_ring_pipe(i), compute_ring_queue(i)};
  }
  return {};
}

ResetMethod AmdNavi4xEngines::reset_method() const {
  // 8.1: the register forms need ME >= 2660 and MEC >= 2920 (never on a VF), the MES RESET message MES >= 0x8D.
  const FeatureGates gates = feature_gates();
  ResetMethod method;
  method.kernel_queue_reset = gates.kernel_queue_reset;
  method.mes_queue_reset = gates.mes_queue_reset;
  return method;
}

QueueResetStatus AmdNavi4xEngines::recovery_reset_queue(AmdNavi4xCpRing& ring) {
  const Optional<KernelRingSlot> slot = slot_of(ring);
  if (!slot || !running_ || !mes_ || !mes_->running()) [[unlikely]] return QueueResetStatus::kBadQueue;
  // The register forms and the restore write graphics-core registers: the core is kept on for them (15.2).
  GfxOffHold hold(gfxoff_used() ? &gfxoff_ : nullptr);
  if (!hold.ok()) [[unlikely]] return QueueResetStatus::kSafeMode;
  ResetContext context{mmio_, banks_, gfx_index_, safe_mode_};
  return recover_kernel_ring(context, *mes_, *slot, reset_method());
}

uint32_t AmdNavi4xEngines::recovery_pipe_rings(const AmdNavi4xCpRing& ring, ArrayView<AmdNavi4xCpRing*> out) {
  const Optional<KernelRingSlot> hung = slot_of(ring);
  if (!hung) [[unlikely]] return 0;
  uint32_t count = 0;
  if (ring.kind() == CpRingKind::kGfx) {
    if (count < out.size()) out[count++] = gfx_.get();   // one kernel graphics ring (pipe 0)
    return count;
  }
  for (uint32_t i = 0; i < compute_count_; ++i) {
    if (compute_[i] && compute_ring_pipe(i) == hung->pipe && count < out.size()) out[count++] = compute_[i].get();
  }
  return count;
}

QueueResetStatus AmdNavi4xEngines::recovery_reset_pipe(AmdNavi4xCpRing& ring) {
  const Optional<KernelRingSlot> hung = slot_of(ring);
  if (!hung || !running_ || !mes_ || !mes_->running()) [[unlikely]] return QueueResetStatus::kBadQueue;
  // 15.4: the pipe resets are register forms, behind the same firmware gate as the queue's register form.
  if (!reset_method().kernel_queue_reset) return QueueResetStatus::kUnsupported;
  KernelRingSlot slots[kMaxRingsPerPipe];
  uint32_t count = 0;
  if (ring.kind() == CpRingKind::kGfx) {
    slots[count++] = *hung;
  } else {
    for (uint32_t i = 0; i < compute_count_; ++i) {
      if (compute_[i] && compute_ring_pipe(i) == hung->pipe && count < kMaxRingsPerPipe) {
        slots[count++] = KernelRingSlot{compute_[i].get(), compute_ring_pipe(i), compute_ring_queue(i)};
      }
    }
  }
  GfxOffHold hold(gfxoff_used() ? &gfxoff_ : nullptr);
  if (!hold.ok()) [[unlikely]] return QueueResetStatus::kSafeMode;
  ResetContext context{mmio_, banks_, gfx_index_, safe_mode_};
  const ArrayView<const KernelRingSlot> view(slots, count);
  if (ring.kind() == CpRingKind::kGfx) return recover_gfx_pipe(context, *mes_, *hung, view);
  // The compute pipe restarts at the MEC firmware's start address (8.3), checked through CP_MEC_RS64_INSTR_PNTR.
  if (!files_) [[unlikely]] return QueueResetStatus::kBadQueue;
  return recover_compute_pipe(context, *mes_, hung->pipe, files_->mec_image.start_address, view);
}

}  // namespace hardware::amd_navi4x
