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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGsp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosShadow.hpp"

namespace hardware::nv_turing {

namespace {

constexpr uint8_t kBitFalconToken = 0x70;   // 'p'
constexpr uint32_t kPciClassRevision = 0x08, kPciSubsystem = 0x2c;   // revision in 7:0; subsystem vendor in 15:0, device in 31:16

using S = NvTuringGspStatus;

}  // namespace

const char* nv_turing_gsp_status_name(NvTuringGspStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::BadArgument: return "bad argument";
    case S::NoVbios: return "no VBIOS image";
    case S::NoFwsec: return "no FWSEC in the VBIOS";
    case S::OutOfMemory: return "out of memory";
    case S::Boot: return "GSP-RM boot failed";
    case S::NoVector: return "GSP-RM gave no GSP interrupt vector";
    case S::NotRunning: return "GSP-RM is not running";
    case S::Power: return "GSP-RM power transition failed";
  }
  return "unknown";
}

NvTuringGspStatus nv_turing_fwsec_inputs(ConstByteView rom, ByteBuffer& section, NvTuringFwsecInputs* out) {
  *out = NvTuringFwsecInputs{};
  section.clear();
  nv_vbios::NvVbiosRom image;
  if (image.open(rom) != nv_vbios::NvVbiosRomStatus::Ok) [[unlikely]] return S::NoVbios;
  // The PC-AT image comes first; its length is where the relocated addresses of the FWSEC images start (VideoBios.md 6).
  const nv_vbios::NvVbiosImageInfo* first = image.image(0);
  if (first == nullptr || first->type != nv_vbios::kImageTypePcAt || !first->complete) [[unlikely]] return S::NoVbios;
  for (uint32_t i = 0; i < image.image_count(); ++i) {
    const nv_vbios::NvVbiosImageInfo& info = *image.image(i);
    if (info.type != nv_vbios::kImageTypeFwsec) continue;
    ConstByteView bytes;
    if (!info.complete || !rom.try_subview(info.base, info.size, &bytes)) [[unlikely]] return S::NoFwsec;
    if (!section.append(bytes)) [[unlikely]] {
      section.clear();
      return S::OutOfMemory;
    }
    ++out->fwsec_images;
  }
  if (out->fwsec_images == 0) [[unlikely]] return S::NoFwsec;
  nv_vbios::NvVbiosBit bit;
  nv_vbios::NvVbiosBitToken token;
  uint32_t pointer = 0;
  // nova reads token 0x70 whatever its version; +0 must lie within the token (length >= 4).
  if (bit.open(image) != nv_vbios::NvVbiosBitStatus::Ok || !bit.find(kBitFalconToken, &token) || !bit.read32(token, 0, &pointer)) [[unlikely]] {
    section.clear();
    *out = NvTuringFwsecInputs{};
    return S::NoFwsec;
  }
  out->pcat_length = image.image0_size();
  out->table_pointer = pointer;
  return S::Ok;
}

NvTuringGspStatus nv_turing_shadow_vbios(driver::IRegisterSpace& bar0, uint16_t chipset, allocators::IAllocator& allocator, ByteBuffer& rom) {
  rom.clear();
  // The working copy and the best copy are separate (choose_shadow keeps the best while it reads the next source).
  ByteBuffer work(allocator), best(allocator);
  if (!work.put_zeros(nv_vbios::kShadowScanLimit) || !best.put_zeros(nv_vbios::kShadowScanLimit)) [[unlikely]] return S::OutOfMemory;
  nv_vbios::NvVbiosPraminSource pramin(bar0, chipset);
  nv_vbios::NvVbiosPromSource prom(bar0, chipset);
  nv_vbios::INvVbiosRomSource* const sources[] = {&pramin, &prom};
  const nv_vbios::NvVbiosShadowResult result =
      nv_vbios::choose_shadow(ArrayView<nv_vbios::INvVbiosRomSource* const>(sources, 2), work.writable_view(), best.writable_view());
  if (!result.found || result.image().empty()) [[unlikely]] return S::NoVbios;
  if (!rom.append(result.image())) [[unlikely]] return S::OutOfMemory;
  return S::Ok;
}

