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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgGtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgSriov.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr uint16_t kPciRevisionDword = 0x08;
constexpr uint64_t kMsiBase = 0xFEE00000;          // the x86 message address of a physical destination
constexpr uint64_t kMsiMaxDestination = 0xFF;      // the 8-bit APIC id field (bits 19:12)
constexpr uint32_t kDg2ImplicitSelectors[2] = {0xfd0, 0xfd8};   // 6.3: the implicit-steering defaults
constexpr uint64_t kScratchBytes = XeHpgLocalMemory::kPage;      // the local scratch page: one 64 KiB page (9.1, 9.3)
constexpr uint64_t kSystemScratchBytes = 4096;
constexpr uint32_t kClaimedMarker = 1u << 31;   // in pending_master_: the top half claimed something (never a GFX_MSTR_IRQ source here)

// The identity enable_pci needs before BAR 0 is mapped: it only looks at the family. identify() gives the real one afterwards.
XeHpgIdentity provisional_identity(const DeviceEntry* entry, uint8_t revision) {
  XeHpgIdentity id;
  id.entry = entry;
  id.revision = revision;
  id.graphics_version = id.dg2_class() ? 1255 : 1270;
  return id;
}

XeHpgStatus from_forcewake(intel_mem::ForcewakeStatus status) {
  switch (status) {
    case intel_mem::ForcewakeStatus::Ok: return XeHpgStatus::Ok;
    case intel_mem::ForcewakeStatus::Dead: return XeHpgStatus::Dead;
    case intel_mem::ForcewakeStatus::NoDomain: return XeHpgStatus::Invalid;
    case intel_mem::ForcewakeStatus::Timeout: break;
  }
  return XeHpgStatus::NoWake;
}

// Whether media slice 0 (VCS0, VCS1, VECS0) has an engine (the OADDRM steering of the media GT, 6.3).
bool media_slice0_has_engine(const XeHpgTopology& topology) {
  return (topology.engines.video & 0x3u) != 0 || (topology.engines.video_enhance & 0x1u) != 0;
}

// The device's GTs for a range-for (the media GT may be null: callers skip it).
struct GtList {
  XeHpgGtState* items[2];
  XeHpgGtState* const* begin() const { return items; }
  XeHpgGtState* const* end() const { return items + 2; }
};

}  // namespace

const char* device_step_name(DeviceStep step) {
  switch (step) {
    case DeviceStep::None: return "none";
    case DeviceStep::Pci: return "PCI function";
    case DeviceStep::Map: return "register mapping";
    case DeviceStep::Identify: return "identification";
    case DeviceStep::Flr: return "driver FLR";
    case DeviceStep::BootFirmware: return "boot firmware";
    case DeviceStep::DeviceWorkarounds: return "device workarounds";
    case DeviceStep::Tiles: return "tile count";
    case DeviceStep::Forcewake: return "forcewake";
    case DeviceStep::Steering: return "MCR steering";
    case DeviceStep::Memory: return "memory probe";
    case DeviceStep::Pat: return "PAT";
    case DeviceStep::Ggtt: return "GGTT";
    case DeviceStep::Engines: return "engine list";
    case DeviceStep::GtWorkarounds: return "GT workarounds";
    case DeviceStep::Mocs: return "MOCS and reference clock";
    case DeviceStep::EngineSetup: return "engine setup";
    case DeviceStep::Compute: return "compute engines";
    case DeviceStep::Interrupts: return "interrupts";
    case DeviceStep::DefaultContext: return "default context";
    case DeviceStep::Power: return "power management";
    case DeviceStep::Running: return "running";
  }
  return "?";
}

IntelXeHpgDevice::IntelXeHpgDevice(const driver::DriverServices& services, const PciDeviceInfo& pci, const XeHpgDeviceOptions& options)
    : services_(services), pci_(pci), options_(options) {}

IntelXeHpgDevice::~IntelXeHpgDevice() { stop(); }

XeHpgStatus IntelXeHpgDevice::fail(DeviceStep step, XeHpgStatus status) {
  failed_step_ = step;
  failed_status_ = status;
  return status;
}

const XeHpgGtState* IntelXeHpgDevice::gt(GtKind kind) const { return kind == GtKind::Primary ? primary_.get() : media_.get(); }

XeHpgGtState* IntelXeHpgDevice::gt_mut(GtKind kind) { return kind == GtKind::Primary ? primary_.get() : media_.get(); }

// ------------------------------------------------------------------------------------------------------------------------- start / stop

XeHpgStatus IntelXeHpgDevice::start() {
  kernel::ScopedMutex guard(mutex_);
  if (state_ != State::Stopped) [[unlikely]] return XeHpgStatus::Busy;
  failed_step_ = DeviceStep::None;
  failed_status_ = XeHpgStatus::Ok;
  const XeHpgStatus st = bring_up();
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    quiesce();
    release_all();
    return st;
  }
  failed_step_ = DeviceStep::Running;
  state_ = State::Running;
  return XeHpgStatus::Ok;
}

