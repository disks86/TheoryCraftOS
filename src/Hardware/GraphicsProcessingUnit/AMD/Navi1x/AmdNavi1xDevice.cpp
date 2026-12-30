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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xConfig.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDceInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPciFunction.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xWords.hpp"

namespace hardware::amd_navi1x {
namespace {

constexpr uint16_t kPciCommand = 0x04;
constexpr uint16_t kPciRevision = 0x08;
constexpr uint16_t kPciBar0 = 0x10;
constexpr uint32_t kCommandMemory = 1u << 1;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint64_t kPage = 4096;

// The CPU view of a mapped VRAM window. Safe: IRegisterMapper maps the range for the kernel's lifetime (it has no unmap) and the address
// it reports is the mapping's virtual address in this address space; the view's length is the mapped length.
ByteView view_of(const MmioRegion& region) {
  return ByteView(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(region.address())), region.length());
}

}  // namespace

uint64_t pci_bar_bytes(const IPciBus& pci, PciAddress address, uint8_t index) {
  if (index > 5) [[unlikely]] return 0;
  const uint16_t offset = static_cast<uint16_t>(kPciBar0 + 4 * index);
  const uint32_t low = pci.read32(address, offset);
  if (low == kAllOnes || (low & 1u) != 0) [[unlikely]] return 0;   // absent, or an I/O BAR
  const bool is64 = ((low >> 1) & 3u) == 2u && index < 5;
  const uint32_t high = is64 ? pci.read32(address, static_cast<uint16_t>(offset + 4)) : 0;
  // Memory decode off while the BAR holds all-ones, so the device answers no stray address meanwhile. The upper half of the command dword
  // is the status register, whose error bits clear on a 1: write the command half only.
  const uint32_t command = pci.read32(address, kPciCommand) & 0xFFFFu;
  pci.write32(address, kPciCommand, command & ~kCommandMemory);
  pci.write32(address, offset, kAllOnes);
  if (is64) pci.write32(address, static_cast<uint16_t>(offset + 4), kAllOnes);
  const uint32_t size_low = pci.read32(address, offset) & ~0xFu;
  const uint32_t size_high = is64 ? pci.read32(address, static_cast<uint16_t>(offset + 4)) : kAllOnes;
  pci.write32(address, offset, low);
  if (is64) pci.write32(address, static_cast<uint16_t>(offset + 4), high);
  pci.write32(address, kPciCommand, command);
  const uint64_t mask = uint64_t{size_high} << 32 | size_low;
  if (size_low == 0 && (!is64 || size_high == 0)) return 0;
  return ~mask + 1;
}

AmdNavi1xDevice::AmdNavi1xDevice(const driver::DriverBindContext& context) : context_(context) {
  (void)name_.assign("AMD Navi 1x GPU");
  (void)status_.assign("not started");
}

bool AmdNavi1xDevice::fail(const char* status, const char* detail) {
  teardown();
  status_.clear();
  if (!status_.append(status) || (detail != nullptr && (!status_.append(": ") || !status_.append(detail)))) [[unlikely]] {
    (void)status_.assign(status);
  }
  return false;
}

void AmdNavi1xDevice::teardown() {
  // Reverse order of start(): the PSP's ring stopped and its TMR set-up taken down before the buffers it reads are given back, the
  // interrupt ring off before the write-back pages and the GTT go, the memory controller off before the memory it points at is given back.
  // A refusal of the PSP changes nothing here: the memory is given back either way, and the next start() resets a chip whose PSP runs.
  // The engines go first: halted before the rings, the clear state and the write-back slots they read are given back. GFXOFF is
  // disallowed before (15.4: no graphics MMIO while it may be active), the SMU stopped after them (its tables, the thermal alert and
  // the MP1 interrupt); the power objects live until the interrupt ring is off, since the interrupt thread reaches them.
  info_ = UniquePointer<AmdNavi1xInfoDevice>();
  info_power_ = UniquePointer<AmdNavi1xInfoPower>();
  if (interrupts_) interrupts_->set_sink(nullptr);
  if (power_) (void)power_->disallow_gfxoff();
  facts_.gfxoff_allowed = false;
  stop_engines();
  if (power_) power_->stop();
  if (psp_firmware_ && psp_active_) (void)psp_firmware_->suspend_firmware();
  psp_active_ = false;
  psp_firmware_ = UniquePointer<IAmdNavi1xPspFirmware>();
  psp_ = UniquePointer<AmdNavi1xPsp>();
  if (interrupts_) interrupts_->stop();
  interrupts_ = UniquePointer<AmdNavi1xInterrupts>();
  display_ = UniquePointer<AmdNavi1xDisplayEngine>();   // over display_vbios_ and the registers
  display_vbios_ = UniquePointer<AmdNavi1xDisplayVbios>();   // over the image and display_host_
  display_host_ = UniquePointer<AmdNavi1xAtomHost>();
  display_present_ = false;
  power_ = UniquePointer<AmdNavi1xPower>();
  smu_ = UniquePointer<AmdNavi1xSmu>();
  fw_device_ = UniquePointer<AmdNavi1xFwDevice>();
  vbios_image_ = amd_atom::AmdAtomImage();
  vbios_ = UniquePointer<ByteBuffer>();
  writeback_ = UniquePointer<amd_core::AmdCoreWriteback>();
  if (writeback_buffer_.valid() && memory_) memory_->release(writeback_buffer_);
  writeback_buffer_ = amd_fw::GpuBuffer{};
  if (gmc_ && gmc_->enabled()) gmc_->disable();
  if (memory_) memory_->set_tlb(nullptr);
  gmc_ = UniquePointer<AmdNavi1xGmc>();
  memory_ = UniquePointer<AmdNavi1xMemory>();
  firmware_ = UniquePointer<AmdNavi1xFirmware>();
  nbio_ = UniquePointer<AmdNavi1xNbio>();
  nbio_core_ = UniquePointer<amd_core::AmdCoreNbio>();
  discovery_table_ = UniquePointer<amd_core::DiscoveryTable>();
  discovery_binary_ = UniquePointer<ByteBuffer>();
  gc_ = UniquePointer<AmdNavi1xGc>();
  mmio_ = UniquePointer<amd_core::AmdCoreMmio>();
  registers_ = doorbells_ = nullptr;
  vram_cpu_ = ByteView();
  layout_ = IpLayout();
  started_ = false;
}

bool AmdNavi1xDevice::flush_gart_tlb() {
  if (!gmc_ || !gmc_->enabled()) return true;   // the hubs do not run yet: nothing is cached
  const GmcStatus gfx = gmc_->flush_tlb(Hub::kGfx, 0);
  const GmcStatus mm = gmc_->flush_tlb(Hub::kMm, 0);
  return gfx == GmcStatus::kOk && mm == GmcStatus::kOk;
}

