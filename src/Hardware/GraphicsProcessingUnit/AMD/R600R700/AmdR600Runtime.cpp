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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Runtime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomIntegratedInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600EngineClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rs780Dpm.hpp"

namespace hardware::amd_r600 {

bool read_bios_facts(const amd_atom::AmdAtomImage& image, AmdR600BiosFacts* out) {
  *out = AmdR600BiosFacts{};
  amd_atom::AtomFirmwareInfo info;
  if (amd_atom::read_firmware_info(image, &info) != amd_atom::AtomError::None) [[unlikely]] return false;
  out->crystal_10khz = info.legacy.reference_clock;
  out->mclk_reference_10khz = info.legacy.memory_reference_clock != 0 ? info.legacy.memory_reference_clock : info.legacy.reference_clock;
  out->boot_sclk_10khz = info.boot_sclk_10khz;
  out->boot_mclk_10khz = info.boot_mclk_10khz;
  out->boot_vddc_mv = info.boot_vddc_mv;
  out->capability = info.capability;
  return true;
}

bool upstream_supports_5gt(const IPciBus& pci, PciAddress function) {
  const uint32_t count = pci.device_count();
  for (uint32_t i = 0; i < count; ++i) {
    PciDeviceInfo bridge{};
    if (!pci.pci_device(i, &bridge)) continue;
    if (((pci.read32(bridge.address, kPciHeaderType) >> 16) & 0x7F) != 1) continue;   // not a bridge
    if (((pci.read32(bridge.address, kPciBridgeBuses) >> 8) & 0xFF) != function.bus) continue;
    const uint16_t cap = pci.find_capability(bridge.address, 0x10);
    if (cap == 0) return false;   // a conventional PCI bridge
    const uint32_t speeds = pci.read32(bridge.address, static_cast<uint16_t>(cap + kPcieLinkCapabilities2));
    if ((speeds & 0xFEu) != 0) return (speeds & (1u << 2)) != 0;   // the Supported Link Speeds vector, where the port has one
    return (pci.read32(bridge.address, static_cast<uint16_t>(cap + kPcieLinkCapabilities)) & 0xFu) >= 2;
  }
  return false;
}

bool AmdR600PciFunction::config_write32(uint32_t offset, uint32_t value) {
  if (offset > 0xFC || (offset & 3) != 0) [[unlikely]] return false;
  pci_.write32(address_, static_cast<uint16_t>(offset), value);
  return true;
}

void AmdR600PciFunction::set_bus_master(bool on) {
  const uint32_t command = pci_.read32(address_, kPciCommand);
  const uint32_t wanted = on ? (command | kPciCommandBusMaster) : (command & ~kPciCommandBusMaster);
  // The command register is the low half of the dword; the status half is write-one-to-clear, so it is written as zeros.
  if (wanted != command) pci_.write32(address_, kPciCommand, wanted & 0xFFFFu);
}

// 7.1 step 2, 7.2: the post through the card's ATOM interpreter.
class AmdR600Runtime::Board final : public IAmdR600Board {
 public:
  Board(amd_atom::AmdAtomInterpreter* interpreter, const amd_atom::AmdAtomImage* image) : interpreter_(interpreter), image_(image) {}
  bool post() override {
    if (!interpreter_ || !image_) [[unlikely]] return false;
    return amd_atom::asic_init_legacy(*interpreter_, *image_, false) == amd_atom::AtomError::None;
  }

 private:
  amd_atom::AmdAtomInterpreter* interpreter_;
  const amd_atom::AmdAtomImage* image_;
};

// The ring-3 submissions behind the power-transition gate (see the header). One kernel::Mutex: the calls are short (the stream check,
// the destroys of one client) and the UVD ring takes one submission at a time anyway; nothing called under it comes back here.
class AmdR600Runtime::Gate final : public IAmdR600UvdSubmissions {
 public:
  explicit Gate(IAmdR600UvdSubmissions& inner) : inner_(inner) {}

