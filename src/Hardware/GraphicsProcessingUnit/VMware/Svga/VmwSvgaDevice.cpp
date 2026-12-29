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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDevice.hpp"

namespace hardware::vmw_svga {

const char* device_step_name(DeviceStep step) {
  switch (step) {
    case DeviceStep::None: return "running";
    case DeviceStep::Config: return "a service is missing";
    case DeviceStep::Registers: return "register window too small";
    case DeviceStep::Identify: return "device does not answer or speaks no known SVGA version";
    case DeviceStep::FifoWindow: return "FIFO memory not mapped";
    case DeviceStep::VramWindow: return "VRAM not mapped";
    case DeviceStep::Enable: return "FIFO set-up failed";
    case DeviceStep::CommandPath: return "no command path (command buffers did not start)";
    case DeviceStep::OTables: return "object tables not set up";
    case DeviceStep::Gmrs: return "GMRs not set up";
    case DeviceStep::DummyQuery: return "dummy query buffer not set up";
    case DeviceStep::Display: return "no display mode could be shown";
    case DeviceStep::Changed: return "device changed across suspend";
    case DeviceStep::NotSuspended: return "not suspended";
    case DeviceStep::Refused: return "suspend refused: 3D objects cannot be re-created";
  }
  return "?";
}

VmwSvgaDevice::VmwSvgaDevice(const VmwSvgaDeviceConfig& config)
    : config_(config), registers_(config.personality, *config.registers), irq_(registers_, *config.time) {}

VmwSvgaDevice::~VmwSvgaDevice() { stop(); }

bool VmwSvgaDevice::fail(DeviceStep step) {
  failed_ = step;
  // The host's log (vmware.log) gets the reason, as Linux reports its failures there. NotSuspended and Refused are the caller's, not the device's.
  if (config_.backdoor != nullptr && step != DeviceStep::NotSuspended && step != DeviceStep::Refused) {
    char text[96];
    uint32_t n = 0;
    const auto append = [&](StringView part) {
      for (uint64_t i = 0; i < part.size() && n < sizeof(text); ++i) text[n++] = part[i];
    };
    append(StringView("vmw_svga: start failed: "));
    append(StringView(device_step_name(step)));
    (void)vmw_host_log(*config_.backdoor, StringView(text, n));
  }
  return false;
}

bool VmwSvgaDevice::submit_commands(ConstByteView commands) {
  IVmwSvgaCommandSink* sink = __atomic_load_n(&sink_, __ATOMIC_ACQUIRE);
  if (sink == nullptr) [[unlikely]] return false;
  return sink->submit_commands(commands);
}

bool VmwSvgaDevice::submit_dx(uint32_t cid, ConstByteView commands) {
  if (!sink_cbs_ || __atomic_load_n(&sink_, __ATOMIC_ACQUIRE) == nullptr) [[unlikely]] return false;
  return cbs_.value().submit(0, commands, cid) == CbStatus::Ok;
}

void VmwSvgaDevice::on_irq_flags(uint32_t flags) {
  if ((flags & (reg::kIrqflagCommandBuffer | reg::kIrqflagError)) != 0 && cbs_.has_value()) cbs_.value().process();
  if ((flags & (reg::kIrqflagAnyFence | reg::kIrqflagFenceGoal | reg::kIrqflagRegFenceGoal)) != 0 && fences_.has_value()) fences_.value().update();
}

void VmwSvgaDevice::buffer_dropped() {
  if (fences_.has_value()) fences_.value().note_commands_lost();
}

bool VmwSvgaDevice::identify_all(VmwSvgaDeviceInfo& out) {
  const bool dma = config_.allocator != nullptr;
  if (identify(registers_, nullptr, dma, out) != IdentifyStatus::Ok) [[unlikely]] return fail(DeviceStep::Identify);
  if (config_.personality != Personality::Svga2 || out.fifo_bytes == 0) return true;
  // Step 1 maps the FIFO; its size is SVGA_REG_MEM_SIZE, known now. Step 8 reads its capability word: identify again with it.
  fifo_memory_ = config_.windows->map_fifo(out.fifo_bytes);
  if (fifo_memory_ == nullptr || fifo_memory_->length() < out.fifo_bytes) [[unlikely]] {
    fifo_memory_ = nullptr;
    return fail(DeviceStep::FifoWindow);
  }
  if (identify(registers_, fifo_memory_, dma, out) != IdentifyStatus::Ok) [[unlikely]] return fail(DeviceStep::Identify);
  return true;
}

void VmwSvgaDevice::build_parts() {
  allocators::IAllocator& allocator = *config_.allocator;
  if (fifo_memory_ != nullptr) {
    fifo_.emplace(registers_, *fifo_memory_, *config_.time);
    fifo_sink_.emplace(fifo_.value());
    fifo_waiter_.emplace(irq_);
  }
  if (info_.command_buffers) {
    cbs_.emplace(registers_, allocator, irq_);
    cbs_.value().set_drop_hook(this);
  }
  fences_.emplace(registers_, fifo_.has_value() ? &fifo_.value() : nullptr, irq_, *config_.time);
  if (info_.mobs_usable) {
    mobs_.emplace(allocator, *this, fences_.value());
    gb_surfaces_.emplace(allocator, *this, fences_.value(), mobs_.value());
  }
  if (info_.gmrs_usable) gmrs_.emplace(registers_, allocator, this, &fences_.value());
  if (info_.has(reg::kCap3d)) {
    host_surfaces_.emplace(*this, fences_.value());
    VmwSvgaMobs* mobs = mobs_.has_value() ? &mobs_.value() : nullptr;
    contexts_.emplace(allocator, *this, fences_.value(), mobs, this);
    shaders_.emplace(allocator, *this, this, mobs, contexts_.value());
    queries_.emplace(allocator, *this, this, fences_.value(), mobs, contexts_.value());
    dx_state_.emplace(this, contexts_.value());
  }
  built_ = true;
}

bool VmwSvgaDevice::start_display(bool again) {
  if (!again) {
    VmwSvgaDisplayParts parts;
    parts.info = &info_;
    parts.registers = &registers_;
    parts.vram = vram_;
    switch (info_.backend) {
      case DisplayBackend::LegacyUnit:
        legacy_.emplace(registers_, fifo(), sink() != nullptr ? this : nullptr, info_, traces_);
        parts.legacy = &legacy_.value();
        break;
      case DisplayBackend::ScreenObjects:
        screen_objects_.emplace(*this, fences_.value());
        parts.screen_objects = &screen_objects_.value();
        break;
      case DisplayBackend::ScreenTargets:
        if (!gb_surfaces_ok_) [[unlikely]] return false;
        screen_targets_.emplace(*this, fences_.value(), gb_surfaces_.value());
        parts.screen_targets = &screen_targets_.value();
        break;
    }
    display_.emplace(*config_.allocator, parts);
  }
  if (screen_objects_.has_value() && screen_objects_.value().start(info_) != ScreenStatus::Ok) [[unlikely]] return false;
  if (screen_targets_.has_value() && screen_targets_.value().start(info_) != TargetStatus::Ok) [[unlikely]] return false;
  display_up_ = true;
  return again ? display_.value().restore_layout() : display_.value().initialize();
}

bool VmwSvgaDevice::bring_up(bool again) {
  failed_ = DeviceStep::None;
  // Steps 2 to 13 (step 1, the PCI side, is the registration's).
  VmwSvgaDeviceInfo found;
  if (!identify_all(found)) [[unlikely]] return false;
  if (again) {
    const bool same = found.personality == info_.personality && found.capabilities == info_.capabilities &&
                      found.capabilities2 == info_.capabilities2 && found.vram_bytes == info_.vram_bytes && found.fifo_bytes == info_.fifo_bytes &&
                      found.backend == info_.backend && found.mobs_usable == info_.mobs_usable && found.shader_model == info_.shader_model;
    if (!same) [[unlikely]] return fail(DeviceStep::Changed);
  }
  info_ = found;
  if (info_.backend != DisplayBackend::ScreenTargets) {
    vram_ = config_.windows->map_vram(info_.vram_bytes);
    if (vram_.size() < info_.vram_bytes || info_.vram_bytes == 0) [[unlikely]] {
      vram_ = ByteView();
      return fail(DeviceStep::VramWindow);
    }
  }
  if (!built_) build_parts();

  // Step 9: the stale status acknowledged, the line attached; the mask stays 0.
  (void)irq_.install(info_.has(reg::kCapIrqmask), config_.lines, config_.messages, this);
  irq_installed_ = true;
  if (fifo_.has_value() && irq_.supported()) fifo_.value().set_waiter(&fifo_waiter_.value());

  // Step 14.
  const VmwSvgaEnableResult enabled = enable_device(registers_, info_, fifo_.has_value() ? &fifo_.value() : nullptr, false, saved_);
  if (enabled.status != EnableStatus::Ok) [[unlikely]] {
    (void)take_down(false);
    return fail(DeviceStep::Enable);
  }
  enabled_ = true;
  traces_ = enabled.traces;

  // Step 15: command buffers, else the FIFO (SVGA II), else none.
  IVmwSvgaCommandSink* path = nullptr;
  sink_cbs_ = false;
  if (cbs_.has_value() && cbs_.value().start(info_) == CbStatus::Ok) {
    path = &cbs_.value();
    sink_cbs_ = true;
  } else if (fifo_.has_value() && fifo_.value().configured()) {
    path = &fifo_sink_.value();
  }
  if (path == nullptr && (info_.has_command_path || info_.backend != DisplayBackend::LegacyUnit)) [[unlikely]] {
    (void)take_down(false);
    return fail(DeviceStep::CommandPath);
  }
  fences_.value().start(info_, enabled.fence, path);
  set_sink(path);
  if (path != nullptr) {
    (void)irq_.self_check([&] {
      uint64_t fence = 0;
      return fences_.value().emit(&fence) == FenceEmitStatus::Ok;
    });   // (false: the unit polls from now on)
  }

  // Step 16.
  if (mobs_.has_value()) {
    if (mobs_.value().start(info_) != MobLifeStatus::Ok || mobs_.value().setup_otables() != MobLifeStatus::Ok) [[unlikely]] {
      (void)take_down(false);
      return fail(DeviceStep::OTables);
    }
    mobs_ok_ = true;
  }
  // Step 17: without the pool the engine keeps its inline buffers.
  if (sink_cbs_) (void)cbs_.value().enable_pool(mobs_ok_ ? &mobs_.value() : nullptr);
  if (gmrs_.has_value() && path != nullptr) {
    const GmrStatus gmrs = gmrs_.value().start(info_);
    if (gmrs == GmrStatus::NoMemory) [[unlikely]] {   // (NotStarted: the device reports no GMR ids, which is not an error)
      (void)take_down(false);
      return fail(DeviceStep::Gmrs);
    }
    gmrs_ok_ = gmrs == GmrStatus::Ok;
  }
  // Step 18.
  MobLifeStatus dummy_mob = MobLifeStatus::Ok;
  GmrStatus dummy_gmr = GmrStatus::Ok;
  if (mobs_ok_) dummy_mob = dummy_.create(mobs_.value());
  else if (gmrs_ok_) dummy_gmr = dummy_.create(gmrs_.value(), *config_.allocator, fences_.value());
  if (dummy_mob != MobLifeStatus::Ok || dummy_gmr != GmrStatus::Ok) [[unlikely]] {
    (void)take_down(false);
    return fail(DeviceStep::DummyQuery);
  }
  // Step 19.
  (void)identify_driver(registers_, info_, config_.os_version);

  if (gb_surfaces_.has_value() && mobs_ok_) gb_surfaces_ok_ = gb_surfaces_.value().start(info_) == SurfaceOpStatus::Ok;
  if (host_surfaces_.has_value() && path != nullptr) host_surfaces_ok_ = host_surfaces_.value().start(info_) == SurfaceOpStatus::Ok;
  const uint32_t fifo_min = fifo() != nullptr ? fifo()->min() : 0;
  const uint32_t hardware_version = fifo() != nullptr ? fifo()->hardware_version() : 0;
  three_d_ = path != nullptr && three_d_available(info_, fifo_min, hardware_version);
  // 3D contexts, shaders and queries (10.5, 11) where 7.3 allows 3D.
  three_d_ok_ = three_d_ && contexts_.has_value() && contexts_.value().start(info_, true, sink_cbs_) == ContextStatus::Ok &&
                shaders_.value().start(info_) == ShaderStatus::Ok && queries_.value().start(info_) == QueryStatus::Ok;
  // The DX state where the device has DX contexts (NotStarted otherwise is not a failure: pre-DX 3D still runs).
  dx_state_ok_ = three_d_ok_ && dx_state_.value().start(info_) == DxStateStatus::Ok;

  if (!start_display(again)) [[unlikely]] {
    (void)take_down(false);
    return fail(DeviceStep::Display);
  }
  if (!cursor_.has_value())
    cursor_.emplace(*config_.allocator, registers_, fifo(), *this, fences_.value(), mobs_ok_ ? &mobs_.value() : nullptr, sink_cbs_);
  cursor_ok_ = path != nullptr && cursor_.value().start(info_) == CursorStatus::Ok;   // (no cursor: the desktop draws its own)
  // The video overlay (13.1): the FIFO's capabilities as configured; the escapes go down the command path.
  if (!overlay_.has_value() && fifo() != nullptr) overlay_.emplace(*this, info_, fifo()->capabilities());
  overlay_ok_ = path != nullptr && overlay_.has_value() && overlay_.value().supported();
  if (overlay_ok_) overlay_.value().start();

  // Step 20.
  show_device(registers_);
  state_ = State::Running;
  return true;
}

#if defined(VMW_SVGA_GRAPHICS_DEVICE)
VmwSvgaGraphicsParts VmwSvgaDevice::graphics_parts() {
  VmwSvgaGraphicsParts parts;
  parts.sink = this;
  parts.fences = fences_.has_value() ? &fences_.value() : nullptr;
  parts.contexts = contexts();
  parts.shaders = shaders();
  parts.gb_surfaces = gb_surfaces();
  parts.host_surfaces = host_surfaces();
  parts.gmrs = gmrs();
  parts.display = display_.has_value() ? &display_.value() : nullptr;
  parts.screen_objects = screen_objects_.has_value() ? &screen_objects_.value() : nullptr;
  return parts;
}

VmwSvgaGraphicsDevice* VmwSvgaDevice::graphics_device() {
  if (graphics_.has_value()) {
    VmwSvgaGraphicsDevice& g = graphics_.value();
    // A started device stays the device (also while suspended: its objects come back at resume; also when lost, until its user let go of every
    // object it holds - then a restarted device gets a new one).
    if (g.started() && (!g.lost() || g.handles() != 0 || state_ != State::Running)) return &g;
  }
  if (state_ != State::Running || !three_d_ok_) return nullptr;
  graphics_.reset();
  graphics_.emplace(*config_.allocator);
  if (graphics_.value().start(graphics_parts()) != GraphicsStatus::Ok) [[unlikely]] {
    graphics_.reset();
    return nullptr;
  }
  return &graphics_.value();
}
#endif

bool VmwSvgaDevice::take_down(bool keep_layout) {
  bool clean = true;
  // The graphics device's objects go first (suspend evicted them already).
#if defined(VMW_SVGA_GRAPHICS_DEVICE)
  if (!keep_layout && graphics_.has_value()) graphics_.value().shutdown();
#endif
  if (overlay_ok_) clean &= overlay_.value().stop_all();   // (streams stopped while commands still run; resume does not bring them back)
  overlay_ok_ = false;
  if (enabled_) hide_device(registers_);   // 7.2 step 1
  if (display_up_ && display_.has_value()) {
    if (keep_layout) {
      clean &= display_.value().suspend_display();
    } else {
      display_.value().shutdown();
      display_up_ = false;
    }
  }
  if (cursor_ok_) cursor_.value().stop();
  cursor_ok_ = false;
  if (dummy_.valid()) clean &= dummy_.release();
  // 7.2 step 2: the 3D objects first (they hold MOBs), queries and shaders before their contexts.
  if (three_d_ok_) {
    clean &= queries_.value().destroy_all();
    clean &= shaders_.value().destroy_all();
    clean &= contexts_.value().destroy_all();   // (a DX context's views and state objects go with its COTables)
    dx_state_.value().forget_all();
    queries_.value().forget_all();
    shaders_.value().forget_all();
    contexts_.value().forget_all();
  }
  three_d_ok_ = false;
  dx_state_ok_ = false;
  if (gb_surfaces_ok_) gb_surfaces_.value().forget_all();   // (none is left but the display's, destroyed above)
  gb_surfaces_ok_ = false;
  host_surfaces_ok_ = false;
  if (sink_cbs_) clean &= cbs_.value().release_pool() == CbStatus::Ok;
  if (mobs_ok_) clean &= mobs_.value().take_down() == MobLifeStatus::Ok;
  mobs_ok_ = false;
  if (gmrs_ok_) gmrs_.value().stop();
  gmrs_ok_ = false;
  // 7.2 step 3.
  if (fences_.has_value()) fences_.value().stop();
  if (cbs_.has_value()) clean &= cbs_.value().stop();
  set_sink(nullptr);
  sink_cbs_ = false;
  // 7.2 steps 4 to 6.
  if (enabled_) {
    const VmwSvgaDisableResult disabled =
        disable_device(registers_, info_, fifo_.has_value() ? &fifo_.value() : nullptr, saved_, *config_.time, kIdleTimeoutUs);
    clean &= disabled.idle;
    enabled_ = false;
  }
  if (fifo_.has_value()) fifo_.value().set_waiter(nullptr);
  if (irq_installed_) irq_.uninstall();
  irq_installed_ = false;
  // The device no longer reads guest memory: what never got its fence goes now.
  if (mobs_.has_value()) mobs_.value().release_all();
  if (screen_objects_.has_value() && !keep_layout) screen_objects_.value().forget_all();
  if (screen_targets_.has_value() && !keep_layout) screen_targets_.value().forget_all();
  three_d_ = false;
  clean_ = clean;
  return clean;
}

bool VmwSvgaDevice::start() {
  if (state_ != State::Stopped) [[unlikely]] return state_ == State::Running;
  if (config_.registers == nullptr || config_.windows == nullptr || config_.allocator == nullptr || config_.time == nullptr) [[unlikely]]
    return fail(DeviceStep::Config);
  if (!registers_.space_fits()) [[unlikely]] return fail(DeviceStep::Registers);
  return bring_up(false);
}

void VmwSvgaDevice::stop() {
  if (state_ == State::Stopped) return;
  (void)take_down(false);
  state_ = State::Stopped;
}

bool VmwSvgaDevice::suspend() {
  if (state_ != State::Running) [[unlikely]] return fail(DeviceStep::NotSuspended);
  // 15 step 1: the graphics device's surfaces, shaders and context read back into guest memory and destroyed.
#if defined(VMW_SVGA_GRAPHICS_DEVICE)
  VmwSvgaGraphicsDevice* graphics = graphics_.has_value() && graphics_.value().usable() ? &graphics_.value() : nullptr;
  if (graphics != nullptr && graphics->evict() != GraphicsStatus::Ok) [[unlikely]] return fail(DeviceStep::Refused);
#endif
  // Linux refuses to hibernate while objects it cannot evict are alive (15 step 1): here every surface but the display's.
  const uint32_t display_surfaces = screen_targets_.has_value() ? screen_targets_.value().defined_count() : 0;
  const bool other_gb = gb_surfaces_ok_ && gb_surfaces_.value().live() > display_surfaces;
  const bool other_host = host_surfaces_ok_ && host_surfaces_.value().live() != 0;
  // 3D objects too: a context's state, a shader or a query would have to be read back and defined again, which nothing above the unit asks for.
  const bool other_3d = three_d_ok_ && (contexts_.value().count() != 0 || shaders_.value().live() != 0 || queries_.value().live() != 0);
  if (other_gb || other_host || other_3d) [[unlikely]] {
#if defined(VMW_SVGA_GRAPHICS_DEVICE)
    if (graphics != nullptr) (void)graphics->restore(graphics_parts());   // (the device runs on: the evicted objects come back)
#endif
    return fail(DeviceStep::Refused);
  }
  const bool clean = take_down(true);
  state_ = State::Suspended;
  failed_ = DeviceStep::None;
  return clean;
}

bool VmwSvgaDevice::resume() {
  if (state_ == State::Running) return true;
  if (state_ != State::Suspended) [[unlikely]] return fail(DeviceStep::NotSuspended);
  if (!bring_up(true)) [[unlikely]] {
    state_ = State::Stopped;   // (everything was undone; the host stops and drops the instance)
#if defined(VMW_SVGA_GRAPHICS_DEVICE)
    if (graphics_.has_value()) graphics_.value().shutdown();
#endif
    return false;
  }
  // 15: the graphics device's objects defined again and their contents written back. A device that cannot (3D gone, a refused define) loses
  // them: the graphics device fails every call from then on, and the display runs on.
#if defined(VMW_SVGA_GRAPHICS_DEVICE)
  if (graphics_.has_value() && graphics_.value().evicted()) {
    if (!three_d_ok_ || graphics_.value().restore(graphics_parts()) != GraphicsStatus::Ok) [[unlikely]] graphics_.value().shutdown();
  }
#endif
  return true;
}

}  // namespace hardware::vmw_svga