bool AmdNavi1xDevice::map_windows() {
  const driver::DriverServices& services = context_.services;
  const PciDeviceInfo& pci = context_.pci_device;
  const uint64_t registers = services.pci->memory_bar(pci.address, kRegisterBar);
  if (registers == 0) [[unlikely]] return fail("no register BAR");
  registers_ = driver::driver_register_space(services, registers, kRegisterWindowBytes, register_storage_);
  if (registers_ == nullptr) [[unlikely]] return fail("cannot map the registers");
  doorbell_bus_ = services.pci->memory_bar(pci.address, kDoorbellBar);
  if (doorbell_bus_ == 0) [[unlikely]] return fail("no doorbell BAR");
  doorbells_ = driver::driver_register_space(services, doorbell_bus_, kDoorbellWindowBytes, doorbell_storage_);
  if (doorbells_ == nullptr) [[unlikely]] return fail("cannot map the doorbells");
  return true;
}

bool AmdNavi1xDevice::read_firmware() {
  const driver::DriverServices& services = context_.services;
  firmware_ = UniquePointer<AmdNavi1xFirmware>::make(*services.allocator, *services.allocator);
  if (!firmware_) [[unlikely]] return fail("out of memory");
  FirmwareRequest request;
  request.chip = facts_.chip;
  request.device = context_.pci_device.device_id;
  request.pci_revision = facts_.pci_revision;
  request.virtual_function = false;
  const FirmwareStatus status = firmware_->read(services.firmware, request);
  switch (status) {
    case FirmwareStatus::kOk:
      return true;
    case FirmwareStatus::kNoSource:
      return fail("no firmware source");
    case FirmwareStatus::kMissing: {
      FixedString<48> name;
      (void)name.assign(firmware_->failed().view());
      return fail("no firmware", name.c_str());
    }
    case FirmwareStatus::kBadImage: {
      FixedString<48> name;
      (void)name.assign(firmware_->failed().view());
      return fail("bad firmware", name.c_str());
    }
    case FirmwareStatus::kNoMemory:
      return fail("out of memory");
  }
  return fail("firmware");
}

bool AmdNavi1xDevice::map_vram(uint64_t vram_bytes) {
  const driver::DriverServices& services = context_.services;
  // BAR 0: the CPU-visible part of VRAM (all of it with a resized BAR), mapped write-combined where the platform allows.
  const uint64_t vram_bar = services.pci->memory_bar(context_.pci_device.address, kVramBar);
  uint64_t visible = pci_bar_bytes(*services.pci, context_.pci_device.address, kVramBar);
  visible = visible < vram_bytes ? visible : vram_bytes;
  visible &= ~(kPage - 1);
  if (vram_bar == 0 || visible == 0 || services.registers == nullptr) [[unlikely]] return fail("no frame-buffer BAR");
  if (vram_cpu_.size() == visible) return true;   // mapped for the post test already, at the same size
  MmioRegion region;
  if (!services.registers->map_registers(vram_bar, visible, &region) || region.address() == 0 || region.length() < visible) [[unlikely]] {
    return fail("cannot map the frame buffer");
  }
  (void)services.registers->combine_writes(vram_bar, visible);   // uncached if refused: slower, never incoherent
  vram_cpu_ = view_of(region).first(visible);
  facts_.visible_vram_bytes = visible;
  return true;
}

bool AmdNavi1xDevice::read_vbios_and_post(bool after_reset, bool running) {
  facts_.post = PostReport();
  if (facts_.chip->apu) return true;   // 7.1 step 3: the system firmware posts an APU; its image is not needed by this unit
  // AtomBios.md 7.1.1: the VRAM copy is a candidate only on a card whose memory controller is up, and not right after a reset (the copy
  // is gone with the post). It is read before any buffer is placed in VRAM.
  McLocation location;
  const McStatus mc = read_mc_location(*gc_, &location);
  if (mc == McStatus::kDeviceLost) [[unlikely]] return fail("not answering");
  const bool vram_copy = mc == McStatus::kOk && !after_reset;
  if (vram_copy && !map_vram(location.vram_bytes)) [[unlikely]] return false;
  read_vbios(vram_copy);
  if (running) return true;   // a chip left initialised is posted; it is reset later in this pass and posted on the next
  // Nothing to post with: the card is used as the firmware left it (the memory bring-up refuses it when RCC_CONFIG_MEMSIZE reports no
  // VRAM; on a discrete chip the IP discovery table at the top of VRAM could not have been read then either).
  if (!facts_.vbios_found) return true;
  AmdNavi1xAtomHost host(*mmio_, context_.services.pci, context_.pci_device.address);
  facts_.post = post_card(vbios_image_, host, *context_.services.time, *context_.services.allocator, after_reset);
  if (!facts_.post.ok()) [[unlikely]] {
    if (facts_.post.step == PostStep::kOutOfMemory) return fail("out of memory");
    FixedString<64> detail;
    if (!detail.append(post_step_name(facts_.post.step)) || !detail.append(": ") ||
        !detail.append(amd_atom::atom_error_name(facts_.post.error))) [[unlikely]] {
      (void)detail.assign(post_step_name(facts_.post.step));
    }
    return fail("post", detail.c_str());
  }
  // After ASIC_Init the memory bring-up reads the memory controller's location again (and maps BAR 0 anew if the VRAM size changed).
  return true;
}

bool AmdNavi1xDevice::bring_up_memory() {
  const driver::DriverServices& services = context_.services;
  McLocation location;
  const McStatus mc = read_mc_location(*gc_, &location);
  if (mc == McStatus::kNotReady) [[unlikely]] return fail("not posted");
  if (mc != McStatus::kOk) [[unlikely]] return fail("not answering");
  amd_core::McLayout windows;
  if (place_mc(location, false, kDefaultGartBytes, &windows) != amd_core::McLayoutError::kNone) [[unlikely]] {
    return fail("no room for the GART");
  }
  facts_.vram_bytes = location.vram_bytes;
  if (!map_vram(location.vram_bytes)) [[unlikely]] return false;

  // 9.2 step 4: what the firmware left scanning out stays reserved (amd_core's rule; Navi 1x keeps no fixed 9 MiB).
  amd_core::StolenVramInput stolen_input;
  stolen_input.has_display = facts_.chip->display.pipes != 0;
  stolen_input.vram_bytes = location.vram_bytes;
  const amd_core::StolenVram stolen = amd_core::stolen_vram(stolen_input);
  facts_.reserved_vram_bytes = (stolen.total() + kPage - 1) & ~(kPage - 1);

  memory_ = UniquePointer<AmdNavi1xMemory>::make(*services.allocator, *services.allocator);
  gmc_ = UniquePointer<AmdNavi1xGmc>::make(*services.allocator, *gc_);
  if (!memory_ || !gmc_) [[unlikely]] return fail("out of memory");
  MemorySetup setup;
  setup.windows = windows;
  setup.fb_offset = location.fb_offset;
  setup.vram_cpu = vram_cpu_;
  setup.reserved_low = facts_.reserved_vram_bytes;
  const MemoryStatus memory = memory_->init(setup);
  if (memory == MemoryStatus::kNoMemory) [[unlikely]] return fail("out of memory");
  if (memory != MemoryStatus::kOk) [[unlikely]] return fail("frame-buffer BAR too small");

  amd_core::PageTableGeometry geometry;
  if (!page_geometry(&geometry)) [[unlikely]] return fail("no page-table geometry");
  GmcSetup gmc;
  gmc.gfx = memory_->hub_setup(false, geometry.max_pfn);
  gmc.mm = gmc.gfx;
  const GmcStatus enabled = gmc_->enable(gmc);
  if (enabled == GmcStatus::kDeviceLost) [[unlikely]] return fail("not answering");
  if (enabled != GmcStatus::kOk) [[unlikely]] return fail("memory hub did not start");
  memory_->set_tlb(this);
  return true;
}