  AmdR600UvdCsStatus check(ArrayView<uint32_t> ib, ArrayView<const uint32_t> relocs, bool has_relocs, IAmdR600UvdCsBuffers& buffers,
                           uint64_t client, amd_radeon::CsError* error) override {
    kernel::ScopedMutex guard(lock_);
    if (!open_) [[unlikely]] {
      *error = amd_radeon::CsError::Ok;
      return AmdR600UvdCsStatus::NotRunning;
    }
    return inner_.check(ib, relocs, has_relocs, buffers, client, error);
  }
  AmdR600UvdStatus close_client(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool, uint64_t client) override {
    kernel::ScopedMutex guard(lock_);
    // Closed: the block is stopping or stopped, and block_stopped() frees every handle (the firmware forgets them).
    if (!open_) [[unlikely]] return AmdR600UvdStatus::NotStarted;
    return inner_.close_client(scheduler, pool, client);
  }
  bool idle() override {
    kernel::ScopedMutex guard(lock_);
    return open_ && inner_.idle();
  }
  void block_stopped() override {
    kernel::ScopedMutex guard(lock_);
    inner_.block_stopped();
  }
  bool clocks_up() const override {
    kernel::ScopedMutex guard(lock_);
    return inner_.clocks_up();
  }
  uint32_t session_count() const override {
    kernel::ScopedMutex guard(lock_);
    return inner_.session_count();
  }
  bool holds(uint32_t handle, uint64_t client) const override {
    kernel::ScopedMutex guard(lock_);
    return inner_.holds(handle, client);
  }

  void set_open(bool open) {
    kernel::ScopedMutex guard(lock_);   // waits for the call in progress
    open_ = open;
  }
  bool is_open() const {
    kernel::ScopedMutex guard(lock_);
    return open_;
  }