bool nv_turing_gsp_system_info(const NvTuringPciBars& bars, const PciDeviceInfo& device, driver::IRegisterSpace& config, uint16_t command,
                               nv_gsp::NvGspSystemInfoInput* out) {
  if (device.address.device > 31 || device.address.function > 7) [[unlikely]] return false;
  nv_gsp::NvGspSystemInfoInput info;
  info.bar0 = bars.bar0.base;
  info.bar1 = bars.bar1.base;
  info.instance_bar = bars.bar2.base;
  info.pci_domain = 0;   // PciAddress has no segment: every function the PCI bus interface reaches is on segment 0
  info.pci_bus = device.address.bus;
  info.pci_device = device.address.device;
  info.pci_function = device.address.function;
  info.vendor_id = device.vendor_id;
  info.device_id = device.device_id;
  info.revision = static_cast<uint8_t>(config.read32(kPciClassRevision));
  const uint32_t subsystem = config.read32(kPciSubsystem);
  info.subsystem_vendor_id = static_cast<uint16_t>(subsystem);
  info.subsystem_id = static_cast<uint16_t>(subsystem >> 16);
  info.max_user_va = kNvTuringHostUserTop;
  info.primary = device.class_code == kPciClassDisplay && device.subclass == 0x00 && (command & 0x1) != 0;
  *out = info;
  return nv_gsp::nv_gsp_system_info_valid(*out);
}

// --- NvTuringGsp

NvTuringGspStatus NvTuringGsp::prepare_fwsec() {
  section_.clear();
  fwsec_ = NvTuringFwsecInputs{};
  if (setup_.chip->fsp_boot) return S::Ok;   // the FSP chain of trust needs no FWSEC from the VBIOS (7.4)
  ConstByteView rom = setup_.vbios;
  if (rom.empty()) {
    const NvTuringGspStatus shadowed = nv_turing_shadow_vbios(*setup_.bar0, setup_.chipset, *setup_.allocator, rom_);
    if (shadowed != S::Ok) [[unlikely]] return shadowed;
    rom = rom_.view();
  }
  const NvTuringGspStatus found = nv_turing_fwsec_inputs(rom, section_, &fwsec_);
  rom_.clear();   // the section is a copy; the rest of the image is not needed again (the buffer keeps its storage until destruction)
  return found;
}

NvTuringGspResult NvTuringGsp::start(NvTuringIrq& irq) {
  NvTuringGspResult result;
  if (device_ || setup_.chip == nullptr || setup_.bar0 == nullptr || setup_.time == nullptr || setup_.allocator == nullptr ||
      setup_.firmware == nullptr) [[unlikely]] {
    result.status = S::BadArgument;
    return result;
  }
  result.status = prepare_fwsec();
  if (result.status != S::Ok) [[unlikely]] return result;

  nv_gsp::NvGspDeviceConfig config;
  config.bar0 = setup_.bar0;
  config.time = setup_.time;
  config.allocator = setup_.allocator;
  config.firmware = setup_.firmware;
  config.pci_config = setup_.pci_config;
  config.system = setup_.system;
  if (!setup_.chip->fsp_boot) {
    config.fwsec_section = section_.view();
    config.pcat_length = fwsec_.pcat_length;
    config.fwsec_table_pointer = fwsec_.table_pointer;
  }
  device_ = UniquePointer<nv_gsp::NvGspDevice>::make(*setup_.allocator, config);
  if (!device_) [[unlikely]] {
    result.status = S::OutOfMemory;
    return result;
  }
  device_->set_event_handler(this);
  result.device = device_->boot();
  if (!result.device.ok()) [[unlikely]] {
    result.status = S::Boot;
    if (!needs_reset()) device_.reset();
    return result;
  }
  if (!attach(irq)) [[unlikely]] {
    result.status = S::NoVector;
    result.power = device_->unload();
    if (!needs_reset()) device_.reset();
    return result;
  }
  start_host();
  return result;
}