bool AmdNavi1xDevice::bring_up_interrupts() {
  const driver::DriverServices& services = context_.services;
  // The write-back pages every ring's pointer copies live in (AmdgpuCore.md 10.1: 1024 slots of 8 words, GTT).
  constexpr uint64_t kWritebackBytes = uint64_t{amd_core::AmdCoreWriteback::kWords} * 4;
  if (!memory_->allocate(kWritebackBytes, kPage, amd_fw::Placement::Gtt, &writeback_buffer_)) [[unlikely]] return fail("out of memory");
  writeback_buffer_.cpu.fill(0);
  writeback_ = UniquePointer<amd_core::AmdCoreWriteback>::make(*services.allocator, words_of(writeback_buffer_.cpu),
                                                               writeback_buffer_.gpu_address);
  interrupts_ = UniquePointer<AmdNavi1xInterrupts>::make(*services.allocator);
  if (!writeback_ || !interrupts_) [[unlikely]] return fail("out of memory");
  if (!writeback_->valid()) [[unlikely]] return fail("write-back pages refused");

  InterruptsSetup setup;
  setup.gc = gc_.get();
  setup.mmio = mmio_.get();
  setup.writeback = writeback_.get();
  setup.memory = memory_.get();
  setup.allocator = services.allocator;
  setup.doorbells = doorbells_;
  setup.gmc = gmc_.get();
  setup.pci = services.pci;
  setup.function = context_.pci_device.address;
  setup.lines = services.interrupts;
  setup.dummy_page_bus = memory_->dummy_page_bus();
  setup.apu = facts_.chip->apu;
  setup.psp_loads_firmware = firmware_->path() != LoadPath::kDirect;
  setup.sdma_instances = 2;   // every Navi 1x chip (7.1 step 1: Cyan Skillfish too)
  setup.power_sources = !facts_.chip->apu;   // 15.6: THM, ROM_SMUIO CTF and the MP1 message (Cyan Skillfish has no thermal alert of 15.6)
  prepare_display();
  if (display_present_) setup.display_sources = display_sources_.view();
  const InterruptsStatus status = interrupts_->start(setup);
  if (status == InterruptsStatus::kNoMemory) [[unlikely]] return fail("out of memory");
  if (status != InterruptsStatus::kOk) [[unlikely]] return fail("interrupt handler", interrupts_status_name(status));
  interrupts_->set_sink(this);
  return true;
}

bool AmdNavi1xDevice::create_psp() {
  const driver::DriverServices& services = context_.services;
  if (!layout_[Block::kMp0].present) [[unlikely]] return fail("no PSP in the IP layout");
  if (!fw_device_) fw_device_ = UniquePointer<AmdNavi1xFwDevice>::make(*services.allocator, *gc_, *gmc_, layout_, memory_.get());
  if (!fw_device_) [[unlikely]] return fail("out of memory");
  PspResult result = PspResult::kOk;
  psp_ = AmdNavi1xPsp::create(*services.allocator, *fw_device_, *services.time, fw_version(layout_[Block::kMp0].version), false, &result);
  if (!psp_) [[unlikely]] {
    if (result == PspResult::kNoMemory) return fail("out of memory");
    return fail("PSP", psp_result_name(result));
  }
  return true;
}

bool AmdNavi1xDevice::reset_running_chip() {
  const driver::DriverServices& services = context_.services;
  if (!create_psp()) [[unlikely]] return false;
  AmdNavi1xPciConfig pci(*services.pci, context_.pci_device.address, *services.time);
  // 15.6: BACO is usable with the power-play table's BACO or MACO capability, the PX strap, and the BACO feature enabled in the firmware the
  // previous driver left running. Without a video BIOS (or an SMU that answers) mode 1 is used.
  ResetInputs inputs;
  inputs.smu = true;   // mode 1 goes through the PSP on Navi 1x (its SMU has no Mode1Reset message)
  inputs.pci = true;
  AmdNavi1xSmu* smu = nullptr;
  bool no_memory = false;
  if (!facts_.chip->apu && vbios_ && create_smu(&no_memory)) {
    smu = smu_.get();
    VbiosPowerTables tables;
    uint8_t pptable[smu::pptable::kBytes];
    PowerTableInfo info;
    const bool table = facts_.vbios_found && find_power_tables(vbios_image_, &tables) == PowerTableError::kNone &&
                       build_pptable(facts_.chip->chip, tables, false, ByteView(pptable), &info) == PowerTableError::kNone;
    inputs.platform_baco = table && platform_baco(info.platform_caps, gc_->read(kRccBifStrap0));
    inputs.baco_feature_exists = true;   // the Navi10 back end has BACO (Navi1x.Smu.md section 2, bit 18)
    uint64_t enabled = 0;
    inputs.baco_feature_enabled = smu_->control().enabled_features(&enabled) == amd_fw::SmuStatus::Ok && ((enabled >> smu::feature::kBaco) & 1) != 0;
  }
  AmdNavi1xReset reset(*gc_, &pci, smu, psp_.get());
  ResetMethod method = choose_reset_method(*facts_.chip, inputs);
  ResetReport report = reset.reset(method, false);
  if (method == ResetMethod::kBaco && report.status != ResetStatus::kOk) [[unlikely]] {
    // 15.1: mode 1 when BACO fails.
    method = ResetMethod::kMode1;
    report = reset.reset(method, false);
  }
  if (report.status == ResetStatus::kPspFailed) [[unlikely]] {
    // 15.1: the PCI reset is the last resort when the PSP refuses.
    method = ResetMethod::kPci;
    report = reset.reset(method, false);
  }
  if (report.status != ResetStatus::kOk) [[unlikely]] return fail("reset failed", reset_status_name(report.status));
  facts_.reset_method = method;
  return true;
}

bool AmdNavi1xDevice::load_firmware() {
  // 7.1 step 4: with direct loading there is no PSP step (the graphics core loads its images in 7.3).
  if (firmware_->path() != LoadPath::kPsp) return true;
  const driver::DriverServices& services = context_.services;
  if (!psp_ && !create_psp()) [[unlikely]] return false;
  psp_firmware_ = create_psp_firmware(*services.allocator, *fw_device_, psp_->psp(), fw_version(layout_[Block::kMp0].version));
  if (!psp_firmware_) [[unlikely]] return fail("out of memory");
  PspLoadContext context;   // bare metal, a cold load (a resume runs start() again: section 7 from the top)
  psp_active_ = true;
  const PspLoadStatus status = psp_firmware_->load(*facts_.chip, *firmware_, context);
  if (status == PspLoadStatus::kNoMemory) [[unlikely]] return fail("out of memory");
  if (status == PspLoadStatus::kLoadFailed) [[unlikely]] {
    if (psp_firmware_->psp_result() == PspResult::kNoMemory) return fail("out of memory");
    FixedString<64> detail;
    if (!detail.append(psp_firmware_->failed_step()) || !detail.append(": ") || !detail.append(psp_result_name(psp_firmware_->psp_result())))
        [[unlikely]] {
      (void)detail.assign(psp_firmware_->failed_step());
    }
    return fail("PSP load", detail.c_str());
  }
  if (status != PspLoadStatus::kOk) [[unlikely]] return fail("PSP load", psp_load_status_name(status));
  facts_.firmware_loaded_by_psp = true;
  return true;
}