XeHpgStatus IntelXeHpgDevice::bring_up() {
  if (!services_.pci || !services_.allocator || !services_.time) [[unlikely]] return fail(DeviceStep::Pci, XeHpgStatus::NotReady);
  if (!services_.register_spaces && !services_.registers) [[unlikely]] return fail(DeviceStep::Map, XeHpgStatus::NotReady);
  const IPciBus& bus = *services_.pci;
  driver::ITimeSource& time = *services_.time;

  // 1: the PCI function. The configuration space is the authority for the IDs (the bind context's copy could be stale).
  const uint32_t ids = bus.read32(pci_.address, 0);
  if (ids == 0xFFFFFFFFu) [[unlikely]] return fail(DeviceStep::Pci, XeHpgStatus::Dead);
  const uint16_t device_id = static_cast<uint16_t>(ids >> 16);
  const DeviceEntry* entry = (ids & 0xFFFFu) == kIntelVendor ? find_device(device_id) : nullptr;
  if (!entry) [[unlikely]] return fail(DeviceStep::Identify, XeHpgStatus::NoDevice);
  const uint8_t revision = static_cast<uint8_t>(bus.read32(pci_.address, kPciRevisionDword) & 0xFFu);
  XeHpgStatus st = enable_pci(provisional_identity(entry, revision), bus, pci_.address, time, &bars_);
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Pci, st);
  pci_enabled_ = true;
  st = map_windows();
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Map, st);

  // 2: identification (GMD_ID on Meteor Lake / Arrow Lake, without forcewake).
  st = identify(device_id, revision, bar0_, &identity_);
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Identify, st);
  // 13.4: an ATS-M virtual function is driven through the GuC relay (G4b), never as a physical function.
  if (facts(identity_.family()).sriov) {
    bool is_vf = false;
    st = detect_virtual_function(*bar0_, &is_vf);
    if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Identify, st);
    if (is_vf) [[unlikely]] return fail(DeviceStep::Identify, XeHpgStatus::Unsupported);
  }
  pcode_ = UniquePointer<intel_mem::IntelMemPcode>::make(*services_.allocator, *bar0_, time, identity_.mem());
  if (!pcode_) [[unlikely]] return fail(DeviceStep::Identify, XeHpgStatus::OutOfMemory);

  // 3 to 5.
  st = discrete_start(false);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  uint32_t tiles = 0;
  st = IntelXeHpgGu::tile_count(*bar0_, &tiles);
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Tiles, st);
  if (facts(identity_.family()).hwmon) {
    hwmon_ = UniquePointer<XeHpgHwmon>::make(*services_.allocator, identity_, *bar0_, pcode_.get());
    if (!hwmon_) [[unlikely]] return fail(DeviceStep::Tiles, XeHpgStatus::OutOfMemory);
  }

  // 7 and 8 for each GT.
  st = build_gt(GtKind::Primary, primary_);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  if (facts(identity_.family()).media_gt) {
    st = build_gt(GtKind::Media, media_);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
    if (!g) continue;
    st = start_steering(*g);
    if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Steering, st);
  }

  // 6: memory (needs the steering of 8: the flat-CCS base is an MCR register; the PSMI clip is a media GT register).
  st = probe_memory();
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Memory, st);

  // 9: PAT of each GT.
  for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
    if (!g) continue;
    st = program_pat(identity_, *g->uncore, *g->mcr);
    if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Pat, st);
  }

  // 10: the GGTT.
  st = setup_ggtt();
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Ggtt, st);

  // 11: the engine lists (and the recorded workaround lists, 7.2), then the status pages in the GGTT.
  for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
    if (!g) continue;
    st = plan_engines(*g);
    if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Engines, st);
    st = build_lists(*g);
    if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::GtWorkarounds, st);
  }
  st = bind_status_pages();
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::EngineSetup, st);

  // 12 to 14 and 16 for each GT (15, the firmware, is item G4).
  for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
    if (!g) continue;
    DeviceStep step = DeviceStep::None;
    st = program_gt(*g, &step);
    if (st != XeHpgStatus::Ok) [[unlikely]] return fail(step, st);
  }

  // 17: interrupts.
  st = start_interrupts();
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Interrupts, st);

  // 18: the default context image of each engine class.
  st = record_default_contexts();
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::DefaultContext, st);

  // 19: power management, then the wells go back.
  for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
    if (!g) continue;
    st = start_power(*g);
    if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Power, st);
  }
  for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
    if (g) release_wells(*g);
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus IntelXeHpgDevice::map_windows() {
  if (bars_.bar0_bytes < kGgttOffset + kGgttWindowBytes) [[unlikely]] return XeHpgStatus::Invalid;
  bar0_ = driver::driver_register_space(services_, bars_.registers(), kRegisterWindowBytes, register_storage_);
  if (!bar0_) [[unlikely]] return XeHpgStatus::NotReady;
  ggtt_window_ = driver::driver_register_space(services_, bars_.ggtt(), kGgttWindowBytes, ggtt_storage_);
  if (!ggtt_window_) [[unlikely]] return XeHpgStatus::NotReady;
  return XeHpgStatus::Ok;
}

// 7.1 steps 3 and 4 (on resume: 15.7 resume steps 1 and 2, without the FLR), and the device-level workaround of 16.1.
XeHpgStatus IntelXeHpgDevice::discrete_start(bool resume) {
  if (identity_.dg2_class()) {
    if (!resume && options_.flr) {
      const XeHpgStatus st = IntelXeHpgGu::driver_flr(*bar0_, *services_.time, &flr_result_);
      if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Flr, st);
    }
    const XeHpgStatus st = IntelXeHpgGu::wait_for_boot_firmware(identity_, *pcode_, *bar0_, *services_.time, &boot_);
    if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::BootFirmware, st);
  }
  const XeHpgStatus st = IntelXeHpgGu::apply_device_workarounds(identity_, *bar0_);
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::DeviceWorkarounds, st);
  return XeHpgStatus::Ok;
}

