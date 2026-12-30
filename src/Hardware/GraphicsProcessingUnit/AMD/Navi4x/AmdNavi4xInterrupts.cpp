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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDoorbell.hpp"

namespace hardware::amd_navi4x {
namespace {

struct Name {
  uint8_t id;
  const char* name;
};
constexpr Name kClients[] = {{0x00, "IH"},  {0x02, "ATHUB"}, {0x03, "BIF"},  {0x04, "DCN"},   {0x05, "ISP"},       {0x06, "MP3"},
                             {0x07, "RLC"}, {0x0A, "GFX"},   {0x0B, "IMU"},  {0x0E, "VCN1"},  {0x0F, "THM"},       {0x10, "VCN"},
                             {0x11, "VPE1"}, {0x12, "VMC"},  {0x14, "GRBM_CP"}, {0x16, "ROM_SMUIO"}, {0x17, "DF"}, {0x18, "VPE"},
                             {0x19, "PWR"}, {0x1A, "LSDMA"}, {0x1B, "UTCL2"}, {0x1E, "MP0"},  {0x1F, "MP1"}};
// The sources of the GFX and GRBM_CP clients (14.3: the table and the paragraph below it).
constexpr Name kGfxSources[] = {
    {0, "UTCL2 page fault"},          {1, "UTCL2 data poisoning"},     {10, "memory access monitor"},     {48, "SDMA atomic return done"},
    {49, "SDMA trap"},                {50, "SDMA register write"},     {51, "SDMA context empty"},        {52, "SDMA preempt"},
    {53, "SDMA IB preempt"},          {54, "SDMA doorbell invalid"},   {55, "SDMA queue hang"},           {56, "SDMA atomic time-out"},
    {57, "SDMA poll time-out"},       {58, "SDMA page time-out"},      {59, "SDMA page null"},            {60, "SDMA page fault"},
    {61, "SDMA VM hole"},             {62, "SDMA ECC"},                {63, "SDMA frozen"},               {64, "SDMA SRAM ECC"},
    {65, "SDMA semaphore time-out"},  {66, "SDMA semaphore time-out"}, {70, "SDMA user queue fence"},     {128, "RLC fatal error"},
    {177, "CP generic"},              {180, "CP reserved-bit error"},  {181, "CP end of pipe"},           {183, "CP bad opcode"},
    {184, "CP privileged register"},  {185, "CP privileged instruction"}, {186, "CP wait-memory semaphore fault"},
    {187, "CP context empty"},        {188, "CP context busy"},        {192, "CP wait-register poll time-out"},
    {193, "CP signal incomplete"},    {194, "CP preempt acknowledge"}, {195, "CP general protection fault"},
    {196, "CP GDS allocation error"}, {197, "CP ECC error"},           {199, "CP compute query status"},  {200, "CP VM doorbell"},
    {201, "CP FUE error"},            {202, "RLC streaming performance monitor"}, {232, "GRBM read time-out"},
    {233, "GRBM GUI idle"},           {239, "SQ interrupt"}};

template <uint64_t N>
const char* find(const Name (&table)[N], uint8_t id) {
  for (const Name& n : table) {
    if (n.id == id) return n.name;
  }
  return nullptr;
}

// The IH rings live in a DmaBuffer: page-aligned memory whose size is a multiple of the page, so it is a valid array of 32-bit words
// for as long as the buffer is held (the ring object is destroyed before its buffer).
ArrayView<uint32_t> words_of(const driver::DmaBuffer& buffer) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(buffer.view().data()), buffer.size() / 4);
}

constexpr uint32_t kClockOverrides = reg::kIhClkCtrl_DbusMuxClkSoftOverride.mask() | reg::kIhClkCtrl_OsssysShareClkSoftOverride.mask() |
                                     reg::kIhClkCtrl_LimitSmnClkSoftOverride.mask() | reg::kIhClkCtrl_DynClkSoftOverride.mask() |
                                     reg::kIhClkCtrl_RegClkSoftOverride.mask();

}  // namespace

const char* ih_client_name(uint8_t client) { return find(kClients, client); }

const char* ih_source_name(uint8_t client, uint8_t source) {
  if (client != ih_client::kGfx && client != ih_client::kGrbmCp) return nullptr;
  return find(kGfxSources, source);
}