bool AmdNavi1xDevice::enable_clock_gating() {
  // 7.1 step 5, the blocks in the order of their bring-up (7.1 step 4). Each sequence checks the chip's own flags and IP versions, so a
  // chip without a feature (Cyan Skillfish: none at all) gets no write for it.
  const ChipInfo& chip = *facts_.chip;
  gating_applied_ = true;
  // 15.5: bus-interface medium-grain gating and light sleep (Navi 10 and 14).
  if ((chip.cg_flags & cg::kBifMgcg) != 0 && !nbio_->bif_medium_grain(true)) [[unlikely]] {
    return fail("clock gating", "NBIO SMN access refused");
  }
  if ((chip.cg_flags & cg::kBifLs) != 0 && !nbio_->bif_light_sleep(true)) [[unlikely]] {
    return fail("clock gating", "NBIO SMN access refused");
  }
  // 15.4: the memory hubs, then HDP.
  mmhub_clock_gating(*gc_, chip, true);
  athub_clock_gating(*gc_, chip, true);
  hdp_clock_gating(*gc_, chip, true);
  // 14.2/15.3: the IH's clock overrides released.
  if ((chip.cg_flags & cg::kIhCg) != 0 && interrupts_ && interrupts_->ih() != nullptr) interrupts_->ih()->clock_gating(true);
  // 15.4: the graphics core, in RLC safe mode. A request the RLC never acknowledged means the writes may have raced the RLC's own: the
  // device is not reported started (as for the golden registers of 7.4).
  if (facts_.graphics_running && gfx_clock_gating(*gc_, chip, true) == SafeModeStatus::kTimeout) [[unlikely]] {
    return fail("clock gating", "RLC safe mode timed out");
  }
  sdma_clock_gating(*gc_, chip, true);
  facts_.clock_gating = true;
  return true;
}

void AmdNavi1xDevice::disable_clock_gating() {
  if (!gating_applied_ || !gc_ || !facts_.chip) return;
  gating_applied_ = false;
  facts_.clock_gating = false;
  const ChipInfo& chip = *facts_.chip;
  // The reverse order of enable_clock_gating(). Nothing here can be refused in a way that changes what follows: the engines halt and the
  // blocks are taken down after it whatever the RLC or NBIO answered (a timed-out safe mode still sends its writes and its exit).
  sdma_clock_gating(*gc_, chip, false);
  if (facts_.graphics_running) (void)gfx_clock_gating(*gc_, chip, false);
  if ((chip.cg_flags & cg::kIhCg) != 0 && interrupts_ && interrupts_->ih() != nullptr) interrupts_->ih()->clock_gating(false);
  hdp_clock_gating(*gc_, chip, false);
  athub_clock_gating(*gc_, chip, false);
  mmhub_clock_gating(*gc_, chip, false);
  if (nbio_) {
    if ((chip.cg_flags & cg::kBifLs) != 0) (void)nbio_->bif_light_sleep(false);
    if ((chip.cg_flags & cg::kBifMgcg) != 0) (void)nbio_->bif_medium_grain(false);
  }
}

void AmdNavi1xDevice::stop_engines() {
#if defined(AMD_NAVI1X_GRAPHICS_DEVICE)
  graphics_device_ = UniquePointer<AmdNavi1xGraphicsDevice>();   // its memory back through the queue, before the queue and the ring go
#endif
  gd_queue_ = UniquePointer<AmdNavi1xGdRingQueue>();
  facts_.graphics_device_ready = false;
  detach_screen();   // the output put out while the engine still runs
  if (display_) display_->stop();   // its interrupts off and the HPD pins disabled; the object lives until the interrupt ring is off
  facts_.display_running = false;
  disable_clock_gating();   // un-gated while the engines and the RLC still run
  video_ = UniquePointer<AmdNavi1xVideo>();   // JPEG and VCN stopped and powered down through the SMU, the doorbell range closed
  facts_.video_running = false;
  sdma_ = UniquePointer<AmdNavi1xSdmaQueues>();   // the GART flush back on the direct path first (its destructor)
  if (gmc_) gmc_->set_kiq(nullptr, nullptr);
  gfx_ = UniquePointer<AmdNavi1xGfx>();
  facts_.sdma_running = false;
  facts_.graphics_running = false;
}

bool AmdNavi1xDevice::bring_up_sdma() {
  const driver::DriverServices& services = context_.services;
  sdma_ = UniquePointer<AmdNavi1xSdmaQueues>::make(*services.allocator, *gc_, *gmc_, *memory_, *writeback_, *doorbells_, *services.time);
  if (!sdma_) [[unlikely]] return fail("out of memory");
  SdmaQueuesSetup setup;
  setup.chip = facts_.chip;
  setup.path = firmware_->path();
  setup.firmware = firmware_.get();
  setup.gart_pde = memory_->gart_base_pde();
  facts_.sdma = sdma_->start(setup);
  if (!facts_.sdma.ok()) [[unlikely]] {
    if (facts_.sdma.no_memory) return fail("out of memory");
    FixedString<64> detail;
    bool ok = detail.append(sdma_queues_step_name(facts_.sdma.step));
    if (ok && facts_.sdma.status != SdmaStatus::kOk) ok = detail.append(": ") && detail.append(sdma_status_name(facts_.sdma.status));
    if (!ok) [[unlikely]] (void)detail.assign(sdma_queues_step_name(facts_.sdma.step));
    return fail("SDMA", detail.c_str());
  }
  facts_.sdma_running = true;
  return true;
}

void AmdNavi1xDevice::prepare_display() {
  display_present_ = false;
  const uint8_t strap = facts_.chip->apu ? 0 : strap_revision(gc_->read(reg::nbio::kRccDev0Epf0Strap0), false);
  const uint8_t revision = external_revision(*facts_.chip, strap);
  if (display_identity(*facts_.chip, layout_, context_.pci_device.device_id, revision, &display_identity_) != amd_display::AmdDisplayStatus::Ok) {
    return;   // no DCN 2.0 block in the layout (Cyan Skillfish's fixed layout): no display
  }
  amd_display::AmdDisplayResources resources;
  if (!amd_display::amd_display_resources(display_identity_.identity, &resources)) [[unlikely]] return;
  display_sources_ = display_irq_sources(display_identity_.identity.version, resources.otgs);
  display_present_ = true;
}

graphics::IGraphicsDevice* AmdNavi1xDevice::graphics_device() {
#if defined(AMD_NAVI1X_GRAPHICS_DEVICE)
  return started_ && facts_.graphics_device_ready && graphics_device_ ? graphics_device_.get() : nullptr;
#else
  return nullptr;   // AArch64: graphics::IGraphicsDevice carries floats, which this kernel is built without (status file)
#endif
}