 private:
  IAmdR600UvdSubmissions& inner_;
  mutable kernel::Mutex lock_;
  bool open_ = false;
};

const char* runtime_status_name(AmdR600RuntimeStatus status) {
  switch (status) {
    case AmdR600RuntimeStatus::Ok: return "ok";
    case AmdR600RuntimeStatus::BadInputs: return "missing inputs";
    case AmdR600RuntimeStatus::NoMemory: return "out of memory";
    case AmdR600RuntimeStatus::AsicFailed: return "the start-up sequence failed";
  }
  return "unknown";
}

AmdR600Runtime::~AmdR600Runtime() { stop(); }

AmdR600RuntimeStatus AmdR600Runtime::fail(AmdR600RuntimeStatus status) {
  release();
  return status;
}

void AmdR600Runtime::build_power(const AmdR600RuntimeInputs& in) {
  AmdR600Mmio& mmio = *in.mmio;
  const AmdR600Chip& chip = mmio.chip();
  AmdR600PmConfig config;
  config.dpm = in.dpm;
  config.uvd_clocks = in.uvd_clocks ? in.uvd_clocks : uvd_clocks_.get();
  config.rv6xx.sclk_reference_10khz = bios_.crystal_10khz;
  config.rv6xx.mclk_reference_10khz = bios_.mclk_reference_10khz;
  config.rs780.sclk_reference_10khz = bios_.crystal_10khz;
  config.rv770.sclk_reference_10khz = bios_.crystal_10khz;
  config.rv770.mclk_reference_10khz = bios_.mclk_reference_10khz;
  config.rv770.xclk_10khz = chip.r7xx() ? engine_reference_clock(mmio, bios_.crystal_10khz) : bios_.crystal_10khz;
  config.rv770.odt_switching = chip.mobility();   // 7.1 step 4: the mobility boards (only RV730/RV710 use it)
  if (in.interpreter && in.image && dpm_engine(chip) != AmdR600DpmEngine::None) {
    config.bios = dpm_bios_.get();
    // Dpm section 2: the states from PowerPlay, with the FirmwareInfo boot values and the ATOM VDDC maximum.
    AmdR600PowerInputs inputs;
    inputs.default_sclk = bios_.boot_sclk_10khz;
    inputs.default_mclk = bios_.boot_mclk_10khz;
    inputs.default_vddc = bios_.boot_vddc_mv;
    uint16_t min_mv = 0, max_mv = 0;
    if (dpm_bios_ && dpm_bios_->voltage_range(AmdR600VoltageType::Vddc, &min_mv, &max_mv)) inputs.max_vddc = max_mv;
    if (powerplay_->open(*in.image) == amd_atom::AtomError::None) {
      table_status_ = table_->parse(chip, *powerplay_, inputs);
      table_ok_ = table_status_ == AmdR600PowerStatus::Ok;
    } else {
      table_status_ = AmdR600PowerStatus::TableError;   // no PowerPlay table the AtomBios unit reads: DPM stays off (NoTable)
    }
    if (table_ok_) config.table = table_.get();
    // Dpm 6.1: the IGPs' NB voltage facts.
    if (chip.igp()) {
      amd_atom::AtomLegacyIntegratedInfo integrated;
      if (amd_atom::read_legacy_integrated_info(*in.image, &integrated) == amd_atom::AtomError::None) {
        (void)rs780_system_info(integrated, &config.rs780_info);   // refused revisions leave voltage control off (the defaults)
      }
    }
  }
  power_ = UniquePointer<AmdR600PowerManager>::make(*in.allocator, mmio, config);
}

AmdR600RuntimeStatus AmdR600Runtime::start(const AmdR600RuntimeInputs& in) {
  stop();
  if (!in.mmio || !in.allocator || !in.time || !in.vram || in.visible_bytes == 0) [[unlikely]] return AmdR600RuntimeStatus::BadInputs;
  if ((in.interpreter == nullptr) != (in.image == nullptr)) [[unlikely]] return AmdR600RuntimeStatus::BadInputs;
  allocator_ = in.allocator;
  allocators::IAllocator& allocator = *in.allocator;
  AmdR600Mmio& mmio = *in.mmio;
  const AmdR600Chip& chip = mmio.chip();
  if (in.image) (void)read_bios_facts(*in.image, &bios_);   // a BIOS without FirmwareInfo leaves the facts 0 (no DPM, no UPLL)

  board_ = UniquePointer<Board>::make(allocator, in.interpreter, in.image);
  if (!board_) [[unlikely]] return fail(AmdR600RuntimeStatus::NoMemory);
  if (in.pci) {
    pci_ = UniquePointer<AmdR600PciFunction>::make(allocator, *in.pci, in.address);
    if (!pci_) [[unlikely]] return fail(AmdR600RuntimeStatus::NoMemory);
  }
  // 15.5: the chip's UPLL over the SPLL reference (the crystal of FirmwareInfo); 13.1 the block.
  if (!in.uvd_clocks) {
    uvd_clocks_ = make_uvd_clocks(mmio, allocator, bios_.crystal_10khz);
    if (!uvd_clocks_) [[unlikely]] return fail(AmdR600RuntimeStatus::NoMemory);
  }
  uvd_ = make_uvd_engine(mmio, allocator);
  audio_ = UniquePointer<AmdR600Audio>::make(allocator, mmio);
  powerplay_ = UniquePointer<amd_atom::AmdAtomPowerPlay>::make(allocator);
  table_ = UniquePointer<AmdR600PowerTable>::make(allocator, allocator);
  if (!uvd_ || !audio_ || !powerplay_ || !table_) [[unlikely]] return fail(AmdR600RuntimeStatus::NoMemory);
  if (in.interpreter) {
    dpm_bios_ = UniquePointer<AmdR600AtomDpmBios>::make(allocator, *in.interpreter, *in.image, bios_.capability);
    if (!dpm_bios_) [[unlikely]] return fail(AmdR600RuntimeStatus::NoMemory);
  }
  build_power(in);
  if (!power_) [[unlikely]] return fail(AmdR600RuntimeStatus::NoMemory);

  AmdR600AsicConfig config;
  config.vram = in.vram;
  config.bar0_bytes = in.visible_bytes;
  config.gtt_bytes = in.gtt_bytes;
  config.firmware = in.firmware;
  // Without a BIOS there is no post: the sequence driver only checks that the firmware posted the card (and resume needs that too).
  config.board = in.interpreter ? board_.get() : nullptr;
  config.pci = pci_.get();
  config.pcie.supports_5gt = in.pci && chip.pcie() && upstream_supports_5gt(*in.pci, in.address);
  config.msi = in.msi;
  config.uvd = uvd_->present() ? uvd_.get() : nullptr;
  config.uvd_clocks = in.uvd_clocks ? in.uvd_clocks : uvd_clocks_.get();
  config.audio = audio_.get();
  config.pm = power_.get();
  config.events = in.events;
  asic_ = UniquePointer<AmdR600Asic>::make(allocator, mmio, allocator, config);
  if (!asic_) [[unlikely]] return fail(AmdR600RuntimeStatus::NoMemory);
  asic_status_ = asic_->init();
  if (asic_status_ != AmdR600AsicStatus::Ok) [[unlikely]] return fail(AmdR600RuntimeStatus::AsicFailed);

  // 13.2: the kernel's decoding sessions, built whenever the chip has UVD and the rings run (UVD may come up only at a later resume).
  if (config.uvd && asic_->accelerated()) {
    submissions_ = make_uvd_submissions(allocator, chip, *uvd_, *config.uvd_clocks, *in.time);
    if (!submissions_) [[unlikely]] return fail(AmdR600RuntimeStatus::NoMemory);
    gate_ = UniquePointer<Gate>::make(allocator, *submissions_);
    if (!gate_) [[unlikely]] return fail(AmdR600RuntimeStatus::NoMemory);
    engine_ = UniquePointer<AmdR600VideoEngine>::make(allocator, allocator, chip, *asic_, *uvd_, *gate_, *in.vram, in.visible_bytes);
    if (!engine_) [[unlikely]] return fail(AmdR600RuntimeStatus::NoMemory);
    codec_ = UniquePointer<AmdR600VideoCodec>::make(allocator, allocator, *engine_, in.address, asic_->memory().vram_bytes);
    if (!codec_) [[unlikely]] return fail(AmdR600RuntimeStatus::NoMemory);
    gate_->set_open(true);
  }
  AmdR600BiosClocks clocks;
  clocks.crystal_10khz = bios_.crystal_10khz;
  clocks.default_sclk_10khz = bios_.boot_sclk_10khz;
  clocks.default_mclk_10khz = bios_.boot_mclk_10khz;
  info_ = UniquePointer<AmdR600InfoState>::make(allocator, *asic_, mmio, clocks, power_.get(), nullptr);
  if (!info_) [[unlikely]] return fail(AmdR600RuntimeStatus::NoMemory);
  return AmdR600RuntimeStatus::Ok;
}

void AmdR600Runtime::close_gate() {
  if (gate_) gate_->set_open(false);
}

void AmdR600Runtime::after_stop() {
  if (gate_) gate_->block_stopped();
  if (engine_) engine_->release_quarantine();
}

void AmdR600Runtime::open_gate() {
  if (gate_ && asic_ && asic_->running() && !asic_->suspended()) gate_->set_open(true);
}

IAmdR600UvdSubmissions* AmdR600Runtime::submissions() { return gate_.get(); }

bool AmdR600Runtime::gate_open() const { return gate_ && gate_->is_open(); }

AmdR600AsicStatus AmdR600Runtime::suspend() {
  if (!asic_) [[unlikely]] return AmdR600AsicStatus::NotRunning;
  close_gate();
  const AmdR600AsicStatus status = asic_->suspend();
  after_stop();
  return status;
}

AmdR600AsicStatus AmdR600Runtime::resume() {
  if (!asic_) [[unlikely]] return AmdR600AsicStatus::NotRunning;
  const AmdR600AsicStatus status = asic_->resume();
  open_gate();
  return status;
}

AmdR600AsicStatus AmdR600Runtime::recover() {
  if (!asic_) [[unlikely]] return AmdR600AsicStatus::NotRunning;
  close_gate();
  const AmdR600AsicStatus status = asic_->recover();
  after_stop();
  open_gate();
  return status;
}

bool AmdR600Runtime::poll() {
  if (!asic_) return false;
  (void)asic_->service();
  return gate_ && gate_->idle();
}

IVideoCodecDevice* AmdR600Runtime::video_codec() {
  if (!codec_ || !asic_ || !asic_->uvd_running()) return nullptr;
  return codec_.get();
}

void AmdR600Runtime::release() {
  // The order of 7.7: nothing reaches the block, the engines stop, then the memory the engine may have written is freed.
  close_gate();
  info_ = UniquePointer<AmdR600InfoState>();
  if (asic_) asic_->fini();
  after_stop();
  codec_ = UniquePointer<AmdR600VideoCodec>();
  engine_ = UniquePointer<AmdR600VideoEngine>();
  gate_ = UniquePointer<Gate>();
  submissions_ = UniquePointer<IAmdR600UvdSubmissions>();
  asic_ = UniquePointer<AmdR600Asic>();
  power_ = UniquePointer<AmdR600PowerManager>();
  dpm_bios_ = UniquePointer<AmdR600AtomDpmBios>();
  table_ = UniquePointer<AmdR600PowerTable>();
  powerplay_ = UniquePointer<amd_atom::AmdAtomPowerPlay>();
  audio_ = UniquePointer<AmdR600Audio>();
  uvd_ = UniquePointer<IAmdR600UvdBlock>();
  uvd_clocks_ = UniquePointer<IAmdR600UvdClocks>();
  pci_ = UniquePointer<AmdR600PciFunction>();
  board_ = UniquePointer<Board>();
  bios_ = AmdR600BiosFacts{};
  table_ok_ = false;
  table_status_ = AmdR600PowerStatus::NoStates;
}

void AmdR600Runtime::stop() {
  if (!allocator_) return;
  release();
  asic_status_ = AmdR600AsicStatus::NotRunning;
  allocator_ = nullptr;
}

}  // namespace hardware::amd_r600
