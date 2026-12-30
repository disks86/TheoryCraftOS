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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9DeviceEngines.hpp"

namespace hardware::amd_gfx9 {
namespace {

constexpr uint16_t kPciCommandOffset = 0x04;   // command (low half) / status (high half, write-one-to-clear)
constexpr uint32_t kPciCommandBusMaster = 1u << 2;
constexpr uint32_t kPciCommandMemory = 1u << 1;

// The words of a GTT block. GTT memory is DMA memory allocated with 4 KiB alignment (AmdGfx9Gtt::allocate) and lives until it is
// released, so a uint32_t view of it is aligned and valid for that lifetime; this is the only cast of the file.
ArrayView<uint32_t> words_of(ByteView bytes) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

// The file order of files_.
constexpr Firmware kFileOrder[] = {Firmware::kPfp, Firmware::kMe,  Firmware::kCe,  Firmware::kMec, Firmware::kMec2,
                                   Firmware::kRlc, Firmware::kSdma0, Firmware::kSdma1, Firmware::kSmc, Firmware::kCap,
                                   Firmware::kSos, Firmware::kAsd, Firmware::kTa, Firmware::kVcn, Firmware::kUvd};
enum FileIndex : uint32_t { kPfp, kMe, kCe, kMec, kMec2, kRlc, kSdma0, kSdma1, kSmc, kCap, kSos, kAsd, kTa, kVcn, kUvd };
// Files whose absence is not an error by itself: parse_firmware decides for the CP/RLC/SDMA/SMU/CAP files (the MEC2 and CAP images are
// optional, 8.1); the sOS, ASD and TA files are optional for the loader (APUs: in the platform firmware); the VCN image is optional for
// the bring-up (without it the video engine stays off, D59), and so is the UVD 7 image (D61).
constexpr bool optional_file(uint32_t index) { return index == kMec2 || index == kCap || index >= kSos; }

// 9.8: the UMC 6.7 address conversion uses the DF 3.6 hash settings, read once here (a register read only). Without them (no DF 3.6,
// a lost device) every hash stays off. The SMUIO die ID that picks the second UMC 6.7 table is G-DIEID (die 0).
UmcRasParams umc_ras_params(AmdGfx9FwDevice& fw, Chip chip) {
  UmcRasParams params;
  const Optional<UmcDfHash> hash = read_df_hash(fw.mmio(), chip, fw.chip_bases());
  if (hash.has_value()) params.hash = *hash;
  return params;
}

}  // namespace

GcConfig gc_config_for(Chip chip, uint32_t gb_addr_config, const amd_core::GcInfo* discovery_gc) {
  GcConfig c;
  if (discovery_gc != nullptr && discovery_gc->present && discovery_gc->num_se != 0 && discovery_gc->num_sa_per_se != 0 &&
      discovery_gc->max_cu_per_sa != 0) {
    c.shader_engines = discovery_gc->num_se;
    c.sh_per_se = discovery_gc->num_sa_per_se;
    c.cu_per_sh = discovery_gc->max_cu_per_sa > 16 ? 16 : discovery_gc->max_cu_per_sa;
    c.rb_per_se = discovery_gc->num_rb_per_se;
    return c;
  }
  const GbAddrConfigFields f = decode_gb_addr_config(gb_addr_config);
  c.shader_engines = f.shader_engines;
  c.sh_per_se = 1;
  c.cu_per_sh = 16;
  c.rb_per_se = chip_info(chip).graphics ? f.rbs_per_se : 0;
  return c;
}

bool gfxoff_firmware_ok(const Identity& identity, const CpVersions& versions, uint32_t smu_firmware) {
  if (!gfxoff_used(identity.chip)) return false;
  const bool kicker = raven_kicker(identity.chip, smu_firmware);
  if (!gfxoff_rlc_ok(identity, versions, kicker)) return false;
  // Raven 1 only (Chip::kRaven is neither Picasso nor Raven2, 1.1 / 1.2).
  return identity.chip != Chip::kRaven || smu_firmware >= kRavenGfxoffMinSmuFirmware;
}

const char* microcode_error_name(MicrocodeError error) {
  switch (error) {
    case MicrocodeError::kNone: return "none";
    case MicrocodeError::kNoFirmwareSource: return "no firmware source";
    case MicrocodeError::kNoPsp: return "PSP not supported";
    case MicrocodeError::kMissingFile: return "firmware file missing";
    case MicrocodeError::kBadFile: return "firmware file bad";
    case MicrocodeError::kNoMemory: return "no memory for the firmware";
    case MicrocodeError::kPspInit: return "PSP init failed";
    case MicrocodeError::kPspLoad: return "PSP load failed";
    case MicrocodeError::kSmuVersion: return "SMU version not read";
  }
  return "unknown";
}

AmdGfx9DeviceEngines::AmdGfx9DeviceEngines(allocators::IAllocator& allocator, driver::ITimeSource& time, AmdGfx9Gtt& gtt,
                                           AmdGfx9FwDevice& fw, AmdGfx9Gc& gc, driver::IFirmwareSource* firmware, const IPciBus* pci,
                                           PciAddress pci_address, const Identity& identity, uint32_t external_revision)
    : allocator_(allocator),
      time_(time),
      gtt_(gtt),
      fw_(fw),
      firmware_(firmware),
      pci_(pci),
      pci_address_(pci_address),
      identity_(identity),
      external_revision_(external_revision),
      apu_smu_(fw, time, gc, identity),
      dgpu_smu_(fw, time, identity.chip),
      umc_ras_(fw.mmio(), identity.chip, fw.chip_bases(), umc_ras_params(fw, identity.chip)),
      files_{ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
             ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
             ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator)} {
  // The APU SMU runs from the platform firmware (7.4): its mailbox is resolved now; nothing is sent.
  if (AmdGfx9ApuSmu::supported(identity.chip)) apu_smu_status_ = apu_smu_.init();
  // The discrete RAS chips' PMFW mailbox, for PrepareMp1ForUnload only; resolved now, nothing sent.
  if (AmdGfx9DgpuSmu::supported(identity.chip)) dgpu_smu_status_ = dgpu_smu_.init();
}