// 7.1 step 7 for one GT: the fuses are read with the wells of every engine the platform can have (the engines are not known before the
// fuses), then forcewake is built again for the engines that are fused in (6.2) and checked against the document.
XeHpgStatus IntelXeHpgDevice::build_gt(GtKind kind, UniquePointer<XeHpgGtState>& slot) {
  allocators::IAllocator& allocator = *services_.allocator;
  driver::ITimeSource& time = *services_.time;
  slot = UniquePointer<XeHpgGtState>::make(allocator);
  if (!slot) [[unlikely]] return fail(DeviceStep::Forcewake, XeHpgStatus::OutOfMemory);
  XeHpgGtState& gt = *slot;
  gt.kind = kind;
  const bool media = kind == GtKind::Media;
  {
    intel_mem::IntelMemForcewake::Config probe;
    probe.device = identity_.mem();
    probe.media_gt = media;
    UniquePointer<intel_mem::IntelMemForcewake> forcewake = UniquePointer<intel_mem::IntelMemForcewake>::make(allocator, *bar0_, time, probe);
    if (!forcewake) [[unlikely]] return fail(DeviceStep::Forcewake, XeHpgStatus::OutOfMemory);
    UniquePointer<intel_mem::IntelMemUncore> uncore =
        UniquePointer<intel_mem::IntelMemUncore>::make(allocator, *bar0_, time, *forcewake, identity_.mem(), media);
    if (!uncore) [[unlikely]] return fail(DeviceStep::Forcewake, XeHpgStatus::OutOfMemory);
    XeHpgStatus st = from_forcewake(forcewake->reset());
    if (st == XeHpgStatus::Ok && !uncore->start()) [[unlikely]] st = XeHpgStatus::Dead;
    if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Forcewake, st);
    st = read_fuses(*uncore, kind, &gt.fuses);
    (void)forcewake->reset();   // every request withdrawn before this object goes (wells in their hold time included)
    if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Forcewake, st);
  }
  XeHpgStatus st = decode_topology(identity_, kind, gt.fuses, false, &gt.topology);
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Forcewake, st);
  gt.forcewake = UniquePointer<intel_mem::IntelMemForcewake>::make(allocator, *bar0_, time, forcewake_config(identity_, gt.topology));
  if (!gt.forcewake) [[unlikely]] return fail(DeviceStep::Forcewake, XeHpgStatus::OutOfMemory);
  gt.uncore = UniquePointer<intel_mem::IntelMemUncore>::make(allocator, *bar0_, time, *gt.forcewake, identity_.mem(), media);
  if (!gt.uncore) [[unlikely]] return fail(DeviceStep::Forcewake, XeHpgStatus::OutOfMemory);
  intel_mem::Domain bad = intel_mem::Domain::Gt;
  st = check_forcewake(identity_, gt.topology, *gt.forcewake, &bad);
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Forcewake, st);
  st = start_forcewake(gt);
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Forcewake, st);
  return XeHpgStatus::Ok;
}

// 7.1 step 7: stale requests dropped (6.2), the uncore started, every well of the GT taken.
XeHpgStatus IntelXeHpgDevice::start_forcewake(XeHpgGtState& gt) {
  XeHpgStatus st = from_forcewake(gt.forcewake->reset());
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  if (!gt.uncore->start()) [[unlikely]] return XeHpgStatus::Dead;
  st = from_forcewake(gt.forcewake->get(gt.forcewake->domains()));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  gt.wells_held = true;
  return XeHpgStatus::Ok;
}

// 7.1 step 8: the steering of 6.3 (IntelMemMcr with the fused targets), the DG2 implicit defaults, and the cross-check of D5.
XeHpgStatus IntelXeHpgDevice::start_steering(XeHpgGtState& gt) {
  if (!gt.mcr) {
    gt.mcr = UniquePointer<intel_mem::IntelMemMcr>::make(*services_.allocator, *gt.uncore,
                                                          steer_topology(gt.topology, media_slice0_has_engine(gt.topology)));
    if (!gt.mcr) [[unlikely]] return XeHpgStatus::OutOfMemory;
  }
  XeHpgStatus st = from_mem_status(gt.mcr->start());
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  if (identity_.dg2_class()) {
    for (uint32_t selector : kDg2ImplicitSelectors) {
      if (!gt.uncore->write32(selector, kDg2ImplicitSteering)) [[unlikely]] return XeHpgStatus::NoWake;
    }
  }
  return check_steering(identity_, gt.kind, gt.topology, *gt.mcr, &gt.steering);
}

// 7.1 step 6.
XeHpgStatus IntelXeHpgDevice::probe_memory() {
  if (facts(identity_.family()).local_memory) {
    XeHpgStatus st = probe_local_memory(identity_, *bar0_, *primary_->mcr, bars_.bar2_bytes, &local_layout_);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    local_ = UniquePointer<XeHpgLocalMemory>::make(*services_.allocator);
    if (!local_) [[unlikely]] return XeHpgStatus::OutOfMemory;
    return local_->initialize(local_layout_);
  }
  return probe_integrated_stolen(identity_, *bar0_, media_ ? media_->uncore.get() : nullptr, bars_.bar2, bars_.bar2_bytes, &stolen_layout_);
}

// 7.1 step 10 (9.3): a zeroed scratch page, every entry on it, then the family's invalidation.
XeHpgStatus IntelXeHpgDevice::setup_ggtt() {
  allocators::IAllocator& allocator = *services_.allocator;
  if (local_) {
    XeHpgStatus st = local_->allocate(kScratchBytes, kScratchBytes, true, &scratch_local_);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    scratch_address_ = scratch_local_.offset;
  } else {
    if (!scratch_system_.allocate(allocator, kSystemScratchBytes, kSystemScratchBytes)) [[unlikely]] return XeHpgStatus::OutOfMemory;
    scratch_system_.clean();
    scratch_address_ = scratch_system_.bus();
  }
  XeHpgStatus st = clear_scratch();
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  intel_mem::GgttConfig config;
  st = ggtt_config(identity_, scratch_address_, &config);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  tlb_ = UniquePointer<intel_mem::IntelMemTlb>::make(allocator, *primary_->uncore, primary_->mcr.get());
  if (!tlb_) [[unlikely]] return XeHpgStatus::OutOfMemory;
  ggtt_ = UniquePointer<intel_mem::IntelMemGgtt>::make(allocator, *ggtt_window_, *primary_->uncore, *tlb_, allocator);
  if (!ggtt_) [[unlikely]] return XeHpgStatus::OutOfMemory;
  st = from_mem_status(ggtt_->initialize(config));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  return invalidate_ggtt(*primary_->uncore, media_ ? media_->uncore.get() : nullptr, nullptr);
}

// The local scratch page is cleared through BAR 2 (it was allocated from the CPU-visible part); the system one was zeroed when allocated.
XeHpgStatus IntelXeHpgDevice::clear_scratch() {
  if (!local_) return XeHpgStatus::Ok;
  if (scratch_local_.offset > UINT64_MAX - bars_.bar2) [[unlikely]] return XeHpgStatus::Invalid;
  driver::IRegisterSpace* window = driver::driver_register_space(services_, bars_.bar2 + scratch_local_.offset, kScratchBytes, scratch_storage_);
  if (!window) [[unlikely]] return XeHpgStatus::NotReady;
  for (uint64_t offset = 0; offset < kScratchBytes; offset += 8) window->write(offset, 8, 0);
  return XeHpgStatus::Ok;
}