void AmdNavi1xDevice::bring_up_graphics_device() {
#if defined(AMD_NAVI1X_GRAPHICS_DEVICE)
  const driver::DriverServices& services = context_.services;
  amd_core::AmdCoreRing* ring = gfx_ ? gfx_->gfx_ring() : nullptr;
  if (ring == nullptr || !ring->ready() || !memory_ || !writeback_) [[unlikely]] {
    facts_.graphics_device = "no graphics ring";
    return;
  }
  gd_queue_ = UniquePointer<AmdNavi1xGdRingQueue>::make(*services.allocator, *services.allocator, *memory_, *ring, *writeback_, *services.time);
  if (!gd_queue_ || !gd_queue_->init()) [[unlikely]] {
    facts_.graphics_device = gd_queue_ ? gd_queue_status_name(gd_queue_->last_status()) : "out of memory";
    gd_queue_ = UniquePointer<AmdNavi1xGdRingQueue>();
    return;
  }
  GdChip chip;
  chip.info = facts_.chip;
  chip.config = gfx_->config();
  chip.me_feature_version = firmware_ ? firmware_->versions().me_feature : 0;
  graphics_device_ = UniquePointer<AmdNavi1xGraphicsDevice>::make(*services.allocator, *services.allocator, chip, *gd_queue_);
  if (!graphics_device_ || !graphics_device_->initialize()) [[unlikely]] {
    facts_.graphics_device = graphics_device_ ? "initialisation refused" : "out of memory";
    graphics_device_ = UniquePointer<AmdNavi1xGraphicsDevice>();
    gd_queue_ = UniquePointer<AmdNavi1xGdRingQueue>();
    return;
  }
  graphics_device_->set_screen(facts_.screen_lit && screen_ ? screen_.get() : nullptr);
  facts_.graphics_device_ready = true;
  facts_.graphics_device = "running";
#else
  facts_.graphics_device = "not on AArch64";
#endif
}

void AmdNavi1xDevice::bring_up_display() {
  const driver::DriverServices& services = context_.services;
  DisplayStart& out = facts_.display;
  out = DisplayStart{};
  facts_.display_running = false;
  if (!display_present_ || facts_.chip->apu) return;   // kAbsent: Cyan Skillfish's image is not read by this unit
  if (!facts_.vbios_found) {
    out.step = DisplayStartStep::kNoVbios;
    return;
  }
  amd_display::AmdDisplayResources resources;
  if (!amd_display::amd_display_resources(display_identity_.identity, &resources)) [[unlikely]] return;
  const uint32_t transmitters = resources.dig_link_encoders != 0 ? resources.dig_link_encoders : resources.stream_encoders;
  display_host_ = UniquePointer<AmdNavi1xAtomHost>::make(*services.allocator, *mmio_, services.pci, context_.pci_device.address);
  if (display_host_) {
    display_vbios_ = UniquePointer<AmdNavi1xDisplayVbios>::make(*services.allocator, vbios_image_, *display_host_, *services.time,
                                                                *services.allocator, resources.otgs, transmitters);
  }
  UniquePointer<amd_atom::AtomFwDisplayInfo> info = UniquePointer<amd_atom::AtomFwDisplayInfo>::make(*services.allocator);
  if (!display_vbios_ || !info) [[unlikely]] {
    out.step = DisplayStartStep::kOutOfMemory;
    return;
  }
  out.vbios_error = display_vbios_->open();
  if (out.vbios_error != amd_atom::AtomError::None) [[unlikely]] {
    out.step = out.vbios_error == amd_atom::AtomError::OutOfMemory ? DisplayStartStep::kOutOfMemory : DisplayStartStep::kVbios;
    return;
  }
  out.vco_source = display_vbios_->clocks().vco_source;
  // DC_GPIO_HPD_A's absolute dword: segment 2 of the display block.
  const uint32_t hpd_a = display_identity_.segments.base[kDcGpioHpdASegment] + kDcGpioHpdADword;
  out.vbios_error = display_links(vbios_image_, transmitters, hpd_a, *info, &display_links_);
  if (out.vbios_error != amd_atom::AtomError::None) [[unlikely]] {
    out.step = DisplayStartStep::kLinks;
    return;
  }
  out.links = display_links_.count;
  out.skipped_paths = display_links_.skipped;
  display_ = UniquePointer<AmdNavi1xDisplayEngine>::make(*services.allocator, *registers_, *services.time, display_identity_, *display_vbios_);
  if (!display_) [[unlikely]] {
    out.step = DisplayStartStep::kOutOfMemory;
    return;
  }
  DisplayEngineSetup setup;
  setup.chip = facts_.chip;
  setup.crystal_khz = display_vbios_->clocks().crystal_khz;
  setup.dentist_vco_khz = display_vbios_->clocks().dentist_vco_khz;
  setup.links = &display_links_;
  setup.smu = power_ ? static_cast<IAmdNavi1xDisplaySmu*>(power_.get()) : nullptr;
  if (display_->start(setup, &out.engine) != amd_display::AmdDisplayStatus::Ok) [[unlikely]] {
    out.step = DisplayStartStep::kEngine;
    return;   // the object stays (stopped) until teardown: the interrupt thread may still look at it
  }
  out.step = DisplayStartStep::kNone;
  facts_.display_running = true;
  bring_up_screen();
}

void AmdNavi1xDevice::detach_screen() {
  if (screen_) screen_->detach();
  facts_.screen_lit = false;
  if (screen_buffer_.valid() && memory_) memory_->release(screen_buffer_);
  screen_buffer_ = amd_fw::GpuBuffer{};
}

void AmdNavi1xDevice::bring_up_screen() {
  const driver::DriverServices& services = context_.services;
  facts_.screen_lit = false;
  facts_.screen = ScreenStatus::kDetached;
  if (!memory_ || !display_ || !display_vbios_) [[unlikely]] return;
  if (!memory_->allocate(kScanoutSurfaceBytes, kScanoutSurfaceAlignment, amd_fw::Placement::Vram, &screen_buffer_)) [[unlikely]] {
    facts_.screen = ScreenStatus::kOutOfMemory;
    return;
  }
  const bool first = !screen_;
  if (first) {
    screen_ = UniquePointer<AmdNavi1xScreen>::make(*services.allocator, *services.allocator, *services.time, name_.c_str());
    if (!screen_) [[unlikely]] {
      facts_.screen = ScreenStatus::kOutOfMemory;
      detach_screen();
      return;
    }
  }
  ScreenAttachment a;
  a.engine = display_.get();
  a.vbios = display_vbios_.get();
  a.links_control = display_vbios_.get();
  a.smu = power_ ? static_cast<IAmdNavi1xDisplaySmu*>(power_.get()) : nullptr;
  a.links = &display_links_;
  a.dccg_reference_khz = display_vbios_->clocks().crystal_khz;
  a.dentist_vco_khz = display_vbios_->clocks().dentist_vco_khz;
  a.memory.surface = screen_buffer_.cpu.first(kScanoutSurfaceBytes);
  a.memory.surface_mc = screen_buffer_.gpu_address;
  const uint64_t bar = services.pci->memory_bar(context_.pci_device.address, kVramBar);
  a.memory.bus_address = bar != 0 && screen_buffer_.vram_physical < vram_cpu_.size() ? bar + screen_buffer_.vram_physical : 0;
  a.memory.vram_bytes = facts_.vram_bytes;
  a.memory.has_pci = true;
  a.memory.pci = context_.pci_device.address;
  // A screen that was lit lights the same display again; a new one lights its primary connector.
  const bool attached = screen_->attach(a);
  const bool lit = attached && (screen_->lit() || screen_->initialize());
  facts_.screen = screen_->last_status();
  facts_.screen_lit = lit;
  if (!lit && first) {
    // Nothing lit at the first start: no screen is offered (the firmware's framebuffer stays the display).
    screen_->detach();
    screen_ = UniquePointer<AmdNavi1xScreen>();
    if (screen_buffer_.valid() && memory_) memory_->release(screen_buffer_);
    screen_buffer_ = amd_fw::GpuBuffer{};
  }
}