AmdGfx9DeviceEngines::~AmdGfx9DeviceEngines() {
  drop_psp();
  if (image_buffer_.valid()) fw_.release(image_buffer_);
  if (arena_.valid()) gtt_.release(arena_);
  if (cp_table_ && heap_) (void)heap_->release(cp_table_offset_);
}

bool AmdGfx9DeviceEngines::place_cp_table(ArrayView<const uint32_t> table, uint64_t* mc_address) {
  *mc_address = 0;
  if (!heap_ || !vram_ || table.empty()) [[unlikely]] return false;
  const uint64_t bytes = table.size() * 4;
  if (cp_table_ && bytes > cp_table_bytes_) [[unlikely]] return false;   // the bring-up's buffer has one size for its lifetime
  if (!cp_table_) {
    const Optional<uint64_t> offset = heap_->allocate(bytes, 0x1000);
    if (!offset) [[unlikely]] return false;
    cp_table_offset_ = *offset;
    cp_table_bytes_ = bytes;
    cp_table_ = true;
  }
  // RLC_JUMP_TABLE_RESTORE: address >> 8 in 32 bits (7.7 step 6).
  const uint64_t mc = vram_mc_start_ + cp_table_offset_;
  if (mc < vram_mc_start_ || (mc >> 40) != 0) [[unlikely]] return false;
  uint64_t at = cp_table_offset_;
  for (uint32_t word : table) {
    if (!vram_->write32(at, word)) [[unlikely]] return false;
    at += 4;
  }
  if (nbio_) nbio_->hdp_flush();   // 10.4: the words written through the BAR or MM_INDEX reach VRAM before the RLC reads them
  *mc_address = mc;
  return true;
}