// 7.1 step 11 (7.5, 10.6): the CCS-mode plan on the GT with compute engines, the engine list, the reset domains checked (15.4).
XeHpgStatus IntelXeHpgDevice::plan_engines(XeHpgGtState& gt) {
  gt.has_ccs = false;
  if (gt.topology.engines.compute != 0) {
    const XeHpgStatus st = plan_ccs_mode(identity_, gt.topology, options_.compute_engines, &gt.ccs);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    gt.has_ccs = true;
  }
  XeHpgStatus st = list_engines(gt.topology, gt.has_ccs ? &gt.ccs : nullptr, &gt.engines);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  gt.reset = UniquePointer<XeHpgGtReset>::make(*services_.allocator, identity_, gt.engines, *gt.uncore, ResetFlavour::Xe);
  if (!gt.reset) [[unlikely]] return XeHpgStatus::OutOfMemory;
  return gt.reset->check_reset_domains();
}

// 7.2: the three lists of the GT and of each engine, recorded once and replayed after a reset or on resume.
XeHpgStatus IntelXeHpgDevice::build_lists(XeHpgGtState& gt) {
  gt.gt_list.clear();
  XeHpgStatus st = build_gt_workarounds(identity_, gt.kind, gt.engines, &gt.gt_list);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  for (uint32_t i = 0; i < gt.engines.count; ++i) {
    const XeHpgEngine& engine = gt.engines.engines[i];
    gt.engine_lists[i].clear();
    gt.context_lists[i].clear();
    st = build_engine_workarounds(identity_, gt.engines, engine, &gt.engine_lists[i]);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    st = build_context_workarounds(identity_, engine, &gt.context_lists[i]);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    st = add_engine_context_defaults(identity_, engine, &gt.context_lists[i]);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  gt.ccs_list.clear();
  if (gt.has_ccs) {
    st = add_ccs_mode(gt.ccs, &gt.ccs_list);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  return XeHpgStatus::Ok;
}

// 7.6 step 2: one 4 KiB status page per engine, in system memory, mapped in the GuC-addressable part of the GGTT.
XeHpgStatus IntelXeHpgDevice::bind_status_pages() {
  uint32_t count = 0;
  for (const XeHpgGtState* g : GtList{primary_.get(), media_.get()}) count += g ? g->engines.count : 0;
  if (count == 0) [[unlikely]] return XeHpgStatus::Invalid;
  const uint64_t bytes = uint64_t{count} * kStatusPageBytes;
  if (!status_pages_.allocate(*services_.allocator, bytes, kStatusPageBytes)) [[unlikely]] return XeHpgStatus::OutOfMemory;
  status_pages_.clean();
  intel_mem::GgttPlacement placement;
  uint64_t rounded = 0;
  XeHpgStatus st = ggtt_placement(identity_, bytes, false, &placement, &rounded);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = from_mem_status(ggtt_->allocate(rounded, placement, &status_pages_ggtt_));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = from_mem_status(ggtt_->bind_contiguous(status_pages_ggtt_, status_pages_.bus(), bytes, intel_mem::CacheLevel::Cached, false));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  uint64_t next = status_pages_ggtt_;
  for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
    if (!g) continue;
    for (uint32_t i = 0; i < g->engines.count; ++i, next += kStatusPageBytes) g->status_page_ggtt[i] = next;
  }
  return invalidate_ggtt(*primary_->uncore, media_ ? media_->uncore.get() : nullptr, nullptr);
}

// 7.1 steps 12, 13, 14 and 16 for one GT from its recorded lists.
XeHpgStatus IntelXeHpgDevice::program_gt(XeHpgGtState& gt, DeviceStep* step) {
  WaApplyResult result;
  *step = DeviceStep::GtWorkarounds;
  XeHpgStatus st = apply_workarounds(identity_, gt.kind, gt.gt_list, *gt.uncore, *gt.mcr, &result);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  *step = DeviceStep::Mocs;
  uint32_t rpm_config0 = 0;
  if (!gt.uncore->read32(reg::kRpmConfig0, &rpm_config0)) [[unlikely]] return XeHpgStatus::NoWake;
  if (rpm_config0 == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
  st = decode_reference_clock(rpm_config0, &gt.clock);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = program_mocs(identity_, *gt.mcr, gt.kind == GtKind::Media);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  *step = DeviceStep::EngineSetup;
  st = program_engines(gt);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  *step = DeviceStep::Compute;
  if (gt.has_ccs) {
    st = apply_workarounds(identity_, gt.kind, gt.ccs_list, *gt.uncore, *gt.mcr, &result);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  return XeHpgStatus::Ok;
}

// 7.1 step 14: every engine's defaults (7.6) and its engine list with the whitelist (7.2).
XeHpgStatus IntelXeHpgDevice::program_engines(XeHpgGtState& gt) {
  for (uint32_t i = 0; i < gt.engines.count; ++i) {
    XeHpgStatus st = program_engine_defaults(identity_, gt.engines.engines[i], gt.status_page_ggtt[i], *gt.uncore);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    WaApplyResult result;
    st = apply_workarounds(identity_, gt.kind, gt.engine_lists[i], *gt.uncore, *gt.mcr, &result);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  return XeHpgStatus::Ok;
}

// 7.1 step 18 (10.2): the default image of every engine class of each GT, recorded on the first engine of the class.
XeHpgStatus IntelXeHpgDevice::record_default_contexts() {
  for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
    if (!g) continue;
    for (uint32_t i = 0; i < g->engines.count; ++i) {
      const XeHpgEngine& engine = g->engines.engines[i];
      // The GSC engine runs only the commands of the GSC firmware's protocol (13): no context of user space is made from a template.
      if (engine.engine_class == intel_mem::EngineClass::Other) continue;
      const uint32_t slot = static_cast<uint32_t>(engine.engine_class);
      if (slot >= kEngineClassSlots) [[unlikely]] return XeHpgStatus::Invalid;
      if (g->golden[slot].has_value()) continue;   // the class was recorded on an earlier engine
      const XeHpgStatus st = record_default_context(*g, i);
      if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    }
  }
  return XeHpgStatus::Ok;
}

namespace {

// A GGTT range that goes back (its entries to scratch) when the recording is over, whatever the outcome.
class ScopedGgttRange {
 public:
  explicit ScopedGgttRange(intel_mem::IntelMemGgtt& ggtt) : ggtt_(ggtt) {}
  ~ScopedGgttRange() {
    if (address_ != 0) (void)ggtt_.release(address_);
  }
  ScopedGgttRange(const ScopedGgttRange&) = delete;
  ScopedGgttRange& operator=(const ScopedGgttRange&) = delete;
  uint64_t* slot() { return &address_; }
  uint64_t address() const { return address_; }

 private:
  intel_mem::IntelMemGgtt& ggtt_;
  uint64_t address_ = 0;
};

constexpr uint64_t kPageBytes = 4096;

}  // namespace

// One recording (10.2) in one block of system memory bound into the GGTT: an empty PML4 (the recording context runs only GGTT
// commands: its ring and a privileged batch), the recording context's image and ring, the batch, the idle context's image and ring.
XeHpgStatus IntelXeHpgDevice::record_default_context(XeHpgGtState& gt, uint32_t index) {
  const XeHpgEngine& engine = gt.engines.engines[index];
  // The context object: the image of 10.1 and the pages the layout adds after it (the restore-time batch pages of 10.5).
  intel_mem::ContextImageLayout layout;
  XeHpgStatus st = from_mem_status(intel_mem::context_image_layout(identity_.mem(), engine.engine_class, kContextFlavour, &layout));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  const uint64_t image_bytes = (uint64_t{layout.total_bytes} + kPageBytes - 1) & ~(kPageBytes - 1);
  const uint64_t batch_dwords = default_context_batch_dwords(identity_, gt.topology, engine, gt.context_lists[index]);
  const uint64_t batch_bytes = (batch_dwords * 4 + kPageBytes - 1) & ~(kPageBytes - 1);
  const uint64_t image_at = kPageBytes, ring_at = image_at + image_bytes, batch_at = ring_at + kPageBytes;
  const uint64_t idle_image_at = batch_at + batch_bytes, idle_ring_at = idle_image_at + image_bytes;
  const uint64_t total = idle_ring_at + kPageBytes;

  driver::DmaBuffer memory;
  if (!memory.allocate(*services_.allocator, total, kPageBytes)) [[unlikely]] return XeHpgStatus::OutOfMemory;
  ArrayView<uint32_t> words;
  if (!memory.view().try_cast<uint32_t>(&words)) [[unlikely]] return XeHpgStatus::Invalid;
  memory.clean();   // the PML4 and both images start zeroed in memory, not only in the CPU's caches

  intel_mem::GgttPlacement placement;
  uint64_t rounded = 0;
  st = ggtt_placement(identity_, total, false, &placement, &rounded);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  ScopedGgttRange range(*ggtt_);
  st = from_mem_status(ggtt_->allocate(rounded, placement, range.slot()));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  const uint64_t base = range.address();
  st = from_mem_status(ggtt_->bind_contiguous(base, memory.bus(), total, intel_mem::CacheLevel::Cached, false));
  if (st == XeHpgStatus::Ok) st = invalidate_ggtt(*primary_->uncore, media_ ? media_->uncore.get() : nullptr, nullptr);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;

  // Steps 1 to 3: the recording context, its ring and the batch.
  XeHpgContextParams params;
  params.image_ggtt = base + image_at;
  params.ring_ggtt = base + ring_at;
  params.ring_size = static_cast<uint32_t>(kPageBytes);
  params.pml4 = memory.bus();
  XeHpgDefaultContextRecorder recorder(*services_.allocator);
  st = recorder.prepare(identity_, gt.topology, engine, gt.context_lists[index], params, words.subview(image_at / 4, image_bytes / 4),
                        words.subview(ring_at / 4, kPageBytes / 4), base + batch_at, words.subview(batch_at / 4, batch_bytes / 4));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;

  // The idle context of 10.3 on the same engine: two MI_NOOPs, software context ID 0.
  XeHpgContextParams idle_params = params;
  idle_params.image_ggtt = base + idle_image_at;
  idle_params.ring_ggtt = base + idle_ring_at;
  intel_mem::ContextSetup idle_setup;
  st = context_setup(identity_, engine, idle_params, &idle_setup);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  intel_mem::IntelMemLogicalContext idle(identity_.mem());
  st = from_mem_status(idle.create(idle_setup, words.subview(idle_image_at / 4, image_bytes / 4)));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  ArrayView<uint32_t> idle_ring = words.subview(idle_ring_at / 4, kPageBytes / 4);
  intel_mem::IntelMemCommandWriter writer(idle_ring);
  st = emit_idle_ring(writer);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(writer.written())));
  bool force = false;
  st = from_mem_status(idle.set_tail(kIdleRingTail, &force));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  uint64_t idle_descriptor = 0;
  st = idle_context_descriptor(identity_, idle_params.image_ggtt, &idle_descriptor);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;

  // The engine's port on its global status page (bound at step 14), the CSB pointers reset.
  ArrayView<uint32_t> pages;
  if (!status_pages_.view().try_cast<uint32_t>(&pages)) [[unlikely]] return XeHpgStatus::Invalid;
  const uint64_t page_offset = gt.status_page_ggtt[index] - status_pages_ggtt_;
  ArrayView<uint32_t> status_page;
  if (!pages.try_subview(page_offset / 4, kPageBytes / 4, &status_page)) [[unlikely]] return XeHpgStatus::Invalid;
  intel_mem::ExeclistConfig config;
  st = execlist_config(engine, status_page, gt.status_page_ggtt[index], &config);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  intel_mem::IntelMemExeclistEngine port(*gt.uncore, config);
  st = from_mem_status(port.reset_csb());
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;

  // Steps 4 and 5.
  const uint32_t slot = static_cast<uint32_t>(engine.engine_class);
  intel_mem::IntelMemGoldenContext& golden = gt.golden[slot].emplace(*services_.allocator);
  st = run_default_context_recording(recorder, port, software_ids_.next(), idle_descriptor, *services_.time, golden);
  recorder.release_context();
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    gt.golden[slot].reset();
    return st;
  }
  // The range goes back to scratch (ScopedGgttRange); the GPU must not keep translations of the memory given back.
  st = from_mem_status(ggtt_->release(base));
  *range.slot() = 0;
  if (st == XeHpgStatus::Ok) st = invalidate_ggtt(*primary_->uncore, media_ ? media_->uncore.get() : nullptr, nullptr);
  if (st != XeHpgStatus::Ok) [[unlikely]] gt.golden[slot].reset();
  return st;
}