void NvTuringGsp::start_host() {
  NvTuringGspHostSetup host;
  host.chip = setup_.chip;
  host.bar0 = setup_.bar0;
  host.time = setup_.time;
  host.allocator = setup_.allocator;
  host.client = &device_->client();
  host.internal = device_->internal();
  host.info = &device_->info().static_info;
  host.channels = &device_->channels();
  host_result_ = host_.start(host);
  video_result_ = NvTuringFifoStatus::Unsupported;
  if (video_ != nullptr && host_.running()) video_result_ = video_->start(host_);
  start_display();
}

void NvTuringGsp::start_display() {
  display_result_ = nv_evo::NvEvoStatus::Unsupported;
  if (display_ == nullptr || !host_.running() || irq_ == nullptr) return;
  const nv_gsp::NvGspChip* gchip = nv_gsp::nv_gsp_chip_by_id(setup_.chip->chipset);
  if (gchip == nullptr || !gchip->has_display) [[unlikely]] return;
  if (!display_memory_.has_value()) display_memory_.emplace(host_);   // kept: the display holds it until its memory is given back
  NvTuringGspDisplayConfig config;
  config.allocator = setup_.allocator;
  config.bar0 = setup_.bar0;
  config.time = setup_.time;
  config.chip = setup_.chip;
  config.client = &device_->client();
  config.internal = device_->internal();
  config.memory = &display_memory_.value();
  config.irq = irq_;
  config.vectors_valid = nv_gsp::nv_gsp_find_display_vectors(device_->client().rpc().version(), gchip->family, device_->info().intr, &config.vectors);
  config.backlight_table = backlight_;
  display_result_ = display_->start(config);
}

void NvTuringGsp::stop_host() {
  if (display_ != nullptr) display_->stop();   // its instance memory is the host's VRAM
  if (video_ != nullptr) video_->stop();       // the NVDEC channel is the host's: it goes first
  host_.stop();
}

void NvTuringGsp::abandon_host() {
  if (display_ != nullptr) display_->abandon();
  if (video_ != nullptr) video_->abandon();
  host_.abandon();
}

NvTuringGspResult NvTuringGsp::stop() {
  NvTuringGspResult result;
  stop_host();   // GspRm.md 15.1: the family's channels go before the unload
  // The unload frees every RM object: what the display could not free (RM refused) goes with it, and its saved PUTs mean nothing to
  // the next boot.
  if (display_ != nullptr) display_->abandon();
  detach();
  if (!device_) return result;
  if (device_->running()) {
    result.power = device_->unload();
    if (!result.power.ok()) [[unlikely]] result.status = S::Power;
  }
  if (!needs_reset()) device_.reset();
  return result;
}

NvTuringGspResult NvTuringGsp::suspend() {
  NvTuringGspResult result;
  if (!running()) [[unlikely]] {
    result.status = S::NotRunning;
    return result;
  }
  NvTuringIrq* irq = irq_;
  stop_host();
  detach();
  result.power = device_->suspend(*this);
  if (!result.power.ok()) [[unlikely]] {
    result.status = S::Power;
    // 15.2: a failure before the unload message leaves GSP-RM running; its interrupt and the channels are needed again.
    if (device_->running() && irq != nullptr && !attach(*irq)) result.status = S::NoVector;
    if (device_->running()) start_host();
  }
  return result;
}

NvTuringGspResult NvTuringGsp::resume(NvTuringIrq& irq) {
  NvTuringGspResult result;
  if (!suspended()) [[unlikely]] {
    result.status = S::NotRunning;
    return result;
  }
  result.power = device_->resume(*this);
  if (!result.power.ok()) [[unlikely]] {
    result.status = S::Power;
    return result;
  }
  if (!attach(irq)) [[unlikely]] {
    result.status = S::NoVector;
    return result;
  }
  start_host();
  return result;
}