bool AmdGfx9DeviceEngines::allocate(uint64_t bytes, uint64_t alignment, BringUpBuffer* out) {
  *out = BringUpBuffer();
  if (bytes == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0 || alignment > kArenaBytes) [[unlikely]] return false;
  if (!arena_.valid()) {
    if (gtt_.allocate(kArenaBytes, kArenaBytes, &arena_) != GttStatus::kOk) [[unlikely]] {
      arena_ = GttBuffer();
      return false;
    }
    arena_used_ = 0;
  }
  // The arena's GPU and bus addresses are aligned to kArenaBytes (bus: page-aligned, which is all the GPU needs below 4 KiB).
  const uint64_t rounded = bytes > kArenaBytes ? kArenaBytes + 1 : ((bytes + 4095) & ~uint64_t{4095});
  const uint64_t at = (arena_used_ + alignment - 1) & ~(alignment - 1);
  if (at > kArenaBytes || rounded > kArenaBytes - at) [[unlikely]] return false;
  ByteView piece = arena_.cpu.subview(at, rounded);
  piece.fill(0);   // a reused range is cleared as a fresh GTT block would be
  out->words = words_of(piece);
  out->gpu_address = arena_.gpu_address + at;
  out->bus_address = arena_.bus_address + at;
  out->handle = ++next_handle_ == 0 ? ++next_handle_ : next_handle_;
  arena_used_ = at + rounded;
  ++arena_pieces_;
  return true;
}

void AmdGfx9DeviceEngines::release(BringUpBuffer& buffer) {
  if (!buffer.valid()) return;
  buffer = BringUpBuffer();
  if (arena_pieces_ == 0) [[unlikely]] return;
  if (--arena_pieces_ == 0) {
    gtt_.release(arena_);
    arena_ = GttBuffer();
    arena_used_ = 0;
  }
}

bool AmdGfx9DeviceEngines::read_smu_version() {
  // FirmwarePspSmu.md 7.6 step 4 (Raven family): the SMU runs from the platform firmware (7.4), so it answers before any load.
  const Chip chip = identity_.chip;
  if (smu_version_read_ || !(chip == Chip::kRaven || chip == Chip::kPicasso || chip == Chip::kRaven2)) return true;
  uint32_t raw = 0;
  if (!apu_smu_ready() || apu_smu_.read_smu_version(&raw) != ApuSmuStatus::kOk) [[unlikely]] {
    error_ = MicrocodeError::kSmuVersion;
    return false;
  }
  smu_firmware_ = raven_smu_firmware(raw);
  smu_version_read_ = true;
  return true;
}

bool AmdGfx9DeviceEngines::read_files() {
  FirmwareOptions options;
  options.smu_version = smu_firmware_;   // 8.1: the Raven kicker RLC image
  for (uint32_t i = 0; i < kFiles; ++i) {
    files_[i].clear();
    const Optional<FirmwareName> name = firmware_name(identity_, kFileOrder[i], options);
    if (!name) continue;   // the chip loads no such image
    if (i == kVcn && !loads_vcn1(identity_.chip)) continue;   // VCN 2.x is not brought up yet (I1)
    if (i == kUvd && !loads_uvd7(identity_.chip)) continue;
    if (!firmware_->read(StringView(name->c_str()), files_[i])) {
      files_[i].clear();
      if (!optional_file(i)) [[unlikely]] {
        // CP files on a chip without graphics are not named (firmware_name); a needed file that is not installed stops here.
        missing_ = kFileOrder[i];
        error_ = MicrocodeError::kMissingFile;
        return false;
      }
    }
  }
  return true;
}