const intel_mem::IntelMemGoldenContext* IntelXeHpgDevice::default_context(GtKind kind, intel_mem::EngineClass engine_class) const {
  const XeHpgGtState* g = gt(kind);
  const uint32_t slot = static_cast<uint32_t>(engine_class);
  if (!g || slot >= kEngineClassSlots || !g->golden[slot].has_value()) return nullptr;
  return &g->golden[slot].value();
}

// 7.1 step 17: the interrupt tree reset (with the errors latched before load), the vector attached, then enabled (direct execlists).
XeHpgStatus IntelXeHpgDevice::start_interrupts() {
  if (!interrupts_) {
    XeHpgInterruptOptions irq;
    irq.execlists = true;
    irq.opregion = options_.opregion;
    interrupts_ = UniquePointer<IntelXeHpgInterrupts>::make(*services_.allocator, identity_, primary_->engines,
                                                            media_ ? &media_->engines : nullptr, *primary_->uncore,
                                                            media_ ? media_->uncore.get() : nullptr, irq);
    if (!interrupts_) [[unlikely]] return XeHpgStatus::OutOfMemory;
  }
  XeHpgStatus st = interrupts_->reset(&latched_errors_);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  if (!line_attached_) attach_interrupt();
  return interrupts_->enable();
}

// 14.1 / 4.2: one MSI vector to the boot core. Without interrupt lines, a message line, an MSI capability or an addressable core the
// device is polled (poll()).
void IntelXeHpgDevice::attach_interrupt() {
  driver::IInterruptLines* lines = services_.interrupts;
  if (!lines || !services_.pci) return;
  const uint64_t destination = options_.msi_destination.has_value() ? options_.msi_destination.value() : kernel::core_hardware_id(0);
  if (destination > kMsiMaxDestination) return;
  const Optional<driver::IInterruptLines::MessageLine> message = lines->allocate_message_line();
  if (!message.has_value() || message.value().vector > 0xFFFFu) return;
  msi_.emplace(*services_.pci);
  if (!msi_.value().enable(pci_.address, kMsiBase | (destination << 12), static_cast<uint16_t>(message.value().vector))) {
    msi_.reset();
    return;
  }
  (void)work_.start("intel-xehpg", &IntelXeHpgDevice::deferred_routine, this);
  // A message is an edge: one per message the device sends.
  if (!lines->attach(message.value().number, false, true, &IntelXeHpgDevice::fast_routine, this, "intel-xehpg")) {
    work_.stop();
    msi_.reset();
    return;
  }
  line_ = message.value().number;
  line_attached_ = true;
}