void AmdNavi1xDevice::bring_up_video() {
  const driver::DriverServices& services = context_.services;
  facts_.video_running = false;
  if (power_ == nullptr) {
    facts_.video.step = VideoStep::kPower;   // no SMU to power the blocks up
    return;
  }
  video_ = UniquePointer<AmdNavi1xVideo>::make(*services.allocator, *registers_, *doorbells_, *services.time, *memory_, *power_);
  if (!video_) [[unlikely]] {
    facts_.video.step = VideoStep::kOutOfMemory;
    return;
  }
  const BlockLayout& vcn = layout_[Block::kVcn];
  VideoInputs inputs;
  inputs.chip = facts_.chip;
  inputs.vcn_present = vcn.present && vcn.base_count >= kVcnSegments;
  for (uint32_t i = 0; i < kVcnSegments; ++i) inputs.vcn_bases[i] = vcn.base[i];
  inputs.gb_addr_config = gc_->read(reg::gc::kGbAddrConfig);
  inputs.psp_vcn_address = psp_firmware_ ? psp_firmware_->image_address(amd_fw::UcodeId::Vcn) : 0;
  inputs.vcn_ucode_bytes = static_cast<uint32_t>(firmware_->vcn().size());
  if (video_->start(inputs, &facts_.video) == VideoStep::kNone) {
    facts_.video_running = true;
    return;
  }
  video_ = UniquePointer<AmdNavi1xVideo>();
}

bool AmdNavi1xDevice::bring_up_graphics(bool* started) {
  *started = false;
  const driver::DriverServices& services = context_.services;
  // 7.5: the shader-array layout from the chip's GC information. Cyan Skillfish has none (no gpu_info file in linux-firmware, and the
  // discovery GC record as amd_core parses it carries no scan-converter or packer counts): the graphics core is not started there.
  GfxSetup setup;
  if (!layout_from_gc_info(*facts_.chip, &setup.layout)) return true;
  setup.chip = facts_.chip;
  setup.path = firmware_->path();
  setup.firmware = firmware_.get();
  setup.compute_rings = kKernelComputeRings;
  setup.with_spm = true;
  setup.gfxoff_used = power_ && power_->feature_enabled(smu::feature::kGfxoff);   // 15.4: the RLC-SMU handshake stays enabled for GFXOFF
  gfx_ = UniquePointer<AmdNavi1xGfx>::make(*services.allocator, *gc_, *gmc_, *memory_, *writeback_, *doorbells_);
  if (!gfx_) [[unlikely]] return fail("out of memory");
  facts_.graphics = gfx_->start(setup);
  if (!facts_.graphics.ok()) [[unlikely]] {
    if (facts_.graphics.status == GfxStatus::kNoMemory) return fail("out of memory");
    FixedString<64> detail;
    if (!detail.append(gfx_step_name(facts_.graphics.step)) || !detail.append(": ") ||
        !detail.append(gfx_status_name(facts_.graphics.status))) [[unlikely]] {
      (void)detail.assign(gfx_step_name(facts_.graphics.step));
    }
    return fail("graphics", detail.c_str());   // teardown() keeps facts_: the failing step stays readable
  }
  facts_.graphics_running = true;
  // 9.5: with the KIQ ready, the TLB flushes are issued through it.
  gmc_->set_kiq(gfx_->kiq(), gfx_->kiq_ring());
  *started = true;
  return true;
}

bool AmdNavi1xDevice::start() {
  bool reset_done = false;
  if (start_once(true, &reset_done)) return true;
  if (!reset_done) return false;
  // 15.1: the chip was reset; section 7 runs again from the top on a chip in its reset state.
  const ResetMethod method = facts_.reset_method;
  bool again = false;
  const bool started = start_once(false, &again);
  facts_.reset_on_start = true;
  facts_.reset_method = method;
  return started;
}