bool AmdGfx9DeviceEngines::prepare() {
  if (firmware_ == nullptr) [[unlikely]] {
    error_ = MicrocodeError::kNoFirmwareSource;
    return false;
  }
  if (!psp_supported(identity_.chip)) [[unlikely]] {
    error_ = MicrocodeError::kNoPsp;
    return false;
  }
  if (!read_smu_version() || !read_files()) [[unlikely]] return false;
  Gfx9FirmwareFiles files;
  files.pfp = files_[kPfp].view();
  files.me = files_[kMe].view();
  files.ce = files_[kCe].view();
  files.mec = files_[kMec].view();
  files.mec2 = files_[kMec2].view();
  files.rlc = files_[kRlc].view();
  files.sdma[0] = files_[kSdma0].view();
  files.sdma[1] = files_[kSdma1].view();
  files.smc = files_[kSmc].view();
  files.cap = files_[kCap].view();
  files.vcn = files_[kVcn].view();
  files.uvd = files_[kUvd].view();
  Firmware failed = Firmware::kPfp;
  const PspPlanError parsed = parse_firmware(identity_.chip, files, false, &parsed_, &failed);
  if (parsed != PspPlanError::kNone) [[unlikely]] {
    missing_ = failed;
    error_ = parsed == PspPlanError::kMissingImage ? MicrocodeError::kMissingFile : MicrocodeError::kBadFile;
    return false;
  }
  has_sos_ = false;
  if (!files_[kSos].view().empty()) {
    if (amd_fw::parse_psp_container(files_[kSos].view(), amd_fw::PspContainerOptions(), &sos_) != amd_fw::HeaderError::None) [[unlikely]] {
      missing_ = Firmware::kSos;
      error_ = MicrocodeError::kBadFile;
      return false;
    }
    has_sos_ = true;
  }
  has_ta_ = false;
  if (!files_[kTa].view().empty()) {
    if (amd_fw::parse_ta_container(files_[kTa].view(), &ta_) != amd_fw::HeaderError::None) [[unlikely]] {
      missing_ = Firmware::kTa;
      error_ = MicrocodeError::kBadFile;
      return false;
    }
    has_ta_ = true;
  }
  // The ASD: its own file (older chips), else the TA container's (FirmwarePspSmu.md 8.5).
  asd_ = ConstByteView();
  if (!files_[kAsd].view().empty()) {
    amd_fw::CommonHeader header;
    if (amd_fw::parse_common(files_[kAsd].view(), &header, &asd_) != amd_fw::HeaderError::None) [[unlikely]] {
      missing_ = Firmware::kAsd;
      error_ = MicrocodeError::kBadFile;
      return false;
    }
  } else if (has_ta_) {
    asd_ = ta_.image(amd_fw::TaImage::Asd).bytes;
  }
  if (plan_psp_images(identity_.chip, parsed_, &plan_) != PspPlanError::kNone) [[unlikely]] {
    error_ = MicrocodeError::kBadFile;
    return false;
  }
  if (!fw_.allocate(plan_.buffer_bytes, 4096, amd_fw::Placement::Gtt, &image_buffer_)) [[unlikely]] {
    image_buffer_ = amd_fw::GpuBuffer();
    error_ = MicrocodeError::kNoMemory;
    return false;
  }
  if (fill_psp_buffer(plan_, image_buffer_.cpu, image_buffer_.gpu_address, ArrayView<amd_fw::PspUcode>(ucodes_, kMaxPspImages)) !=
      PspPlanError::kNone) [[unlikely]] {
    fw_.release(image_buffer_);
    error_ = MicrocodeError::kBadFile;
    return false;
  }
  psp_ = UniquePointer<amd_fw::AmdFwPsp>::make(allocator_, fw_, time_);
  if (!psp_) [[unlikely]] {
    fw_.release(image_buffer_);
    error_ = MicrocodeError::kNoMemory;
    return false;
  }
  if (psp_->init(psp_version(identity_.chip), false) != amd_fw::PspStatus::Ok) [[unlikely]] {
    drop_psp();
    fw_.release(image_buffer_);
    error_ = MicrocodeError::kPspInit;
    return false;
  }
  loader_ = UniquePointer<amd_fw::AmdFwPspLoader>::make(allocator_, fw_, *psp_, *this);
  // The RAS TA of the RAS chips (D57): on bare metal only (this driver binds no VF).
  if (loader_ && ras_.enabled) ras_ta_ = UniquePointer<amd_fw::AmdFwRasTa>::make(allocator_, *psp_, fw_, false);
  if (!loader_ || (ras_.enabled && !ras_ta_)) [[unlikely]] {
    drop_psp();
    fw_.release(image_buffer_);
    error_ = MicrocodeError::kNoMemory;
    return false;
  }
  prepared_ = true;
  return true;
}