void IntelXeHpgDevice::detach_interrupt() {
  if (line_attached_ && services_.interrupts) services_.interrupts->detach(line_, &IntelXeHpgDevice::fast_routine, this);
  line_attached_ = false;
  work_.stop();
  msi_.reset();   // MSI off, the legacy pin back
}

// 7.1 step 19 for one GT: power gating (15.3, with the hysteresis: the GuC does not manage power here) and host RC6 (15.1).
XeHpgStatus IntelXeHpgDevice::start_power(XeHpgGtState& gt) {
  XeHpgStatus st = enable_power_gating(*gt.uncore, gt.engines, false);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  gt.power_gating = true;
  st = rc6_enable_host(*gt.uncore);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  gt.rc6 = true;
  return XeHpgStatus::Ok;
}

void IntelXeHpgDevice::release_wells(XeHpgGtState& gt) {
  if (!gt.wells_held || !gt.forcewake) return;
  gt.forcewake->put_now(gt.forcewake->domains());
  gt.wells_held = false;
}

// Everything the device enabled, off: interrupts (reset, the vector detached), RC6 and power gating, the wells. Registers only.
void IntelXeHpgDevice::quiesce() {
  detach_interrupt();
  if (interrupts_) (void)interrupts_->reset();
  for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
    if (!g || !g->uncore) continue;
    if (g->rc6) (void)rc6_disable_host(*g->uncore);
    if (g->power_gating) (void)disable_power_gating(*g->uncore);
    g->rc6 = false;
    g->power_gating = false;
    release_wells(*g);
    // The accesses above leave wells in their hold time: every request withdrawn (6.2, "at driver stop").
    if (g->forcewake) (void)g->forcewake->reset();
  }
}

// Gives back everything start() took, in reverse: the parts that use the GTs first, bus mastering last.
void IntelXeHpgDevice::release_all() {
  interrupts_.reset();
  if (ggtt_ && status_pages_ggtt_ != 0) (void)ggtt_->release(status_pages_ggtt_);
  status_pages_ggtt_ = 0;
  ggtt_.reset();
  tlb_.reset();
  status_pages_.release();
  scratch_system_.release();
  scratch_local_ = LocalAllocation{};
  scratch_address_ = 0;
  local_.reset();
  media_.reset();
  primary_.reset();
  hwmon_.reset();
  pcode_.reset();
  bar0_ = nullptr;
  ggtt_window_ = nullptr;
  if (pci_enabled_ && services_.pci) disable_bus_master(*services_.pci, pci_.address);
  pci_enabled_ = false;
  state_ = State::Stopped;
}

void IntelXeHpgDevice::stop() {
  kernel::ScopedMutex guard(mutex_);
  if (state_ == State::Stopped && !pci_enabled_) return;
  quiesce();
  // 15.4: the driver FLR "at unload" (discrete parts, unless the firmware disabled it).
  if (bar0_ && services_.time && identity_.valid() && identity_.dg2_class() && options_.flr && state_ != State::Stopped) {
    (void)IntelXeHpgGu::driver_flr(*bar0_, *services_.time, &flr_result_);
  }
  release_all();
}