bool AmdNavi1xDevice::start_once(bool reset_allowed, bool* reset_done) {
  *reset_done = false;
  teardown();
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci) [[unlikely]] return fail("missing services");
  const PciDeviceInfo& pci = context_.pci_device;
  facts_ = DeviceFacts();
  facts_.chip = pci.vendor_id == kAmdVendorId ? chip_for_device(pci.device_id) : nullptr;
  if (facts_.chip == nullptr) [[unlikely]] return fail("not a Navi 1x device");
  facts_.pci_revision = static_cast<uint8_t>(services.pci->read32(pci.address, kPciRevision) & 0xFFu);
  if (!map_windows()) [[unlikely]] return false;

  mmio_ = UniquePointer<amd_core::AmdCoreMmio>::make(*services.allocator, *registers_, *services.time);
  if (!mmio_) [[unlikely]] return fail("out of memory");
  gc_ = UniquePointer<AmdNavi1xGc>::make(*services.allocator, *mmio_);
  discovery_binary_ = UniquePointer<ByteBuffer>::make(*services.allocator, *services.allocator);
  discovery_table_ = UniquePointer<amd_core::DiscoveryTable>::make(*services.allocator);
  if (!gc_ || !discovery_binary_ || !discovery_table_) [[unlikely]] return fail("out of memory");
  if (gc_->read(reg::nbio::kRccDev0Epf0RccConfigMemsize) == kAllOnes) [[unlikely]] return fail("not answering");

  // 7.1 step 1: the IP layout.
  DiscoverInputs inputs;
  inputs.identity.vendor = pci.vendor_id;
  inputs.identity.device = pci.device_id;
  inputs.identity.revision = facts_.pci_revision;
  inputs.identity.class_code = pci.class_code;
  inputs.identity.subclass = pci.subclass;
  inputs.firmware = services.firmware;
  const DiscoveryReport report = discover(*mmio_, inputs, *discovery_binary_, *discovery_table_, &layout_);
  if (report.status != DiscoveryStatus::kOk) [[unlikely]] {
    if (report.status == DiscoveryStatus::kLoadFailed && report.load.error == amd_core::DiscoveryLoadError::kOutOfMemory) {
      return fail("out of memory");
    }
    return fail("IP discovery", discovery_status_name(report.status));
  }

  // 15.1: a PSP that already runs means a previous driver left the chip initialised. It is reset once the memory layer exists (the PSP's
  // buffers live there); a chip that still reads as initialised after the reset is not started.
  const bool running = reset_needed(*gc_, *facts_.chip);
  if (running && !reset_allowed) [[unlikely]] return fail("still initialised after a reset");

  // Section 8: every image, before the device is changed.
  if (!read_firmware()) [[unlikely]] return false;
  // 7.1 step 3: the video BIOS and the post (discrete chips).
  if (!read_vbios_and_post(!reset_allowed, running)) [[unlikely]] return false;

  // 7.2: NBIO.
  // The whole family takes the NBIO 2.3 code (Navi1x.md opening and 1.3 note 4; Cyan Skillfish's 2.1.1 included): its layout, its bases.
  const amd_core::reg::NbioLayout* nbio_layout = amd_core::nbio_layout(amd_core::IpVersion{2, 3, 0, 0, 0});
  if (nbio_layout == nullptr) [[unlikely]] return fail("no NBIO layout");
  nbio_core_ = UniquePointer<amd_core::AmdCoreNbio>::make(*services.allocator, *mmio_, *nbio_layout,
                                                         ArrayView<const uint32_t>(reg::nbio::kSegmentBases));
  if (!nbio_core_) [[unlikely]] return fail("out of memory");
  nbio_ = UniquePointer<AmdNavi1xNbio>::make(*services.allocator, *mmio_, *nbio_core_);
  if (!nbio_) [[unlikely]] return fail("out of memory");
  // ASPM stays as the firmware left it: the platform's LTR and removable-slot facts come from the PCI layer, which lends none yet.
  if (nbio_->hardware_init(facts_.chip->chip, false, false, false, false) != NbioInitStatus::kOk) [[unlikely]] {
    return fail("NBIO initialisation failed");
  }

  // 9.1 to 9.3: the memory controller.
  if (!bring_up_memory()) [[unlikely]] return false;
  if (nbio_->late_init(doorbell_bus_) != NbioInitStatus::kOk) [[unlikely]] return fail("doorbell aperture refused");

  if (running) [[unlikely]] {
    if (!reset_running_chip()) return false;
    teardown();
    *reset_done = true;
    return false;
  }

  // 7.1 step 4: the interrupt handler (bare metal: before the PSP), then the PSP loads every image.
  if (!bring_up_interrupts()) [[unlikely]] return false;
  if (!load_firmware()) [[unlikely]] return false;
  // 7.1 step 7: the SMU (15.6). Then step 8: graphics.
  if (!bring_up_power()) [[unlikely]] return false;
  bool graphics = false;
  if (!bring_up_graphics(&graphics)) [[unlikely]] return false;
  if (!bring_up_sdma()) [[unlikely]] return false;
  // 13: VCN and JPEG (their power gating is the SMU's, their clock gating the engines' own start).
  bring_up_video();
  // 12: the display engine (DisplayCore 7.2), after the SMU it asks for clocks and watermark ranges.
  bring_up_display();
  // 4.3: the 3D device on the graphics ring (and the screen present() copies into).
  if (graphics) bring_up_graphics_device();
  // 7.1 step 5 (late): clock gating; the SMU-owned power gating (ATHUB, VCN, JPEG) came up with the SMU features. Display is not driven.
  if (!enable_clock_gating()) [[unlikely]] return false;
  // 7.1 step 12: GFXOFF allowed, the register side first (15.4), when the SMU enabled the feature and the graphics core runs.
  if (graphics && power_ && power_->feature_enabled(smu::feature::kGfxoff)) {
    gfx_power_gating(*gc_, true);
    if (power_->allow_gfxoff() != amd_fw::SmuStatus::Ok) [[unlikely]] return fail("SMU", "AllowGfxOff refused");
    facts_.gfxoff_allowed = true;
  }

  // Section 17: the INFO answers from the state reached.
  if (!build_info()) [[unlikely]] return false;

  name_.clear();
  if (!name_.append("AMD ") || !name_.append(facts_.chip->name) || !name_.append(" (RDNA)")) [[unlikely]] {
    (void)name_.assign(facts_.chip->name);
  }
  if (facts_.power_running) {
    const char* status = !graphics                ? kStatusSmuNoGcLayout
                         : facts_.display_running ? (facts_.video_running ? kStatusAllRunning : kStatusGraphicsSmuDisplayRunning)
                         : facts_.video_running   ? kStatusGraphicsSmuVideoRunning
                                                  : kStatusGraphicsAndSmuRunning;
    (void)status_.assign(status);
  } else {
    (void)status_.assign(graphics ? kStatusGraphicsRunning : kStatusNoGcLayout);
  }
  started_ = true;
  return true;
}

void AmdNavi1xDevice::stop() {
  teardown();
  screen_ = UniquePointer<AmdNavi1xScreen>();   // detached by teardown(); the driver goes away
  (void)status_.assign("stopped");
}

bool AmdNavi1xDevice::suspend() {
  // FirmwarePspSmu.md 7.2: the PSP's TAs, ASD and TMR set-up go down and its ring stops; then the interrupt ring stops and the hubs stop
  // translating, before the memory goes to sleep. resume() runs the sequence again (with the reset of 15.1 if the sOS stayed alive).
  // GFXOFF disallowed first (no graphics MMIO while it may be active); SDMA and the graphics core next: their engines halted and their
  // buffers given back (resume() brings them up again from the top); then the SMU's tables and interrupts.
  info_ = UniquePointer<AmdNavi1xInfoDevice>();   // its snapshot describes engines that stop now; resume() builds it again
  info_power_ = UniquePointer<AmdNavi1xInfoPower>();
  if (power_) (void)power_->disallow_gfxoff();
  facts_.gfxoff_allowed = false;
  stop_engines();
  if (power_) power_->stop();
  facts_.power_running = false;
  bool psp_stopped = true;
  if (psp_firmware_ && psp_active_) {
    psp_stopped = psp_firmware_->suspend_firmware() == PspResult::kOk;
    psp_active_ = false;
  }
  if (interrupts_) interrupts_->stop();
  if (gmc_ && gmc_->enabled()) gmc_->disable();
  (void)status_.assign(psp_stopped ? "suspended" : "suspended; the PSP refused to suspend");
  return psp_stopped;
}

bool AmdNavi1xDevice::resume() {
  // Power was lost: the memory controller and NBIO lost their state. Start over (the firmware is read again from the cache of the source).
  return start();
}

constexpr uint32_t kLegacyBiosScratch0 = 0x05C9;   // FirmwarePspSmu: BIOS_SCRATCH_0 on legacy images

void AmdNavi1xDevice::on_interrupt(const IhClassified& event, const amd_core::IvEntry& iv) {
  if (event.event == IhEvent::kDisplay) {
    // The engine lives until the interrupt ring is off; it answers nothing before its start() finished or after stop(). The context id of
    // a display entry is the first source-data word (DisplayCore.md 14).
    AmdNavi1xDisplayEngine* display = display_ ? display_.get() : nullptr;
    if (display == nullptr) return;
    const Optional<AmdNavi1xDisplayEngine::Event> seen = display->handle_interrupt(iv.client, iv.source, iv.data[0]);
    AmdNavi1xScreen* screen = screen_ ? screen_.get() : nullptr;   // lives until stop(), after the interrupt ring is off
    if (seen && seen->irq.kind == amd_display::AmdDisplayIrqKind::Hpd && screen != nullptr) screen->note_hotplug();
    return;
  }
  if (event.event != IhEvent::kThermal && event.event != IhEvent::kSmu) return;
  AmdNavi1xPower* power = power_ ? power_.get() : nullptr;   // lives until the interrupt ring is off (teardown)
  if (power != nullptr) (void)power->handle_interrupt(iv);
}