void AmdGfx9DeviceEngines::stop_tas() {
  // The RAS TA first (the loader's suspend unloads the others, then the ASD and the TMR). A PSP that does not answer leaves nothing to
  // keep: the session is gone for this driver either way (AmdFwRasTa::terminate).
  if (ras_ta_ && ras_ta_->initialized()) (void)ras_ta_->terminate();
  ta_started_ = 0;
  if (loaded_ && loader_) (void)loader_->suspend();
  loaded_ = false;
}

void AmdGfx9DeviceEngines::start_ras_ta() {
  ras_result_ = RasTaResult();
  if (!ras_.enabled) return;
  ras_result_.tried = true;
  const ConstByteView image = has_ta_ ? ta_.image(amd_fw::TaImage::Ras).bytes : ConstByteView();
  if (!ras_ta_ || image.empty()) {
    // The RAS TA is optional (FirmwarePspSmu.md 8.5): without it RAS runs without the TA's services.
    ras_result_.outcome.result = amd_fw::RasResult::NotSupported;
    return;
  }
  // FirmwarePspSmu.md 8.9: the GECC boot configuration before the load, then the load with the init flags. Both failures are logged
  // and do not fail the bring-up (7.2 step 14).
  ras_result_.gecc_status = ras_ta_->apply_gecc_policy(ras_.dynamic_boot_config, ras_.gecc, &ras_result_.gecc);
  amd_fw::RasInitFlags flags = ras_.flags;
  bool poison = false;
  if (umc_ras_.poison_mode(&poison) == UmcStatus::kOk) flags.poison_mode = poison;   // UMC 6.7 (Aldebaran); kAbsent elsewhere
  ras_result_.outcome = ras_ta_->initialize(image, flags);
  ras_result_.running = ras_ta_->initialized();
}

void AmdGfx9DeviceEngines::drop_psp() {
  stop_tas();
  ras_ta_ = UniquePointer<amd_fw::AmdFwRasTa>();
  loader_ = UniquePointer<amd_fw::AmdFwPspLoader>();
  psp_ = UniquePointer<amd_fw::AmdFwPsp>();
  prepared_ = false;
}

bool AmdGfx9DeviceEngines::load_microcode(bool resume, MicrocodeState* out) {
  error_ = MicrocodeError::kNone;
  if (!prepared_ && !prepare()) [[unlikely]] return false;
  amd_fw::PspLoadInputs inputs;
  inputs.sos = has_sos_ ? &sos_ : nullptr;
  inputs.ta = has_ta_ ? &ta_ : nullptr;
  inputs.asd = asd_;
  inputs.ucodes = ArrayView<const amd_fw::PspUcode>(ucodes_, plan_.count);
  PspLoadContext context;
  context.resume = resume && !in_reset_;
  context.in_reset = in_reset_;
  context.ras_enabled = ras_.enabled;
  amd_fw::PspLoadOptions options = psp_load_options(identity_.chip, context);
  // D57: the RAS TA is started below with its init flags, not by the loader (whose TA path zeroes the shared buffer before LOAD_TA).
  // `ras_enabled` stays set for the PrepareMp1ForUnload rule of step 10.
  options.tas = static_cast<uint8_t>(options.tas & ~amd_fw::ta_bit(amd_fw::TaImage::Ras));
  report_ = amd_fw::PspLoadReport();
  ta_started_ = 0;
  for (TaStart& r : ta_results_) r = TaStart::kNotHere;
  if (loader_->load(psp_version(identity_.chip), false, inputs, options, &report_) != amd_fw::PspStatus::Ok) [[unlikely]] {
    error_ = MicrocodeError::kPspLoad;
    return false;
  }
  loaded_ = true;
  start_ras_ta();
  out->psp_loaded = true;
  out->versions = parsed_.versions();
  out->sdma_version = parsed_.sdma_version[0];
  out->rlc = &parsed_.rlc;
  out->pfp = parsed_.has_graphics ? &parsed_.pfp : nullptr;
  out->ce = parsed_.has_graphics ? &parsed_.ce : nullptr;
  out->me = parsed_.has_graphics ? &parsed_.me : nullptr;
  out->mec = &parsed_.mec;
  out->mec2 = parsed_.has_mec2 ? &parsed_.mec2 : nullptr;
  return true;
}