IrqDecoded classify_irq(const amd_core::IvEntry& iv) {
  IrqDecoded d;
  const uint8_t ring = iv.ring_id;
  if (iv.client == ih_client::kGrbmCp) {
    d.pipe = ring & 3;
    d.me = (ring >> 2) & 3;
    d.queue = (ring >> 4) & 7;
    switch (iv.source) {
      case ih_source::kCpEndOfPipe:
        d.kind = d.me == amd_core::kCpMeMes ? IrqKind::kMesDebug : IrqKind::kCpEndOfPipe;
        d.doorbell_offset = iv.data[0];
        break;
      case ih_source::kCpBadOpcode: d.kind = IrqKind::kCpBadOpcode; break;
      case ih_source::kCpPrivilegedRegister: d.kind = IrqKind::kCpPrivilegedRegister; break;
      case ih_source::kCpPrivilegedInstruction: d.kind = IrqKind::kCpPrivilegedInstruction; break;
      default: break;
    }
    return d;
  }
  if (iv.client == ih_client::kGfx) {
    switch (iv.source) {
      case ih_source::kSdmaTrap:
        d.kind = IrqKind::kSdmaTrap;
        d.sdma_queue = ring & 0xF;
        d.sdma_engine = ring >> 4;
        break;
      case ih_source::kSdmaUserFence:
        d.kind = IrqKind::kSdmaUserFence;
        d.doorbell_offset = reg::kSdma0Queue0DoorbellOffset_Offset.take(iv.data[0]);
        break;
      case ih_source::kGfxhubFault: d.kind = IrqKind::kGfxhubFault; break;
      default: break;
    }
    return d;
  }
  const bool mmhub_fault = iv.client == ih_client::kVmc && iv.source == ih_source::kMmhubFault;
  const bool ecc = iv.client == ih_client::kDf && iv.source == ih_source::kEcc;
  const bool ras = iv.client == ih_client::kBif && iv.source == ih_source::kAthubRas;
  const bool self = iv.client == ih_client::kIh && iv.source == ih_source::kSelf;
  if (mmhub_fault) d.kind = IrqKind::kMmhubFault;
  if (ecc) d.kind = IrqKind::kEcc;
  if (ras) d.kind = IrqKind::kAthubRas;
  if (self) d.kind = IrqKind::kRing1;
  return d;
}

const char* ih_status_name(IhStatus status) {
  switch (status) {
    case IhStatus::kOk: return "ok";
    case IhStatus::kOutOfMemory: return "no memory for the IH rings";
    case IhStatus::kBadDummyPage: return "dummy page not reachable by the IH";
    case IhStatus::kNoDoorbells: return "no doorbell BAR";
    case IhStatus::kRing: return "IH ring refused";
    case IhStatus::kController: return "IH registers missing";
    case IhStatus::kBusMaster: return "bus mastering not enabled";
    case IhStatus::kHandlers: return "interrupt table full";
  }
  return "unknown";
}

AmdNavi4xIh::AmdNavi4xIh(AmdNavi4xMmio& mmio, allocators::IAllocator& allocator, driver::IRegisterSpace* doorbells, IIhBusMaster& bus,
                         AmdNavi4xVmHub& gfxhub, AmdNavi4xVmHub& mmhub)
    : mmio_(mmio),
      allocator_(allocator),
      doorbells_(doorbells),
      bus_(bus),
      gfxhub_(gfxhub),
      mmhub_(mmhub),
      core_mmio_(mmio.space(), mmio.time()),
      writeback_(ArrayView<uint32_t>(), 0),
      controller_(core_mmio_, amd_core::reg::kIhOsssys7,
                  ArrayView<const uint32_t>(mmio.bases().base[static_cast<uint32_t>(reg::Block::kOsssys)],
                                            mmio.bases().count[static_cast<uint32_t>(reg::Block::kOsssys)])) {}

AmdNavi4xIh::~AmdNavi4xIh() { shutdown(lines_); }

void AmdNavi4xIh::nbio_interrupt_control() { (void)program_interrupt_control(mmio_, config_.dummy_page); }   // checked in init()

void AmdNavi4xIh::nbio_ih_doorbell_range(uint32_t doorbell_slot, uint32_t) {
  // Section 4 entry 1 (size 8 from the IH doorbell); amd_core names the ring 0 slot, which must be the layout's.
  doorbell_range_ok_ = doorbell_slot == doorbell::dword_index(doorbell::kIhRing0) &&
                       s2a_program_ih(mmio_, doorbell::kIhRing0) == S2aStatus::kOk;
}

bool AmdNavi4xIh::enable_bus_mastering() { return bus_.enable_bus_mastering(); }