// ------------------------------------------------------------------------------------------------------------------- suspend / resume

XeHpgStatus IntelXeHpgDevice::suspend() {
  kernel::ScopedMutex guard(mutex_);
  if (state_ != State::Running) [[unlikely]] return XeHpgStatus::NotReady;
  // 15.7 step 1: no protected-content session or display is driven by this unit. Step 2: the unit keeps no buffer in local memory but the
  // scratch page, which resume() clears again; the GGTT is written again from its shadow.
  // Step 3: per GT the wells taken, power gating and RC6 off (no GuC to suspend: item G4).
  XeHpgStatus result = XeHpgStatus::Ok;
  for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
    if (!g) continue;
    XeHpgStatus st = start_forcewake(*g);
    if (st == XeHpgStatus::Ok) st = disable_power_gating(*g->uncore);
    g->power_gating = false;
    if (st == XeHpgStatus::Ok) st = rc6_disable_host(*g->uncore);
    g->rc6 = false;
    if (st != XeHpgStatus::Ok && result == XeHpgStatus::Ok) [[unlikely]] result = st;
  }
  // Step 4: interrupts off (14.1 step 1). The vector stays attached: the master is off, so nothing arrives.
  if (interrupts_) {
    const XeHpgStatus st = interrupts_->reset();
    if (st != XeHpgStatus::Ok && st != XeHpgStatus::FirmwareFailed && result == XeHpgStatus::Ok) [[unlikely]] result = st;
  }
  // The wells back and the forcewake state cleared ("before suspend", 6.2).
  for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
    if (!g) continue;
    release_wells(*g);
    (void)g->forcewake->reset();
  }
  state_ = State::Suspended;
  return result;
}

// Steps 7 to 9 and 12 to 14, 16 for one GT, as after a full reset (7.1, last paragraph).
XeHpgStatus IntelXeHpgDevice::restart_gt(XeHpgGtState& gt) {
  XeHpgStatus st = start_forcewake(gt);
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Forcewake, st);
  st = start_steering(gt);
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Steering, st);
  st = program_pat(identity_, *gt.uncore, *gt.mcr);
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Pat, st);
  DeviceStep step = DeviceStep::None;
  st = program_gt(gt, &step);
  if (st != XeHpgStatus::Ok) [[unlikely]] return fail(step, st);
  return XeHpgStatus::Ok;
}

XeHpgStatus IntelXeHpgDevice::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (state_ != State::Suspended) [[unlikely]] return XeHpgStatus::NotReady;
  XeHpgStatus st = [&]() -> XeHpgStatus {
    // 1 and 2: the boot firmware (pcode 0x7e) and the device-level workaround.
    XeHpgStatus s = discrete_start(true);
    if (s != XeHpgStatus::Ok) [[unlikely]] return s;
    // 3: the GGTT written again from its shadow and the scratch page cleared (local memory lost its contents in D3cold).
    for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
      if (!g) continue;
      s = start_forcewake(*g);
      if (s != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Forcewake, s);
    }
    s = clear_scratch();
    if (s == XeHpgStatus::Ok) s = from_mem_status(ggtt_->restore());
    if (s == XeHpgStatus::Ok) s = invalidate_ggtt(*primary_->uncore, media_ ? media_->uncore.get() : nullptr, nullptr);
    if (s != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Ggtt, s);
    // 4: each GT as after a full reset.
    for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
      if (!g) continue;
      s = restart_gt(*g);
      if (s != XeHpgStatus::Ok) [[unlikely]] return s;
    }
    s = start_interrupts();
    if (s != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Interrupts, s);
    for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
      if (!g) continue;
      s = start_power(*g);
      if (s != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Power, s);
    }
    for (XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
      if (g) release_wells(*g);
    }
    return XeHpgStatus::Ok;
  }();
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    quiesce();
    release_all();
    return st;
  }
  failed_step_ = DeviceStep::Running;
  state_ = State::Running;
  return XeHpgStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------ resets

XeHpgStatus IntelXeHpgDevice::reset_gt(GtKind kind) {
  kernel::ScopedMutex guard(mutex_);
  if (state_ != State::Running) [[unlikely]] return XeHpgStatus::NotReady;
  XeHpgGtState* g = gt_mut(kind);
  if (!g) [[unlikely]] return XeHpgStatus::Unsupported;
  XeHpgStatus st = [&]() -> XeHpgStatus {
    XeHpgStatus s = start_forcewake(*g);
    if (s != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Forcewake, s);
    s = g->reset->reset_gt(false);
    if (s != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Engines, s);
    // The GT lost RC6, power gating and the engine interrupt masks with everything else.
    g->rc6 = false;
    g->power_gating = false;
    release_wells(*g);
    s = restart_gt(*g);
    if (s != XeHpgStatus::Ok) [[unlikely]] return s;
    s = start_interrupts();
    if (s != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Interrupts, s);
    s = start_power(*g);
    if (s != XeHpgStatus::Ok) [[unlikely]] return fail(DeviceStep::Power, s);
    release_wells(*g);
    return XeHpgStatus::Ok;
  }();
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    quiesce();
    release_all();
  }
  return st;
}