void AmdNavi1xDevice::read_vbios(bool posted) {
  facts_.vbios_found = false;
  if (facts_.chip->apu) return;   // Cyan Skillfish: no power-play table (15.6); its image is not needed by this unit
  const driver::DriverServices& services = context_.services;
  vbios_ = UniquePointer<ByteBuffer>::make(*services.allocator, *services.allocator);
  if (!vbios_) [[unlikely]] return;
  const amd_atom::AtomFetchResult result = fetch_vbios(*registers_, posted ? ConstByteView(vram_cpu_) : ConstByteView(), layout_, posted, *vbios_,
                                                       &vbios_image_);
  facts_.vbios_found = result.ok();
  facts_.vbios_source = static_cast<uint8_t>(result.source);
}

bool AmdNavi1xDevice::create_smu(bool* no_memory) {
  *no_memory = false;
  if (smu_) return true;
  const driver::DriverServices& services = context_.services;
  if (!fw_device_) fw_device_ = UniquePointer<AmdNavi1xFwDevice>::make(*services.allocator, *gc_, *gmc_, layout_, memory_.get());
  if (!fw_device_) [[unlikely]] {
    *no_memory = true;
    return false;
  }
  if (!smu_setup(*fw_device_, *facts_.chip, context_.pci_device.device_id, layout_, &smu_setup_)) [[unlikely]] return false;
  // BIOS_SCRATCH_0 from firmware_info (bios_scratch_reg_startaddr); the legacy 0x05C9 without an image.
  uint32_t scratch0 = kLegacyBiosScratch0;
  amd_atom::AtomFirmwareInfo info;
  if (facts_.vbios_found && amd_atom::read_firmware_info(vbios_image_, &info) == amd_atom::AtomError::None && info.scratch_base != 0) {
    scratch0 = info.scratch_base;
  }
  smu_ = UniquePointer<AmdNavi1xSmu>::make(*services.allocator, *fw_device_, *services.time, smu_setup_, scratch0);
  *no_memory = !smu_;
  return static_cast<bool>(smu_);
}

bool AmdNavi1xDevice::bring_up_power() {
  facts_.power_running = false;
  facts_.power = PowerReport{};
  PowerSetup setup;
  setup.pci_device = context_.pci_device.device_id;
  setup.pci_revision = facts_.pci_revision;
  setup.strap_revision = facts_.chip->apu ? 0 : strap_revision(gc_->read(reg::nbio::kRccDev0Epf0Strap0), false);
  if (!facts_.chip->apu) {
    // A discrete chip needs the power-play table of its video BIOS. Without one the SMU keeps the state the VBIOS left (boot clocks, no
    // DPM, no GFXOFF): the status says so and the rest of section 7 runs.
    if (!facts_.vbios_found) return true;
    const PowerTableError found = find_power_tables(vbios_image_, &setup.tables);
    if (found != PowerTableError::kNone) [[unlikely]] return fail("power-play table", power_table_error_name(found));
    vbios_boot_clocks(vbios_image_, &setup.boot);
  }
  bool no_memory = false;
  if (!create_smu(&no_memory)) [[unlikely]] return no_memory ? fail("out of memory") : fail("SMU", "no SMU for this MP1 version");
  const driver::DriverServices& services = context_.services;
  power_ = UniquePointer<AmdNavi1xPower>::make(*services.allocator, *fw_device_, *services.time, *smu_, smu_setup_, *facts_.chip);
  if (!power_) [[unlikely]] return fail("out of memory");
  const amd_fw::SmuStatus status = power_->start(setup, &facts_.power);
  if (status != amd_fw::SmuStatus::Ok) [[unlikely]] {
    FixedString<64> detail;
    if (!detail.append(power_step_name(facts_.power.failed_step)) || !detail.append(": ") || !detail.append(amd_fw::smu_status_name(status)))
        [[unlikely]] {
      (void)detail.assign(power_step_name(facts_.power.failed_step));
    }
    return fail("SMU", detail.c_str());
  }
  facts_.power_running = true;
  return true;
}

bool AmdNavi1xDevice::build_info() {
  if (!facts_.graphics_running || !gfx_) return true;   // no GC configuration to describe: no INFO device (Cyan Skillfish)
  const driver::DriverServices& services = context_.services;
  const ChipInfo& chip = *facts_.chip;
  InfoChipInput input;
  input.device_id = context_.pci_device.device_id;
  input.pci_revision = facts_.pci_revision;
  input.strap_revision = chip.apu ? 0 : strap_revision(gc_->read(reg::nbio::kRccDev0Epf0Strap0), false);
  // The GPU counter's clock is the crystal of the video BIOS's display tables (dce_refclk, 27 MHz when the table leaves it 0).
  amd_atom::AtomDisplayClocks clocks;
  if (facts_.vbios_found && amd_atom::read_display_clocks(vbios_image_, &clocks) == amd_atom::AtomError::None) {
    input.xclk_10khz = clocks.crystal_10khz;
  }
  // The harvested GL2 channels: CGTS_TCC_DISABLE and CGTS_USER_TCC_DISABLE, TCC_DISABLE [31:16] with HI_TCC_DISABLE [15:8] above it.
  const uint32_t tcc = gc_->read(reg::gc::kCgtsTccDisable) | gc_->read(reg::gc::kCgtsUserTccDisable);
  input.tcc_disabled_mask = uint64_t{reg::gc::kCgtsTccDisable_TccDisable.take(tcc)} |
                            (uint64_t{reg::gc::kCgtsTccDisable_HiTccDisable.take(tcc)} << 16);

  InfoSnapshot snapshot;
  if (info_device_state(chip, chip.gc_info, gfx_->config(), input, snapshot.state) != InfoStatus::kOk) [[unlikely]] {
    return fail("INFO", "GC configuration not describable");
  }
  amd_core::PageTableGeometry geometry;
  if (page_geometry(&geometry)) snapshot.state.max_pfn = geometry.max_pfn;
  snapshot.firmware = firmware_->versions();
  snapshot.accel_working = facts_.graphics_running && facts_.sdma_running;
  snapshot.gfx_ready = facts_.graphics_running;
  snapshot.sdma_ready = facts_.sdma_running;
  snapshot.vcn_ready = snapshot.jpeg_ready = facts_.video_running;
  // No ring is open to user submissions: the unit has no command-submission path for user mode (graphics_device() is not offered), so
  // user_rings stays 0 for every IP type rather than announcing rings nobody can submit to.
  snapshot.memory.real_vram = facts_.vram_bytes;
  snapshot.memory.visible_vram = facts_.visible_vram_bytes;
  snapshot.memory.gtt_size = kDefaultGartBytes;
  snapshot.memory.vram_manager_used = false;   // no user-mode VRAM manager: usage reads 0
  if (vbios_ && facts_.vbios_found) snapshot.vbios = vbios_->view();
  if (power_) {
    info_power_ = UniquePointer<AmdNavi1xInfoPower>::make(*services.allocator, *power_, chip, facts_.pci_revision);
    if (!info_power_) [[unlikely]] return fail("out of memory");
  }
  info_ = UniquePointer<AmdNavi1xInfoDevice>::make(*services.allocator, chip, *gc_, info_power_ ? info_power_.get() : nullptr, snapshot);
  if (!info_) [[unlikely]] return fail("out of memory");
  return true;
}

}  // namespace hardware::amd_navi1x