bool AmdNavi4xIh::add_handlers(IAmdNavi4xIrqSink& sink) {
  sink_ = &sink;
  if (table_.sealed()) return true;   // resume: the table of the first init stays
  bool ok = true;
  ok &= table_.add(ih_client::kGrbmCp, ih_source::kCpEndOfPipe, &on_cp, this);
  ok &= table_.add(ih_client::kGrbmCp, ih_source::kCpBadOpcode, &on_cp, this);
  ok &= table_.add(ih_client::kGrbmCp, ih_source::kCpPrivilegedRegister, &on_cp, this);
  ok &= table_.add(ih_client::kGrbmCp, ih_source::kCpPrivilegedInstruction, &on_cp, this);
  ok &= table_.add(ih_client::kGfx, ih_source::kSdmaTrap, &on_sdma, this);
  ok &= table_.add(ih_client::kGfx, ih_source::kSdmaUserFence, &on_sdma, this);
  ok &= table_.add(ih_client::kGfx, ih_source::kGfxhubFault, &on_fault, this);
  ok &= table_.add(ih_client::kVmc, ih_source::kMmhubFault, &on_fault, this);
  ok &= table_.add(ih_client::kDf, ih_source::kEcc, &on_ras, this);
  ok &= table_.add(ih_client::kBif, ih_source::kAthubRas, &on_ras, this);
  ok &= table_.add(ih_client::kIh, ih_source::kSelf, &on_self, this);
  const uint8_t video_clients[] = {ih_client::kVcn, ih_client::kVcn1};
  const uint8_t video_sources[] = {ih_source::kVcnUvdTrap, ih_source::kVcnUnified,          ih_source::kVcnJpeg,
                                   ih_source::kVcnPoison,  ih_source::kVcnPoisonJpegDecode, ih_source::kVcnPoisonJpegEncode};
  for (const uint8_t client : video_clients) {
    for (const uint8_t source : video_sources) ok &= table_.add(client, source, &on_video, this);
  }
  if (!ok) [[unlikely]] return false;
  table_.seal();
  return true;
}

IhStatus AmdNavi4xIh::init(const IhConfig& config, IAmdNavi4xIrqSink& sink) {
  if ((config.dummy_page & 0xFF) != 0 || (config.dummy_page >> 40) != 0) [[unlikely]] return IhStatus::kBadDummyPage;
  if (doorbells_ == nullptr || doorbells_->length() < doorbell::kMinimumBarBytes) [[unlikely]] return IhStatus::kNoDoorbells;
  if (!add_handlers(sink)) [[unlikely]] return IhStatus::kHandlers;
  free_rings();
  config_ = config;
  // Bus-address rings keep the write and read pointer copies in the two words after the ring.
  if (!ring0_memory_.allocate(allocator_, kIhRingBytes + 8, 4096, driver::DmaZone::Anywhere) ||
      !ring1_memory_.allocate(allocator_, kIhRingBytes + 8, 4096, driver::DmaZone::Anywhere)) [[unlikely]] {
    free_rings();
    return IhStatus::kOutOfMemory;
  }
  amd_core::IhRingConfig c0;
  c0.index = 0;
  c0.bus_address = true;
  c0.doorbell_slot = amd_core::ih_ring_doorbell(doorbell::kIhRing0, 0);
  amd_core::IhRingConfig c1 = c0;
  c1.index = 1;
  c1.doorbell_slot = amd_core::ih_ring_doorbell(doorbell::kIhRing0, 1);
  ring0_ = UniquePointer<amd_core::AmdCoreIhRing>::make(allocator_, c0, words_of(ring0_memory_), ring0_memory_.bus(), writeback_,
                                                        core_mmio_, doorbells_);
  ring1_ = UniquePointer<amd_core::AmdCoreIhRing>::make(allocator_, c1, words_of(ring1_memory_), ring1_memory_.bus(), writeback_,
                                                        core_mmio_, doorbells_);
  if (!ring0_ || !ring1_) [[unlikely]] {
    free_rings();
    return IhStatus::kOutOfMemory;
  }
  if (ring0_->init(kIhRingBytes) != amd_core::IhError::kNone || ring1_->init(kIhRingBytes) != amd_core::IhError::kNone) [[unlikely]] {
    free_rings();
    return IhStatus::kRing;
  }
  const IhStatus status = start_controller();
  if (status != IhStatus::kOk) [[unlikely]] free_rings();
  return status;
}

IhStatus AmdNavi4xIh::start_controller() {
  amd_core::IhInitConfig ic;
  ic.ih_doorbell = doorbell::kIhRing0;
  ic.msi = config_.msi;
  ic.direct_firmware_load = config_.direct_firmware_load;
  ic.dgpu = true;
  ic.retry_cam = true;
  doorbell_range_ok_ = true;
  const amd_core::IhInitError error = controller_.init(ic, *this, ring0_.get(), ring1_.get(), nullptr);
  if (error == amd_core::IhInitError::kNone && doorbell_range_ok_) return IhStatus::kOk;
  controller_.disable();
  if (error == amd_core::IhInitError::kBusMaster) return IhStatus::kBusMaster;
  return IhStatus::kController;
}