XeHpgStatus IntelXeHpgDevice::reset_engine(GtKind kind, intel_mem::EngineClass engine_class, uint32_t instance, uint32_t* affected_out) {
  kernel::ScopedMutex guard(mutex_);
  if (affected_out) *affected_out = 0;
  if (state_ != State::Running) [[unlikely]] return XeHpgStatus::NotReady;
  XeHpgGtState* g = gt_mut(kind);
  if (!g) [[unlikely]] return XeHpgStatus::Unsupported;
  uint32_t affected = 0;
  XeHpgStatus st = g->reset->reset_engine(engine_class, instance, &affected);
  if (affected_out) *affected_out = affected;
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  // The engine registers of every engine the reset took (7.2: the engine list is lost on an engine reset).
  const XeHpgEngine* first = g->engines.first_render_compute();
  bool redo_ccs = false;
  for (uint32_t i = 0; i < g->engines.count; ++i) {
    if (((affected >> i) & 1u) == 0) continue;
    const XeHpgEngine& engine = g->engines.engines[i];
    st = program_engine_defaults(identity_, engine, g->status_page_ggtt[i], *g->uncore);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    WaApplyResult result;
    st = apply_workarounds(identity_, g->kind, g->engine_lists[i], *g->uncore, *g->mcr, &result);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    redo_ccs |= first == &engine;
  }
  if (redo_ccs && g->has_ccs) {
    WaApplyResult result;
    st = apply_workarounds(identity_, g->kind, g->ccs_list, *g->uncore, *g->mcr, &result);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  return XeHpgStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------- interrupts

bool IntelXeHpgDevice::fast_routine(void* context) {
  IntelXeHpgDevice* self = static_cast<IntelXeHpgDevice*>(context);
  IntelXeHpgInterrupts* tree = self->interrupts_.get();
  if (!tree) return false;
  uint32_t master = 0;
  const IrqClaim claim = tree->top_half(&master);
  if (claim == IrqClaim::NotOurs) return false;
  if (claim == IrqClaim::Pending) {
    __atomic_fetch_or(&self->pending_master_, master | kClaimedMarker, __ATOMIC_ACQ_REL);
    self->work_.signal();
  }
  return true;
}

void IntelXeHpgDevice::deferred_routine(void* context) { static_cast<IntelXeHpgDevice*>(context)->service_pending(); }

// 14.2 steps 3 to 7 for what the top half claimed. Bit 31 of the pending word only says "the top half claimed something" (GFX_MSTR_IRQ
// bit 31 is the integrated path's master enable, never a source on this family's tile path).
void IntelXeHpgDevice::service_pending() {
  XeHpgInterruptReport report;
  {
    kernel::ScopedMutex guard(service_mutex_);
    const uint32_t pending = __atomic_exchange_n(&pending_master_, 0u, __ATOMIC_ACQ_REL);
    if (pending == 0 || !interrupts_) return;
    (void)interrupts_->service(pending & ~kClaimedMarker, &report);
    last_report_ = report;
    __atomic_fetch_add(&serviced_, uint64_t{1}, __ATOMIC_RELAXED);
  }
  EngineListener listener = __atomic_load_n(&listener_, __ATOMIC_ACQUIRE);
  if (listener) listener(__atomic_load_n(&listener_context_, __ATOMIC_ACQUIRE), report);
}

bool IntelXeHpgDevice::engine_status_page(GtKind kind, uint32_t index, ArrayView<uint32_t>* view, uint64_t* ggtt) {
  const XeHpgGtState* g = gt(kind);
  if (!g || index >= g->engines.count || status_pages_ggtt_ == 0) [[unlikely]] return false;
  ArrayView<uint32_t> pages;
  if (!status_pages_.view().try_cast<uint32_t>(&pages)) [[unlikely]] return false;
  const uint64_t at = g->status_page_ggtt[index];
  if (at < status_pages_ggtt_) [[unlikely]] return false;
  if (!pages.try_subview((at - status_pages_ggtt_) / 4, kStatusPageBytes / 4, view)) [[unlikely]] return false;
  *ggtt = at;
  return true;
}

intel_mem::IntelMemUncore* IntelXeHpgDevice::uncore(GtKind kind) const {
  const XeHpgGtState* g = gt(kind);
  return g ? g->uncore.get() : nullptr;
}

intel_mem::IntelMemMcr* IntelXeHpgDevice::mcr(GtKind kind) const {
  const XeHpgGtState* g = gt(kind);
  return g ? g->mcr.get() : nullptr;
}

bool IntelXeHpgDevice::poll() {
  if (state_ != State::Running || !interrupts_) return false;
  const bool claimed = fast_routine(this);
  if (!claimed) return false;
  if (!work_.threaded()) {
    (void)work_.pump();
    service_pending();
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------- probe

XeHpgStatus IntelXeHpgDevice::uapi_inputs(uint64_t system_memory_bytes, uint64_t system_free_bytes, XeHpgUapiInputs* out) const {
  *out = XeHpgUapiInputs{};
  if (state_ != State::Running || !primary_) [[unlikely]] return XeHpgStatus::NotReady;
  XeHpgUapiInputs in;
  in.pci_device_id = pci_.device_id;
  in.primary.topology = &primary_->topology;
  in.primary.engines = &primary_->engines;
  in.primary.clock = primary_->clock;
  if (media_) {
    in.media.topology = &media_->topology;
    in.media.engines = &media_->engines;
    in.media.clock = media_->clock;
  }
  in.system_memory_bytes = system_memory_bytes;
  in.system_free_bytes = system_free_bytes;
  if (local_) {
    in.local = &local_layout_;
    in.local_free_bytes = local_->free_bytes();
    in.local_free_visible_bytes = local_->free_visible_bytes();
  }
  // 7.1 step 18: every engine class user space can submit to has its template (start() does not run without them).
  bool recorded = true;
  for (const XeHpgGtState* g : GtList{primary_.get(), media_.get()}) {
    if (!g) continue;
    for (const XeHpgEngine& e : g->engines.view()) {
      const uint32_t slot = static_cast<uint32_t>(e.engine_class);
      if (e.engine_class != intel_mem::EngineClass::Other) recorded &= slot < kEngineClassSlots && g->golden[slot].has_value();
    }
  }
  in.default_context_recorded = recorded;
  *out = in;
  return XeHpgStatus::Ok;
}

uint64_t IntelXeHpgDevice::vram_bytes() const {
  if (local_) return local_->usable_bytes();
  return stolen_layout_.bytes;
}

int32_t IntelXeHpgDevice::temperature_millicelsius() {
  if (!hwmon_ || state_ != State::Running) return -1;
  int32_t value = 0;
  if (hwmon_->package_temperature_mc(&value) != XeHpgStatus::Ok) return -1;
  return value;
}

}  // namespace hardware::intel_xehpg