void AmdGfx9DeviceEngines::unload_microcode(bool suspend) {
  stop_tas();
  if (!suspend) {
    drop_psp();
    if (image_buffer_.valid()) fw_.release(image_buffer_);
    for (ByteBuffer& f : files_) f.clear();
  }
}

GfxoffSetup AmdGfx9DeviceEngines::gfxoff_setup(const MicrocodeState& microcode) {
  GfxoffSetup setup;
  // Only the Raven and Renoir families use GFXOFF from the driver (15.5). Vega 12 lets its SMU handle it once the discrete SMU is
  // started (FirmwarePspSmu.md 7.3, F4), which this unit does not do yet: no control is given there.
  if (!gfxoff_used(identity_.chip) || !apu_smu_ready()) return setup;
  apu_smu_.set_gfxoff_permitted(gfxoff_firmware_ok(identity_, microcode.versions, smu_firmware_));
  setup.control = &apu_smu_;
  setup.enabled = apu_smu_.gfxoff_permitted();   // with the board quirks of 15.5 (AmdGfx9ApuSmu::gfxoff_permitted_on)
  return setup;
}

const char* AmdGfx9DeviceEngines::blocker() {
  const ChipInfo& info = chip_info(identity_.chip);
  if (firmware_ == nullptr) return "no firmware source";
  if (!psp_supported(identity_.chip)) return "PSP not supported";
  // The conditions under which AmdGfx9Gmc::hw_init's hooks (and the SDMA start of 13.1.2) would refuse.
  if (identity_.chip == Chip::kAldebaran) return "no MMHUB 1.7 registers (G-MMHUB17)";
  LegacyVgaRegisters vga;
  if (info.display != Display::kNone && !legacy_vga_registers(fw_.registers(), identity_, external_revision_, &vga)) [[unlikely]] {
    return "legacy VGA registers not placed (display version)";
  }
  if (AmdGfx9ApuSmu::supported(identity_.chip) && !apu_smu_ready()) [[unlikely]] return "no APU SMU mailbox";
  if (info.ras && !AmdGfx9UmcRas::supported(identity_.chip)) [[unlikely]] return "no UMC RAS layout";
  return nullptr;
}

bool AmdGfx9DeviceEngines::release_legacy_vga() {
  vga_status_ = amd_gfx9::release_legacy_vga(fw_.registers(), identity_, external_revision_);
  return vga_status_ == VgaReleaseStatus::kOk || vga_status_ == VgaReleaseStatus::kNoDisplay;
}

bool AmdGfx9DeviceEngines::request_mmhub_power_gating() {
  // 7.2 step 5.3: the SMU (in the platform firmware) power-gates the MMHUB when it is idle.
  return apu_smu_ready() && apu_smu_.power_gate_mmhub() == ApuSmuStatus::kOk;
}

bool AmdGfx9DeviceEngines::umc_init() {
  // 9.8 counter initialisation (7.2 step 5.7), through SMN; no SMU message on any chip.
  return umc_ras_.init() == UmcStatus::kOk;
}

bool AmdGfx9DeviceEngines::enable_bus_mastering() {
  if (pci_ == nullptr) [[unlikely]] return false;
  const uint32_t value = pci_->read32(pci_address_, kPciCommandOffset);
  if (value == 0xFFFFFFFFu) [[unlikely]] return false;
  const uint32_t command = (value & 0xFFFF) | kPciCommandBusMaster | kPciCommandMemory;
  if (command != (value & 0xFFFF)) pci_->write32(pci_address_, kPciCommandOffset, command);   // status bits written as 0: none cleared
  return (pci_->read32(pci_address_, kPciCommandOffset) & kPciCommandBusMaster) != 0;
}