void AmdNavi4xIh::disable() { controller_.disable(); }

IhStatus AmdNavi4xIh::resume() {
  if (!ring0_ || !ring1_) [[unlikely]] return IhStatus::kRing;
  return start_controller();
}

void AmdNavi4xIh::free_rings() {
  if (controller_.enabled()) controller_.disable();
  ring0_.reset();
  ring1_.reset();
  ring0_memory_.release();
  ring1_memory_.release();
}

void AmdNavi4xIh::shutdown(driver::IInterruptLines* lines) {
  if (lines != nullptr && lines == lines_) controller_.detach(*lines, line_);
  lines_ = nullptr;
  work_.stop();
  free_rings();
}

void AmdNavi4xIh::on_work(void* context) { (void)static_cast<AmdNavi4xIh*>(context)->poll(); }

bool AmdNavi4xIh::attach(driver::IInterruptLines& lines, uint32_t line) {
  if (lines_ != nullptr) [[unlikely]] return false;   // one line at a time
  // (Without a thread the work still runs from pump().)
  (void)work_.start("navi4x-ih", &on_work, this);
  if (!controller_.attach(lines, line, work_)) {
    work_.stop();   // no line: the owner polls, and a later attach() starts the work again
    return false;
  }
  lines_ = &lines;
  line_ = line;
  return true;
}

uint32_t AmdNavi4xIh::poll() {
  const uint32_t handled = controller_.process_all(table_);
  if (sink_ != nullptr) sink_->ring_pass_done();
  return handled;
}

ArrayView<uint32_t> AmdNavi4xIh::ring_memory(uint32_t index) const {
  const driver::DmaBuffer& buffer = index == 0 ? ring0_memory_ : ring1_memory_;
  if (index > 1 || buffer.size() == 0) [[unlikely]] return ArrayView<uint32_t>();
  return words_of(buffer);
}

uint64_t AmdNavi4xIh::unhandled() const {
  return (ring0_ ? ring0_->unhandled() : 0) + (ring1_ ? ring1_->unhandled() : 0);
}

uint64_t AmdNavi4xIh::overflows() const {
  return (ring0_ ? ring0_->overflows() : 0) + (ring1_ ? ring1_->overflows() : 0);
}

void AmdNavi4xIh::on_cp(void* context, const amd_core::IvEntry& iv) {
  AmdNavi4xIh* self = static_cast<AmdNavi4xIh*>(context);
  const IrqDecoded d = classify_irq(iv);
  if (d.kind == IrqKind::kCpEndOfPipe || d.kind == IrqKind::kMesDebug) {
    self->sink_->end_of_pipe(d, iv);
  } else {
    self->sink_->queue_error(d, iv);
  }
}

void AmdNavi4xIh::on_sdma(void* context, const amd_core::IvEntry& iv) {
  AmdNavi4xIh* self = static_cast<AmdNavi4xIh*>(context);
  const IrqDecoded d = classify_irq(iv);
  if (d.kind == IrqKind::kSdmaTrap) {
    self->sink_->sdma_trap(d);
  } else {
    self->sink_->sdma_user_fence(d);
  }
}

void AmdNavi4xIh::on_fault(void* context, const amd_core::IvEntry& iv) {
  AmdNavi4xIh* self = static_cast<AmdNavi4xIh*>(context);
  VmFaultReport report;
  report.hub = iv.client == ih_client::kVmc ? Hub::kMm : Hub::kGfx;
  report.fault = amd_core::decode_vm_fault(iv, false, true);
  report.status = (report.hub == Hub::kGfx ? self->gfxhub_ : self->mmhub_).read_and_clear_fault();
  self->sink_->vm_fault(report);
}

void AmdNavi4xIh::on_ras(void* context, const amd_core::IvEntry& iv) { static_cast<AmdNavi4xIh*>(context)->sink_->ras(iv); }

// The self interrupt only says that ring 1 has entries; process_all() handles ring 1 in the same pass.
void AmdNavi4xIh::on_self(void*, const amd_core::IvEntry&) {}

void AmdNavi4xIh::on_video(void* context, const amd_core::IvEntry& iv) { static_cast<AmdNavi4xIh*>(context)->sink_->video(iv); }

void set_ih_clock_gating(AmdNavi4xMmio& mmio, bool gate) { mmio.update_if_changed(reg::kIhClkCtrl, kClockOverrides, gate ? 0 : kClockOverrides); }

}  // namespace hardware::amd_navi4x