NvTuringGsp::~NvTuringGsp() {
  if (running()) stop_host();
  else abandon_host();
  if (display_ != nullptr) display_->abandon();   // the client it would talk to goes with this object
  detach();
}

void NvTuringGsp::discard() {
  abandon_host();
  detach();
  if (device_ && !device_->running()) device_.reset();
}

bool NvTuringGsp::attach(NvTuringIrq& irq) {
  const nv_gsp::NvGspPostInitInfo& info = device_->info();
  if (!info.gsp_vector_valid) [[unlikely]] return false;
  __atomic_store_n(&drain_pending_, 0, __ATOMIC_RELAXED);
  if (!irq.add(info.gsp_vector, &NvTuringGsp::fast, &NvTuringGsp::work, this)) [[unlikely]] return false;
  irq_ = &irq;
  vector_ = info.gsp_vector;
  return true;
}

void NvTuringGsp::detach() {
  if (irq_ == nullptr) return;
  irq_->remove(vector_);   // returns once neither routine of the vector is running
  irq_ = nullptr;
}

// Interrupt context: the GSP falcon's routed causes (GspRm.md 14.1). SWGEN0 asks for a drain on the deferred thread.
bool NvTuringGsp::fast(void* context, uint32_t) {
  NvTuringGsp& self = *static_cast<NvTuringGsp*>(context);
  const nv_gsp::NvGspIrqResult r = self.device_->service_interrupt();
  if (r.drain) __atomic_store_n(&self.drain_pending_, 1, __ATOMIC_RELEASE);
  if (r.fault_bits != 0) [[unlikely]] __atomic_fetch_or(&self.fault_bits_, r.fault_bits, __ATOMIC_RELAXED);
  return r.ours || r.fault_bits != 0;
}

void NvTuringGsp::work(void* context, uint32_t) {
  NvTuringGsp& self = *static_cast<NvTuringGsp*>(context);
  if (__atomic_exchange_n(&self.drain_pending_, 0, __ATOMIC_ACQ_REL) == 0) return;
  __atomic_fetch_add(&self.drains_, 1, __ATOMIC_RELAXED);
  if (self.device_->drain() != nv_gsp::NvGspRpcStatus::Ok) [[unlikely]] __atomic_fetch_add(&self.drain_failures_, 1, __ATOMIC_RELAXED);
}

void NvTuringGsp::on_notification(const nv_gsp::NvGspRoutedEvent& event) {
  __atomic_fetch_add(&notifications_, 1, __ATOMIC_RELAXED);
  // The display's HOTPLUG and DP IRQ events: recorded there, refreshed on its own work (no RM call from this dispatching thread).
  if (display_ != nullptr) (void)display_->on_rm_event(event);
}

void NvTuringGsp::on_channel_error(uint32_t channel, const nv_gsp::NvGspRcTriggered&) {
  __atomic_fetch_add(&channel_errors_, 1, __ATOMIC_RELAXED);
  (void)host_.channel_error(channel);   // the device's table marked it dead; the host stops using it (destroy_channel frees it)
}

void NvTuringGsp::on_mmu_fault_queued() { __atomic_fetch_add(&mmu_faults_, 1, __ATOMIC_RELAXED); }

void NvTuringGsp::on_os_error(const nv_gsp::NvGspOsErrorLog& log) {
  __atomic_store_n(&last_xid_, log.xid, __ATOMIC_RELAXED);
  __atomic_fetch_add(&os_errors_, 1, __ATOMIC_RELAXED);
}

bool NvTuringGsp::list_preserved_regions(List<nv_gsp::NvGspVramRegion>&) { return true; }

}  // namespace hardware::nv_turing