bool AmdGfx9DeviceEngines::psp_mode1_reset() {
  if (!psp_) [[unlikely]] return false;
  return psp_->mode1_reset() == amd_fw::PspStatus::Ok;
}

bool AmdGfx9DeviceEngines::smu_mode2_reset() {
  if (!apu_smu_ready()) [[unlikely]] return false;
  return apu_smu_.mode2_reset() == ApuSmuStatus::kOk;
}

bool AmdGfx9DeviceEngines::psp_program_register(uint32_t, uint32_t) {
  return false;   // only a VF asks (13.2a); this driver binds bare-metal functions
}

amd_fw::PspStatus AmdGfx9DeviceEngines::train_memory() {
  // psp_load_options never asks for training on GFX9 (HBM2 or system memory, 8.11 is GDDR6 only).
  return amd_fw::PspStatus::NotSupported;
}

bool AmdGfx9DeviceEngines::allocate_video(uint64_t bytes, GttBuffer* out) {
  *out = GttBuffer();
  if (gtt_.allocate(bytes, 4096, out) != GttStatus::kOk) [[unlikely]] {
    *out = GttBuffer();
    return false;
  }
  return true;
}

void AmdGfx9DeviceEngines::release_video(GttBuffer& buffer) {
  if (buffer.valid()) gtt_.release(buffer);
  buffer = GttBuffer();
}

bool AmdGfx9DeviceEngines::vcn_power(bool up) { return apu_smu_ready() && apu_smu_.vcn_power(up) == ApuSmuStatus::kOk; }

VideoInputs AmdGfx9DeviceEngines::video_inputs(uint32_t gb_addr_config) const {
  VideoInputs in;
  in.chip = identity_.chip;
  in.gb_addr_config = gb_addr_config;
  in.vcn_bad = parsed_.vcn_bad;
  const uint32_t id = static_cast<uint32_t>(amd_fw::UcodeId::Vcn);
  if (loaded_ && report_.loaded.has(amd_fw::UcodeId::Vcn) && id < amd_fw::kUcodeIdCount) {
    in.psp_vcn_address = report_.tmr_address[id];
    in.vcn_ucode_bytes = static_cast<uint32_t>(parsed_.vcn.size());
  }
  in.uvd_bad = parsed_.uvd_bad;
  in.uvd_version = parsed_.uvd_version;
  constexpr amd_fw::UcodeId kUvdIds[kUvdMaxInstances] = {amd_fw::UcodeId::Uvd, amd_fw::UcodeId::Uvd1};
  for (uint32_t i = 0; i < kUvdMaxInstances; ++i) {
    const uint32_t uvd = static_cast<uint32_t>(kUvdIds[i]);
    if (loaded_ && report_.loaded.has(kUvdIds[i]) && uvd < amd_fw::kUcodeIdCount) in.psp_uvd_address[i] = report_.tmr_address[uvd];
  }
  if (in.psp_uvd_address[0] != 0) in.uvd_ucode_bytes = static_cast<uint32_t>(parsed_.uvd.size());
  return in;
}

bool AmdGfx9DeviceEngines::prepare_mp1_for_unload() {
  // Asked in a reset with RAS on MP0 11.0.2 / 11.0.4 (Vega 20, Arcturus): the running PMFW is told before the PSP reloads it.
  if (dgpu_smu_status_ != ApuSmuStatus::kOk) [[unlikely]] return false;
  return dgpu_smu_.prepare_mp1_for_unload() == ApuSmuStatus::kOk;
}

bool AmdGfx9DeviceEngines::ta_started(amd_fw::TaImage ta, uint32_t session, const amd_fw::GpuBuffer& shared) {
  const uint32_t index = static_cast<uint32_t>(ta);
  if (!psp_ || index >= amd_fw::kTaImageCount) [[unlikely]] return false;
  const TaStart result = start_loader_ta(*psp_, fw_, ta, session, shared.cpu);
  ta_results_[index] = result;
  if (result != TaStart::kStarted) [[unlikely]] return false;
  ta_started_ |= amd_fw::ta_bit(ta);
  return true;
}

}  // namespace hardware::amd_gfx9
