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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfdDebug.hpp"

namespace hardware::amd_core {

using namespace uapi_err;
namespace k = uapi::kfd;
namespace ec = uapi::kfd::kfd_dbg_trap_exception_code;
namespace rs = uapi::kfd::kfd_dbg_runtime_state;
namespace ops = uapi::kfd::kfd_dbg_trap_operations;

namespace {

constexpr uint64_t kMaskRuntime = kfd_ec_mask(ec::kEcProcessRuntime);
constexpr uint64_t kMaskMemoryViolation = kfd_ec_mask(ec::kEcDeviceMemoryViolation);
constexpr uint64_t kMaskQueueNew = kfd_ec_mask(ec::kEcQueueNew);
constexpr uint64_t kMaskQueueDelete = kfd_ec_mask(ec::kEcDeviceQueueDelete);
constexpr uint32_t kNotFound = 0xFFFFFFFF;
constexpr int kEnodata = -61;
constexpr uint32_t kInvalidWatchId = 0xFFFFFFFF;   // KFD_DEBUGGER_INVALID_WATCH_POINT_ID as the u32 the caller reads
constexpr uint64_t kCsaErrPayload = 0x18, kCsaErrEvent = 0x20;   // kfd_context_save_area_header

uint64_t field(ConstByteView args, const uapi::UapiField& f) { return uapi_get(args, f).value_or(0); }
uint32_t field32(ConstByteView args, const uapi::UapiField& f) { return static_cast<uint32_t>(field(args, f)); }
void store(ByteView args, const uapi::UapiField& f, uint64_t value) { (void)uapi_put(args, f, value); }

uint32_t word_at(ConstByteView bytes, uint32_t index) {
  const uint64_t at = uint64_t{index} * 4;
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}
void set_word(ByteView bytes, uint32_t index, uint32_t value) {
  const uint64_t at = uint64_t{index} * 4;
  for (uint32_t i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

// q_array_get_index: the queue's slot in the caller's array (the INVALID bit ignored), or kNotFound.
uint32_t index_of(ConstByteView ids, uint32_t count, uint32_t queue_id) {
  for (uint32_t i = 0; i < count; ++i) {
    if ((word_at(ids, i) & ~k::kKfdDbgQueueInvalidMask) == queue_id) return i;
  }
  return kNotFound;
}

// A user read that fails reads as zero (get_user's result), a write that fails is dropped.
uint64_t read_user64(IKfdUserMemory& memory, uint64_t address) {
  uint8_t bytes[8] = {};
  if (!memory.copy_from_user(address, ByteView(bytes))) return 0;
  uint64_t value = 0;
  for (uint32_t i = 0; i < 8; ++i) value |= uint64_t{bytes[i]} << (8 * i);
  return value;
}
uint32_t read_user32(IKfdUserMemory& memory, uint64_t address) {
  uint8_t bytes[4] = {};
  if (!memory.copy_from_user(address, ByteView(bytes))) return 0;
  return word_at(ConstByteView(bytes), 0);
}
void write_user64(IKfdUserMemory& memory, uint64_t address, uint64_t value) {
  uint8_t bytes[8];
  for (uint32_t i = 0; i < 8; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
  (void)memory.copy_to_user(address, ConstByteView(bytes));
}

// copy_to_user of `bytes` (nothing to copy always succeeds, whatever the address).
[[nodiscard]] bool copy_out(IKfdUserMemory& memory, uint64_t address, ConstByteView bytes) {
  return bytes.empty() || memory.copy_to_user(address, bytes);
}

void encode_runtime_info(const KfdRuntimeInfo& info, ByteView out) {
  namespace f = k::kfd_runtime_info;
  store(out, f::r_debug, info.r_debug);
  store(out, f::runtime_state, info.runtime_state);
  store(out, f::ttmp_setup, info.ttmp_setup ? 1 : 0);
}

uint32_t min32(uint32_t a, uint32_t b) { return a < b ? a : b; }

}  // namespace

bool kfd_ec_is_queue(uint32_t code) { return code - 1u < ec::kEcMax - 1u && (kfd_ec_mask(code) & k::kKfdEcMaskQueue) != 0; }
bool kfd_ec_is_device(uint32_t code) { return code - 1u < ec::kEcMax - 1u && (kfd_ec_mask(code) & k::kKfdEcMaskDevice) != 0; }
bool kfd_ec_is_process(uint32_t code) { return code - 1u < ec::kEcMax - 1u && (kfd_ec_mask(code) & k::kKfdEcMaskProcess) != 0; }

bool kfd_dbg_per_vmid_supported(IpVersion gc) {
  const uint32_t v = gc.base();
  return v == ip_version(9, 4, 2) || v == ip_version(9, 4, 3) || v == ip_version(9, 4, 4) || v == ip_version(9, 5, 0) ||
         v >= ip_version(11, 0, 0);
}

bool kfd_dbg_rlc_restore_supported(IpVersion gc) {
  const uint32_t v = gc.base();
  return !(v == ip_version(10, 1, 10) || v == ip_version(10, 1, 1));
}

bool kfd_dbg_cwsr_workaround(IpVersion gc) {
  const uint32_t v = gc.base();
  return v >= ip_version(11, 0, 0) && v <= ip_version(11, 0, 3);
}

bool kfd_dbg_gws_supported(IpVersion gc, uint32_t mec2_fw_version) {
  const uint32_t v = gc.base();
  const bool old_firmware = (v == ip_version(9, 0, 1) && mec2_fw_version < 0x81B6) ||
                            (v >= ip_version(9, 1, 0) && v <= ip_version(9, 2, 2) && mec2_fw_version < 0x1B6) ||
                            (v == ip_version(9, 4, 0) && mec2_fw_version < 0x1B6) ||
                            (v == ip_version(9, 4, 1) && mec2_fw_version < 0x30);
  return !old_firmware && !kfd_dbg_cwsr_workaround(gc);
}

// --- watch points of a GPU ----------------------------------------------------------------------------------------------------------

Optional<uint32_t> AmdCoreKfdDebugDevice::allocate(uint32_t& owned) {
  kernel::ScopedMutex hold(lock_);
  for (uint32_t id = 0; id < kKfdMaxWatchPoints; ++id) {
    const uint32_t bit = 1u << id;
    if ((allocated_ & bit) != 0) continue;
    allocated_ |= bit;
    owned |= bit;
    return id;
  }
  return {};
}

void AmdCoreKfdDebugDevice::release(uint32_t id, uint32_t& owned) {
  if (id >= kKfdMaxWatchPoints) [[unlikely]] return;
  kernel::ScopedMutex hold(lock_);
  const uint32_t bit = 1u << id;
  if ((owned & bit) == 0) return;
  owned &= ~bit;
  allocated_ &= ~bit;
}

bool AmdCoreKfdDebugDevice::owns(uint32_t id, uint32_t owned) {
  if (id >= kKfdMaxWatchPoints) [[unlikely]] return false;
  kernel::ScopedMutex hold(lock_);
  return (owned & (1u << id)) != 0;
}

uint32_t AmdCoreKfdDebugDevice::allocated() {
  kernel::ScopedMutex hold(lock_);
  return allocated_;
}

// --- the process's debug state ------------------------------------------------------------------------------------------------------

AmdCoreKfdDebug::AmdCoreKfdDebug(allocators::IAllocator& allocator, IKfdDebugPlatform& platform,
                                 ArrayView<const KfdDebugGpuInfo> gpus, uint64_t process_id)
    : allocator_(allocator), platform_(platform), process_id_(process_id), queues_(allocator) {
  for (const KfdDebugGpuInfo& info : gpus) {
    if (gpu_count_ == kKfdMaxProcessGpus) break;
    if (info.device == nullptr) [[unlikely]] continue;
    gpus_[gpu_count_].info = info;
    ++gpu_count_;
  }
}

AmdCoreKfdDebug::Gpu* AmdCoreKfdDebug::gpu(uint32_t gpu_id) {
  if (gpu_id == 0) return nullptr;
  for (Gpu& g : ArrayView<Gpu>(gpus_, gpu_count_)) {
    if (g.info.gpu_id == gpu_id) return &g;
  }
  return nullptr;
}

const AmdCoreKfdDebug::Gpu* AmdCoreKfdDebug::gpu(uint32_t gpu_id) const {
  if (gpu_id == 0) return nullptr;
  for (const Gpu& g : ArrayView<const Gpu>(gpus_, gpu_count_)) {
    if (g.info.gpu_id == gpu_id) return &g;
  }
  return nullptr;
}

AmdCoreKfdDebug::Queue* AmdCoreKfdDebug::queue(uint32_t queue_id) {
  for (Queue& q : queues_) {
    if (q.queue_id == queue_id) return &q;
  }
  return nullptr;
}

const AmdCoreKfdDebug::Queue* AmdCoreKfdDebug::queue(uint32_t queue_id) const {
  for (const Queue& q : queues_) {
    if (q.queue_id == queue_id) return &q;
  }
  return nullptr;
}

bool AmdCoreKfdDebug::debug_trap_enabled() const {
  kernel::ScopedMutex hold(event_lock_);
  return enabled_;
}

KfdRuntimeInfo AmdCoreKfdDebug::runtime_info() const {
  kernel::ScopedMutex hold(lock_);
  return runtime_;
}

uint64_t AmdCoreKfdDebug::debugger() const {
  kernel::ScopedMutex hold(lock_);
  return debugger_;
}

uint64_t AmdCoreKfdDebug::exception_enable_mask() const {
  kernel::ScopedMutex hold(event_lock_);
  return enable_mask_;
}

uint64_t AmdCoreKfdDebug::process_exception_status() const {
  kernel::ScopedMutex hold(event_lock_);
  return exception_status_;
}

Optional<uint64_t> AmdCoreKfdDebug::gpu_exception_status(uint32_t gpu_id) const {
  kernel::ScopedMutex hold(event_lock_);
  const Gpu* g = gpu(gpu_id);
  if (g == nullptr) return {};
  return g->exception_status;
}

Optional<uint64_t> AmdCoreKfdDebug::queue_exception_status(uint32_t queue_id) const {
  kernel::ScopedMutex hold(event_lock_);
  const Queue* q = queue(queue_id);
  if (q == nullptr) return {};
  return q->exception_status;
}

uint32_t AmdCoreKfdDebug::debug_flags() const {
  kernel::ScopedMutex hold(lock_);
  return flags_;
}

Optional<uint32_t> AmdCoreKfdDebug::watch_points_owned(uint32_t gpu_id) const {
  kernel::ScopedMutex hold(lock_);
  const Gpu* g = gpu(gpu_id);
  if (g == nullptr) return {};
  return g->watch_owned;
}

bool AmdCoreKfdDebug::queue_suspended(uint32_t queue_id) const {
  kernel::ScopedMutex hold(event_lock_);
  const Queue* q = queue(queue_id);
  return q != nullptr && q->suspended;
}

// --- queues and events --------------------------------------------------------------------------------------------------------------

bool AmdCoreKfdDebug::queue_created(uint32_t gpu_id, uint32_t queue_id, uint32_t doorbell_id, bool compute) {
  {
    kernel::ScopedMutex hold(event_lock_);
    Queue q;
    q.gpu_id = gpu_id;
    q.queue_id = queue_id;
    q.doorbell_id = doorbell_id;
    q.compute = compute;
    if (!queues_.push_back(q)) [[unlikely]] return false;
  }
  (void)raise(kMaskQueueNew, gpu_id, queue_id, false);
  return true;
}

void AmdCoreKfdDebug::queue_destroyed(uint32_t gpu_id, uint32_t queue_id) {
  {
    kernel::ScopedMutex hold(event_lock_);
    for (uint64_t i = 0; i < queues_.count(); ++i) {
      if (queues_[i].queue_id == queue_id) {
        (void)queues_.remove_at(i);
        break;
      }
    }
  }
  (void)raise(kMaskQueueDelete, gpu_id, kNotFound, false);
}

bool AmdCoreKfdDebug::raise(uint64_t event_mask, uint32_t gpu_id, uint32_t source_id, bool deferred, ConstByteView exception_data) {
  kernel::ScopedMutex hold(event_lock_);
  if (!enabled_) return false;
  if ((event_mask & k::kKfdEcMaskDevice) != 0) {
    Gpu* g = gpu(gpu_id);
    if (g != nullptr) {
      g->exception_status |= event_mask & k::kKfdEcMaskDevice;
      // The first VM fault's data is kept until the debugger reads it with clear; later faults' data is dropped.
      if ((event_mask & kMaskMemoryViolation) != 0 && !g->fault_data_saved && exception_data.size() <= kKfdMaxExceptionDataBytes) {
        (void)ByteView(g->fault_data).first(exception_data.size()).copy_from(exception_data);
        g->fault_data_size = static_cast<uint32_t>(exception_data.size());
        g->fault_data_saved = true;
      }
    }
  } else if ((event_mask & k::kKfdEcMaskProcess) != 0) {
    exception_status_ |= event_mask & k::kKfdEcMaskProcess;
  } else {
    const bool by_queue_id = (event_mask & kMaskQueueNew) != 0;
    for (uint64_t i = queues_.count(); i-- > 0;) {
      Queue& q = queues_[i];
      const uint32_t target = by_queue_id ? q.queue_id : q.doorbell_id;
      if (q.gpu_id != gpu_id || target != source_id) continue;
      q.exception_status |= event_mask;
      break;
    }
  }
  if ((enable_mask_ & event_mask) == 0) return false;
  platform_.notify(file_, deferred);
  return true;
}

bool AmdCoreKfdDebug::raise_from_interrupt(uint32_t gpu_id, uint32_t doorbell_id, uint64_t trap_mask, ConstByteView exception_data) {
  if (gpu(gpu_id) == nullptr) [[unlikely]] return false;   // (the GPU list never changes after construction)
  if (raise(trap_mask, gpu_id, doorbell_id, true, exception_data)) return true;
  if ((trap_mask & k::kKfdEcMaskQueue) != 0) {
    kernel::ScopedMutex hold(lock_);
    if (runtime_.runtime_state == rs::kDebugRuntimeStateEnabled) {
      uint32_t queue_id = kNotFound;
      {
        kernel::ScopedMutex events(event_lock_);
        for (uint64_t i = queues_.count(); i-- > 0;) {
          if (queues_[i].gpu_id == gpu_id && queues_[i].doorbell_id == doorbell_id) {
            queue_id = queues_[i].queue_id;
            break;
          }
        }
      }
      if (queue_id == kNotFound) return false;
      send_queue_exception(queue_id, trap_mask);
      return true;
    }
  }
  if ((trap_mask & kMaskMemoryViolation) != 0) {
    platform_.evict_and_signal_vm_fault(gpu_id, exception_data);
    return true;
  }
  return false;
}

// kfd_send_exception_to_runtime: the reason ORed into the 64-bit word the queue's context save area header points at
// (err_payload_addr), then the event the header names (err_event_id) set. A failed read reads 0 and a failed write is dropped.
void AmdCoreKfdDebug::send_queue_exception(uint32_t queue_id, uint64_t reason) {
  {
    kernel::ScopedMutex hold(event_lock_);
    if (queue(queue_id) == nullptr) return;
  }
  KfdDebugQueueProperties props;
  if (!platform_.queue_properties(queue_id, &props)) [[unlikely]] return;
  IKfdUserMemory& memory = platform_.memory();
  const uint64_t header = props.ctx_save_restore_address;
  if (header > UINT64_MAX - (kCsaErrEvent + 4)) [[unlikely]] return;
  const uint64_t payload = read_user64(memory, header + kCsaErrPayload);
  const uint64_t current = read_user64(memory, payload);
  write_user64(memory, payload, current | reason);
  platform_.set_event(read_user32(memory, header + kCsaErrEvent));
}

int AmdCoreKfdDebug::send_exception_to_runtime(uint32_t gpu_id, uint32_t queue_id, uint64_t reason) {
  if ((reason & kMaskMemoryViolation) != 0) {
    uint8_t data[kKfdMaxExceptionDataBytes] = {};
    uint32_t size = 0;
    {
      kernel::ScopedMutex hold(event_lock_);
      const Gpu* g = gpu(gpu_id);
      if (g == nullptr) [[unlikely]] return kEnodev;
      if (g->fault_data_saved) {
        size = g->fault_data_size;
        (void)ByteView(data).first(size).copy_from(ConstByteView(g->fault_data).first(size));
      }
    }
    platform_.evict_and_signal_vm_fault(gpu_id, ConstByteView(data).first(size));
    reason &= ~kMaskMemoryViolation;
  }
  if ((reason & kMaskRuntime) != 0) {
    runtime_sema_.release();   // the runtime waiting in RUNTIME_ENABLE goes on
    reason &= ~kMaskRuntime;
  }
  if (reason != 0) send_queue_exception(queue_id, reason);
  return 0;
}

void AmdCoreKfdDebug::set_exceptions_enabled(uint64_t mask) {
  kernel::ScopedMutex hold(event_lock_);
  uint64_t found = exception_status_;
  for (const Queue& q : queues_) found |= q.exception_status;
  for (const Gpu& g : ArrayView<const Gpu>(gpus_, gpu_count_)) found |= g.exception_status;
  if ((mask & found) != 0) platform_.notify(file_, false);
  enable_mask_ = mask;
}

// --- activation ---------------------------------------------------------------------------------------------------------------------

int AmdCoreKfdDebug::set_mes_debug_mode(Gpu& g, bool sq_trap_enable) {
  if (!kfd_dbg_per_vmid_supported(g.info.gc)) return 0;
  KfdShaderDebugger state;
  state.spi_debug_control = g.spi_override | g.spi_launch_mode;
  for (uint32_t i = 0; i < kKfdMaxWatchPoints; ++i) state.watch_points[i] = g.watch_points[i];
  state.flags = flags_;
  state.sq_trap_enable = sq_trap_enable;
  state.first_xcc = g.info.xcc_mask != 0 ? static_cast<uint32_t>(__builtin_ctz(g.info.xcc_mask)) : 0;
  return platform_.set_shader_debugger(g.info.gpu_id, state);
}

int AmdCoreKfdDebug::refresh(Gpu& g, bool sq_trap_enable) {
  return g.info.mes ? set_mes_debug_mode(g, sq_trap_enable) : platform_.refresh_runlist(g.info.gpu_id);
}

// kfd_dbg_set_workaround: the CWSR workaround in every queue's MQD on GC 11.0.0 to 11.0.3. Enabling is all or nothing: a failure
// takes it off every queue again and leaves the runtime state BUSY (a user CU mask) or ERROR.
int AmdCoreKfdDebug::set_workaround(bool enable) {
  kernel::ScopedMutex hold(event_lock_);
  int failure = 0;
  for (uint64_t i = queues_.count(); i-- > 0;) {
    const Queue& q = queues_[i];
    const Gpu* g = gpu(q.gpu_id);
    if (g == nullptr || !kfd_dbg_cwsr_workaround(g->info.gc)) continue;
    const int r = platform_.set_queue_workaround(q.gpu_id, q.queue_id, enable);
    if (enable && r < 0) [[unlikely]] {
      failure = r;
      break;
    }
  }
  if (failure == 0) return 0;
  for (uint64_t i = queues_.count(); i-- > 0;) {
    const Queue& q = queues_[i];
    const Gpu* g = gpu(q.gpu_id);
    if (g == nullptr || !kfd_dbg_cwsr_workaround(g->info.gc)) continue;
    (void)platform_.set_queue_workaround(q.gpu_id, q.queue_id, false);
  }
  runtime_.runtime_state = failure == kEbusy ? rs::kDebugRuntimeStateEnabledBusy : rs::kDebugRuntimeStateEnabledError;
  return failure;
}

// kfd_dbg_trap_activate: the debug trap on every GPU (a debug VMID where debugging is not per VMID, the trap enabled in the SPI,
// the TMA's debug flag, the run list or MES refreshed). A failure undoes the GPUs before the failing one and leaves the runtime
// state BUSY or ERROR; the callers go on whatever the result, as the reference does.
void AmdCoreKfdDebug::activate() {
  if (set_workaround(true) < 0) [[unlikely]] return;
  for (uint32_t i = 0; i < gpu_count_; ++i) {
    Gpu& g = gpus_[i];
    const uint32_t id = g.info.gpu_id, vmid = g.info.last_vmid_kfd;
    if (!kfd_dbg_per_vmid_supported(g.info.gc)) {
      const int r = platform_.reserve_debug_vmid(id);
      if (r < 0) [[unlikely]] {
        runtime_.runtime_state = r == kEbusy ? rs::kDebugRuntimeStateEnabledBusy : rs::kDebugRuntimeStateEnabledError;
        deactivate(true, i);
        return;
      }
    }
    const bool rlc_restore = kfd_dbg_rlc_restore_supported(g.info.gc);
    // GFXOFF stays off for the whole session on parts whose RLC cannot restore the debug registers.
    platform_.gfx_off(id, false);
    if (!(rlc_restore || runtime_.ttmp_setup)) (void)platform_.enable_debug_trap(id, true, vmid);
    g.spi_override = platform_.enable_debug_trap(id, false, vmid);
    if (rlc_restore) platform_.gfx_off(id, true);
    platform_.set_trap_debug_flag(id, true);
    if (refresh(g, true) < 0) [[unlikely]] {
      runtime_.runtime_state = rs::kDebugRuntimeStateEnabledError;
      deactivate(true, i);
      return;
    }
  }
}

// kfd_dbg_trap_deactivate: for a session ending (not `unwind`) every queue resumed, the watch points cleared, the launch mode
// and flags reset; then the trap disabled on the GPUs (the first `unwind_count` of them when undoing a failed activation).
void AmdCoreKfdDebug::deactivate(bool unwind, uint32_t unwind_count) {
  if (!unwind) {
    (void)resume_queues(nullptr, 0, 0);
    for (Gpu& g : ArrayView<Gpu>(gpus_, gpu_count_)) {
      for (uint32_t id = 0; id < kKfdMaxWatchPoints; ++id) (void)clear_address_watch(g, id);
    }
    (void)set_wave_launch_mode(k::kfd_dbg_trap_wave_launch_mode::kKfdDbgTrapWaveLaunchModeNormal);
    uint32_t flags = 0;
    (void)set_flags(&flags);
  }
  for (uint32_t i = 0; i < gpu_count_; ++i) {
    if (unwind && i == unwind_count) break;
    Gpu& g = gpus_[i];
    const uint32_t id = g.info.gpu_id;
    platform_.set_trap_debug_flag(id, false);
    if (kfd_dbg_rlc_restore_supported(g.info.gc)) platform_.gfx_off(id, false);
    g.spi_override = platform_.disable_debug_trap(id, runtime_.ttmp_setup, g.info.last_vmid_kfd);
    platform_.gfx_off(id, true);
    if (!kfd_dbg_per_vmid_supported(g.info.gc)) (void)platform_.release_debug_vmid(id);
    (void)refresh(g, !kfd_dbg_cwsr_workaround(g.info.gc));
  }
  (void)set_workaround(false);
}

// kfd_dbg_clean_exception_status: the GPUs' interrupts drained, every pending status and the saved VM fault data dropped.
void AmdCoreKfdDebug::clean_exception_status() {
  for (const Gpu& g : ArrayView<const Gpu>(gpus_, gpu_count_)) platform_.drain_interrupts(g.info.gpu_id);
  kernel::ScopedMutex hold(event_lock_);
  for (Gpu& g : ArrayView<Gpu>(gpus_, gpu_count_)) {
    g.exception_status = 0;
    g.fault_data_saved = false;
    g.fault_data_size = 0;
  }
  for (Queue& q : queues_) q.exception_status = 0;
  exception_status_ = 0;
}

// --- RUNTIME_ENABLE -----------------------------------------------------------------------------------------------------------------

int AmdCoreKfdDebug::wait_for_debugger() {
  lock_.unlock();
  const int r = platform_.wait_interruptible(runtime_sema_);
  lock_.lock();
  return r;
}

int AmdCoreKfdDebug::runtime_enable(uint64_t r_debug, bool ttmp_setup) {
  if (!runtime_retry_) {
    if (runtime_.runtime_state != rs::kDebugRuntimeStateDisabled) [[unlikely]] return kEbusy;
    for (Gpu& g : ArrayView<Gpu>(gpus_, gpu_count_)) {
      {
        kernel::ScopedMutex hold(event_lock_);
        for (const Queue& q : queues_) {
          if (q.gpu_id == g.info.gpu_id) [[unlikely]] return kEexist;
        }
      }
      // The first SET_SHADER_DEBUGGER clears what the MES kept of an earlier process context.
      if (g.info.mes) {
        const int r = set_mes_debug_mode(g, !kfd_dbg_cwsr_workaround(g.info.gc));
        if (r < 0) [[unlikely]] return r;
      }
    }
    runtime_.runtime_state = rs::kDebugRuntimeStateEnabled;
    runtime_.r_debug = r_debug;
    runtime_.ttmp_setup = ttmp_setup;
    if (ttmp_setup) {
      for (Gpu& g : ArrayView<Gpu>(gpus_, gpu_count_)) {
        if (!kfd_dbg_rlc_restore_supported(g.info.gc)) {
          platform_.gfx_off(g.info.gpu_id, false);
          (void)platform_.enable_debug_trap(g.info.gpu_id, true, g.info.last_vmid_kfd);
        } else if (kfd_dbg_per_vmid_supported(g.info.gc)) {
          g.spi_override = platform_.enable_debug_trap(g.info.gpu_id, false, 0);
        }
      }
    }
  }
  bool enabled;
  {
    kernel::ScopedMutex hold(event_lock_);
    enabled = enabled_;
  }
  if (!enabled) {
    runtime_retry_ = false;
    return 0;
  }
  if (!runtime_retry_) {
    activate();
    (void)raise(kMaskRuntime, 0, 0, false);
  }
  const int r = wait_for_debugger();
  runtime_retry_ = r != 0;
  return r;
}

int AmdCoreKfdDebug::runtime_disable() {
  const bool was_enabled = runtime_.runtime_state == rs::kDebugRuntimeStateEnabled;
  runtime_.runtime_state = rs::kDebugRuntimeStateDisabled;
  runtime_.r_debug = 0;
  bool enabled;
  {
    kernel::ScopedMutex hold(event_lock_);
    enabled = enabled_;
  }
  if (enabled) {
    if (was_enabled) deactivate(false, 0);
    if (!runtime_retry_) (void)raise(kMaskRuntime, 0, 0, false);
    const int r = wait_for_debugger();
    runtime_retry_ = r != 0;
    if (r != 0) [[unlikely]] return r;
  }
  if (was_enabled && runtime_.ttmp_setup) {
    for (const Gpu& g : ArrayView<const Gpu>(gpus_, gpu_count_)) {
      if (!kfd_dbg_rlc_restore_supported(g.info.gc)) platform_.gfx_off(g.info.gpu_id, true);
    }
  }
  runtime_.ttmp_setup = false;
  int result = 0;
  for (Gpu& g : ArrayView<Gpu>(gpus_, gpu_count_)) {
    if (!kfd_dbg_per_vmid_supported(g.info.gc)) continue;
    g.spi_override = platform_.disable_debug_trap(g.info.gpu_id, false, g.info.last_vmid_kfd);
    const int r = refresh(g, !kfd_dbg_cwsr_workaround(g.info.gc));
    if (r < 0) [[unlikely]] result = r;
  }
  return result;
}

int AmdCoreKfdDebug::ioctl_runtime_enable(ByteView args) {
  namespace f = k::kfd_ioctl_runtime_enable_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint32_t mode = field32(args, f::mode_mask);
  kernel::ScopedMutex hold(lock_);
  if ((mode & k::kKfdRuntimeEnableModeEnableMask) != 0) {
    return runtime_enable(field(args, f::r_debug), (mode & k::kKfdRuntimeEnableModeTtmpSaveMask) != 0);
  }
  return runtime_disable();
}

// --- DBG_TRAP: session --------------------------------------------------------------------------------------------------------------

int AmdCoreKfdDebug::trap_enable_checks() {
  {
    kernel::ScopedMutex hold(event_lock_);
    if (enabled_) [[unlikely]] return kEalready;
  }
  for (const Gpu& g : ArrayView<const Gpu>(gpus_, gpu_count_)) {
    if (g.info.gc.major < 9) [[unlikely]] return kEnodev;   // KFD_IS_SOC15
    if (platform_.gws_held(g.info.gpu_id) != 0 &&
        (!kfd_dbg_gws_supported(g.info.gc, g.info.mec2_fw_version) || kfd_dbg_cwsr_workaround(g.info.gc))) [[unlikely]] {
      return kEbusy;
    }
  }
  return 0;
}

int AmdCoreKfdDebug::trap_enable(IKfdUserMemory& caller, uint64_t file, uint64_t rinfo, uint32_t* rinfo_size) {
  const uint32_t copy_size = min32(*rinfo_size, kKfdRuntimeInfoBytes);
  {
    kernel::ScopedMutex hold(event_lock_);
    file_ = file;
  }
  // Activation waits for the runtime when it is not enabled yet (RUNTIME_ENABLE activates then).
  if (runtime_.runtime_state == rs::kDebugRuntimeStateEnabled) activate();
  platform_.session_started(debugger_);
  {
    kernel::ScopedMutex hold(event_lock_);
    enabled_ = true;
  }
  platform_.set_debug_trap_enabled(true);
  uint8_t info[kKfdRuntimeInfoBytes] = {};
  encode_runtime_info(runtime_, ByteView(info));
  int r = 0;
  if (!copy_out(caller, rinfo, ConstByteView(info).first(copy_size))) [[unlikely]] {
    deactivate(false, 0);
    platform_.put_file(file);
    {
      kernel::ScopedMutex hold(event_lock_);
      file_ = 0;
      enabled_ = false;
    }
    platform_.set_debug_trap_enabled(false);
    platform_.session_ended(debugger_);
    r = kEfault;
  }
  *rinfo_size = kKfdRuntimeInfoBytes;
  return r;
}

int AmdCoreKfdDebug::trap_disable() {
  uint64_t file;
  {
    kernel::ScopedMutex hold(event_lock_);
    if (!enabled_) return 0;
    file = file_;
  }
  // Deactivation waits for the runtime when it is not enabled; a busy or failed activation is reset to ENABLED for a re-attach.
  if (runtime_.runtime_state == rs::kDebugRuntimeStateEnabled) {
    deactivate(false, 0);
  } else if (runtime_.runtime_state != rs::kDebugRuntimeStateDisabled) {
    runtime_.runtime_state = rs::kDebugRuntimeStateEnabled;
  }
  platform_.put_file(file);
  {
    kernel::ScopedMutex hold(event_lock_);
    file_ = 0;
    enabled_ = false;
  }
  platform_.session_ended(debugger_);
  debugger_ = 0;
  platform_.set_debug_trap_enabled(false);
  clean_exception_status();
  return 0;
}

// --- DBG_TRAP: wave launch, flags, watch points --------------------------------------------------------------------------------------

int AmdCoreKfdDebug::set_wave_launch_override(uint32_t mode, uint32_t mask_bits, uint32_t request, uint32_t* previous,
                                              uint32_t* supported) {
  *supported = 0xFFFFFFFF;
  for (const Gpu& g : ArrayView<const Gpu>(gpus_, gpu_count_)) {
    const int r = platform_.validate_trap_override(g.info.gpu_id, mode, supported);
    if (r < 0) [[unlikely]] return r;
  }
  if ((request & ~*supported) != 0) [[unlikely]] return kEacces;
  for (Gpu& g : ArrayView<Gpu>(gpus_, gpu_count_)) {
    platform_.gfx_off(g.info.gpu_id, false);
    g.spi_override = platform_.set_trap_override(g.info.gpu_id, g.info.last_vmid_kfd, mode, mask_bits, request, previous,
                                                 g.spi_override);
    platform_.gfx_off(g.info.gpu_id, true);
    const int r = refresh(g, true);
    if (r < 0) [[unlikely]] return r;
  }
  return 0;
}

// The mode is taken as the reference's uint8_t parameter: only the low 8 bits count.
int AmdCoreKfdDebug::set_wave_launch_mode(uint32_t mode) {
  namespace m = k::kfd_dbg_trap_wave_launch_mode;
  const uint32_t launch = mode & 0xFF;
  if (launch != m::kKfdDbgTrapWaveLaunchModeNormal && launch != m::kKfdDbgTrapWaveLaunchModeHalt &&
      launch != m::kKfdDbgTrapWaveLaunchModeDebug) [[unlikely]] {
    return kEinval;
  }
  for (Gpu& g : ArrayView<Gpu>(gpus_, gpu_count_)) {
    platform_.gfx_off(g.info.gpu_id, false);
    g.spi_launch_mode = platform_.set_wave_launch_mode(g.info.gpu_id, launch, g.info.last_vmid_kfd);
    platform_.gfx_off(g.info.gpu_id, true);
    const int r = refresh(g, true);
    if (r < 0) [[unlikely]] return r;
  }
  return 0;
}

// kfd_dbg_trap_set_flags: refused with EACCES (and the old flags returned) when a GPU lacks the capability; then the new flags on
// every per-VMID GPU, put back on the GPUs already done (the reference walks the first `done` GPUs of the list) when one fails.
int AmdCoreKfdDebug::set_flags(uint32_t* flags) {
  namespace fl = k::kfd_dbg_trap_flags;
  const uint32_t previous = flags_;
  for (const Gpu& g : ArrayView<const Gpu>(gpus_, gpu_count_)) {
    const bool refused = ((g.info.capability & k::kHsaCapTrapDebugPreciseMemoryOperationsSupported) == 0 &&
                          (*flags & fl::kKfdDbgTrapFlagSingleMemOp) != 0) ||
                         ((g.info.capability & k::kHsaCapTrapDebugPreciseAluOperationsSupported) == 0 &&
                          (*flags & fl::kKfdDbgTrapFlagSingleAluOp) != 0) ||
                         ((g.info.capability2 & k::kHsaCap2TrapDebugLdsOutOfAddrRangeSupported) == 0 &&
                          (*flags & fl::kKfdDbgTrapFlagLdsOutOfAddrRange) != 0);
    if (refused) [[unlikely]] {
      *flags = previous;
      return kEacces;
    }
  }
  flags_ = *flags;
  *flags = previous;
  int r = 0;
  uint32_t done = 0;
  for (Gpu& g : ArrayView<Gpu>(gpus_, gpu_count_)) {
    if (!kfd_dbg_per_vmid_supported(g.info.gc)) continue;
    r = refresh(g, true);
    if (r < 0) [[unlikely]] break;
    ++done;
  }
  if (r < 0) [[unlikely]] {
    flags_ = previous;
    for (uint32_t i = 0; i < done; ++i) {
      if (!kfd_dbg_per_vmid_supported(gpus_[i].info.gc)) continue;
      (void)refresh(gpus_[i], true);
    }
  }
  return r;
}

// kfd_dbg_trap_set_dev_address_watch: the lowest free watch point of the GPU (ENOMEM, id 0xFFFFFFFF), the queues unmapped around
// the register writes on every XCC (HWS), the run list or MES updated. A failed update frees the watch point but is not reported.
int AmdCoreKfdDebug::set_address_watch(Gpu& g, uint64_t address, uint32_t mask, uint32_t mode, uint32_t* id) {
  *id = kInvalidWatchId;
  const Optional<uint32_t> slot = g.info.device->allocate(g.watch_owned);
  if (!slot.has_value()) [[unlikely]] return kEnomem;
  *id = *slot;
  const uint32_t gpu_id = g.info.gpu_id;
  if (!g.info.mes) {
    const int r = platform_.lock_and_unmap(gpu_id);
    if (r < 0) [[unlikely]] {
      g.info.device->release(*id, g.watch_owned);
      return r;
    }
  }
  platform_.gfx_off(gpu_id, false);
  for (uint32_t xccs = g.info.xcc_mask; xccs != 0; xccs &= xccs - 1) {
    const uint32_t xcc = static_cast<uint32_t>(__builtin_ctz(xccs));
    g.watch_points[*id] = platform_.set_address_watch(gpu_id, address, mask, *id, mode, g.info.last_vmid_kfd, xcc);
  }
  platform_.gfx_off(gpu_id, true);
  const int r = g.info.mes ? set_mes_debug_mode(g, true) : platform_.map_and_unlock(gpu_id);
  if (r < 0) [[unlikely]] g.info.device->release(*id, g.watch_owned);
  return 0;
}

int AmdCoreKfdDebug::clear_address_watch(Gpu& g, uint32_t id) {
  if (id >= kKfdMaxWatchPoints) [[unlikely]] return kEinval;
  if (!g.info.device->owns(id, g.watch_owned)) [[unlikely]] return kEinval;
  const uint32_t gpu_id = g.info.gpu_id;
  if (!g.info.mes) {
    const int r = platform_.lock_and_unmap(gpu_id);
    if (r < 0) [[unlikely]] return r;
  }
  platform_.gfx_off(gpu_id, false);
  g.watch_points[id] = platform_.clear_address_watch(gpu_id, id);
  platform_.gfx_off(gpu_id, true);
  const int r = g.info.mes ? set_mes_debug_mode(g, true) : platform_.map_and_unlock(gpu_id);
  g.info.device->release(id, g.watch_owned);
  return r;
}

// --- DBG_TRAP: queues ---------------------------------------------------------------------------------------------------------------

int AmdCoreKfdDebug::queue_ids(IKfdUserMemory& caller, uint64_t address, uint32_t count, ByteBuffer& out, bool* present) {
  out.clear();
  *present = address != 0;
  if (address == 0) return count != 0 ? kEinval : 0;
  if (count > kKfdMaxDebugQueueIds) [[unlikely]] return kEinval;
  if (!out.append_unwritten(uint64_t{count} * 4)) [[unlikely]] return kEnomem;
  if (count != 0 && !caller.copy_from_user(address, out.writable_view())) [[unlikely]] return kEfault;
  return 0;
}

int AmdCoreKfdDebug::suspend_queues(IKfdUserMemory& caller, uint32_t count, uint32_t grace_period, uint64_t clear_mask,
                                    uint64_t address) {
  ByteBuffer ids(allocator_);
  bool present = false;
  const int fetched = queue_ids(caller, address, count, ids, &present);
  if (fetched < 0) [[unlikely]] return fetched;
  ByteView words = ids.writable_view();
  for (uint32_t i = 0; i < count; ++i) set_word(words, i, word_at(words, i) | k::kKfdDbgQueueInvalidMask);

  int total = 0;
  for (const Gpu& g : ArrayView<const Gpu>(gpus_, gpu_count_)) {
    const uint32_t gpu_id = g.info.gpu_id;
    const bool mes = g.info.mes;
    int suspended = 0;
    {
      kernel::ScopedMutex hold(event_lock_);
      for (uint64_t i = queues_.count(); i-- > 0;) {
        Queue& q = queues_[i];
        if (q.gpu_id != gpu_id) continue;
        const uint32_t slot = index_of(words, count, q.queue_id);
        if (slot == kNotFound) continue;
        // suspend_single_queue: already suspended is a success; a new queue (EC_QUEUE_NEW pending) or one being destroyed is busy
        // and left out; a queue the MES failed to remove counts as suspended all the same.
        int err = 0;
        if (!q.suspended) {
          if ((q.exception_status & kMaskQueueNew) != 0) {
            err = kEbusy;
          } else {
            err = platform_.suspend_queue(gpu_id, q.queue_id);
            if (err != kEbusy) q.suspended = true;
          }
        }
        if (err == 0) {
          set_word(words, slot, word_at(words, slot) & ~k::kKfdDbgQueueInvalidMask);
          if (clear_mask != 0 && mes) q.exception_status &= ~clear_mask;
          ++suspended;
        } else if (err != kEbusy) [[unlikely]] {
          set_word(words, slot, word_at(words, slot) | k::kKfdDbgQueueErrorMask);
          break;
        }
      }
    }
    if (suspended == 0 || mes) {
      if (suspended != 0) {
        total += suspended;
        platform_.fence_after_mes_suspend(gpu_id);
      }
      continue;
    }
    {
      kernel::ScopedMutex hold(event_lock_);
      const int r = platform_.execute_queues(gpu_id, grace_period);
      if (r >= 0) total += suspended;
      for (uint64_t i = queues_.count(); i-- > 0;) {
        Queue& q = queues_[i];
        if (q.gpu_id != gpu_id) continue;
        const uint32_t slot = index_of(words, count, q.queue_id);
        if (slot == kNotFound) continue;
        if (r < 0) {
          set_word(words, slot, word_at(words, slot) | k::kKfdDbgQueueErrorMask);
        } else if (clear_mask != 0) {
          q.exception_status &= ~clear_mask;
        }
      }
    }
    platform_.flush_hdp(gpu_id);
  }

  // The wave state of every compute queue goes to its context save area once anything was suspended.
  if (total != 0) {
    kernel::ScopedMutex hold(event_lock_);
    for (const Gpu& g : ArrayView<const Gpu>(gpus_, gpu_count_)) {
      for (uint64_t i = queues_.count(); i-- > 0;) {
        const Queue& q = queues_[i];
        if (q.compute && q.gpu_id == g.info.gpu_id) platform_.copy_wave_state(g.info.gpu_id, q.queue_id);
      }
    }
  }
  (void)copy_out(caller, address, ids.view());   // the reference ignores a failed copy-back
  return total;
}

// resume_queues: with no array (a null pointer, or the end of a session) every suspended queue of the process.
int AmdCoreKfdDebug::resume_queues(IKfdUserMemory* caller, uint32_t count, uint64_t address) {
  ByteBuffer ids(allocator_);
  bool present = false;
  if (caller != nullptr && address != 0) {
    const int fetched = queue_ids(*caller, address, count, ids, &present);
    if (fetched < 0) [[unlikely]] return fetched;
  }
  ByteView words = ids.writable_view();
  if (present) {
    for (uint32_t i = 0; i < count; ++i) set_word(words, i, word_at(words, i) | k::kKfdDbgQueueInvalidMask);
  }

  int total = 0;
  for (const Gpu& g : ArrayView<const Gpu>(gpus_, gpu_count_)) {
    const uint32_t gpu_id = g.info.gpu_id;
    const bool mes = g.info.mes;
    kernel::ScopedMutex hold(event_lock_);
    int resumed = 0;
    for (uint64_t i = queues_.count(); i-- > 0;) {
      Queue& q = queues_[i];
      if (q.gpu_id != gpu_id) continue;
      const uint32_t slot = present ? index_of(words, count, q.queue_id) : kNotFound;
      if (present && slot == kNotFound) continue;
      int err = 0;
      if (q.suspended) {
        q.suspended = false;
        err = platform_.resume_queue(gpu_id, q.queue_id);
      }
      if (present) {
        if (err == 0) {
          set_word(words, slot, word_at(words, slot) & ~k::kKfdDbgQueueInvalidMask);
        } else {
          set_word(words, slot, word_at(words, slot) | k::kKfdDbgQueueErrorMask);
          break;
        }
      }
      if (mes) {
        platform_.wake_destroy_waiters(gpu_id);
        if (err == 0) ++total;
      } else {
        ++resumed;
      }
    }
    if (resumed == 0) continue;
    const int r = platform_.execute_queues(gpu_id, kKfdDefaultGracePeriod);
    if (r < 0) [[unlikely]] {
      if (present) {
        for (const Queue& q : queues_) {
          if (q.gpu_id != gpu_id) continue;
          const uint32_t slot = index_of(words, count, q.queue_id);
          if (slot != kNotFound) set_word(words, slot, word_at(words, slot) | k::kKfdDbgQueueErrorMask);
        }
      }
    } else {
      platform_.wake_destroy_waiters(gpu_id);
      total += resumed;
    }
  }
  if (present) (void)copy_out(*caller, address, ids.view());   // the reference ignores a failed copy-back
  return total;
}

// --- DBG_TRAP: queries and snapshots ------------------------------------------------------------------------------------------------

int AmdCoreKfdDebug::query_debug_event(uint64_t clear_mask, uint32_t* queue_id, uint32_t* gpu_id, uint64_t* status) {
  kernel::ScopedMutex hold(event_lock_);
  if (!enabled_) [[unlikely]] return kEnodata;
  *status = 0;
  *queue_id = 0;
  *gpu_id = 0;
  for (uint64_t i = queues_.count(); i-- > 0;) {
    Queue& q = queues_[i];
    if ((enable_mask_ & q.exception_status) == 0) continue;
    *status = q.exception_status;
    *queue_id = q.queue_id;
    *gpu_id = q.gpu_id;
    q.exception_status &= ~clear_mask;
    return 0;
  }
  for (Gpu& g : ArrayView<Gpu>(gpus_, gpu_count_)) {
    if ((enable_mask_ & g.exception_status) == 0) continue;
    *status = g.exception_status;
    *gpu_id = g.info.gpu_id;
    g.exception_status &= ~clear_mask;
    return 0;
  }
  if ((enable_mask_ & exception_status_) != 0) {
    *status = exception_status_;
    exception_status_ &= ~clear_mask;
    return 0;
  }
  return kEagain;
}

int AmdCoreKfdDebug::query_exception_info(IKfdUserMemory& caller, uint32_t source_id, uint32_t code, bool clear, uint64_t info,
                                          uint32_t* info_size) {
  if (info == 0) [[unlikely]] return kEinval;
  const uint64_t mask = kfd_ec_mask(code);
  kernel::ScopedMutex hold(event_lock_);
  uint64_t* status = nullptr;
  uint32_t actual = 0;
  if (kfd_ec_is_queue(code)) {
    Queue* q = queue(source_id);
    if (q == nullptr) [[unlikely]] return kEinval;
    if ((q->exception_status & mask) == 0) return kEnodata;
    status = &q->exception_status;
  } else if (kfd_ec_is_device(code)) {
    Gpu* g = gpu(source_id);
    if (g == nullptr) [[unlikely]] return kEinval;
    if ((g->exception_status & mask) == 0) return kEnodata;
    if (code == ec::kEcDeviceMemoryViolation) {
      const uint32_t size = g->fault_data_saved ? g->fault_data_size : 0;
      if (!copy_out(caller, info, ConstByteView(g->fault_data).first(min32(*info_size, size)))) [[unlikely]] return kEfault;
      actual = size;
      if (clear) {
        g->fault_data_saved = false;
        g->fault_data_size = 0;
      }
    }
    status = &g->exception_status;
  } else if (kfd_ec_is_process(code)) {
    if ((exception_status_ & mask) == 0) return kEnodata;
    if (code == ec::kEcProcessRuntime) {
      uint8_t bytes[kKfdRuntimeInfoBytes] = {};
      encode_runtime_info(runtime_, ByteView(bytes));
      if (!copy_out(caller, info, ConstByteView(bytes).first(min32(*info_size, kKfdRuntimeInfoBytes)))) [[unlikely]] {
        return kEfault;
      }
      actual = kKfdRuntimeInfoBytes;
    }
    status = &exception_status_;
  } else {
    return kEinval;
  }
  *info_size = actual;
  if (clear) *status &= ~mask;
  return 0;
}

int AmdCoreKfdDebug::queue_snapshot(IKfdUserMemory& caller, uint64_t clear_mask, uint64_t buffer, uint32_t* count,
                                    uint32_t* entry_size) {
  namespace f = k::kfd_queue_snapshot_entry;
  const uint32_t stride = *entry_size, room = *count;
  *count = 0;
  if (stride == 0) [[unlikely]] return kEinval;
  *entry_size = min32(stride, f::kSize);
  kernel::ScopedMutex hold(event_lock_);
  uint64_t at = buffer;
  for (uint64_t i = queues_.count(); i-- > 0;) {
    Queue& q = queues_[i];
    if (*count < room) {
      KfdDebugQueueProperties props;
      if (!platform_.queue_properties(q.queue_id, &props)) [[unlikely]] props = KfdDebugQueueProperties{};
      uint8_t entry[f::kSize] = {};
      ByteView e(entry);
      store(e, f::exception_status, q.exception_status);
      store(e, f::ring_base_address, props.ring_base_address);
      store(e, f::write_pointer_address, props.write_pointer_address);
      store(e, f::read_pointer_address, props.read_pointer_address);
      store(e, f::ctx_save_restore_address, props.ctx_save_restore_address);
      store(e, f::queue_id, q.queue_id);
      store(e, f::gpu_id, q.gpu_id);
      store(e, f::ring_size, props.ring_size);
      store(e, f::queue_type, props.queue_type);
      store(e, f::ctx_save_restore_area_size, props.ctx_save_restore_area_size);
      q.exception_status &= ~clear_mask;
      if (!copy_out(caller, at, ConstByteView(entry).first(*entry_size))) [[unlikely]] return kEfault;
      at += stride;   // the caller's stride; a wrapped address fails at the next copy
    }
    ++*count;
  }
  return 0;
}

int AmdCoreKfdDebug::device_snapshot(IKfdUserMemory& caller, uint64_t clear_mask, uint64_t buffer, uint32_t* count,
                                     uint32_t* entry_size) {
  namespace f = k::kfd_dbg_device_info_entry;
  if (buffer == 0) [[unlikely]] return kEinval;
  const uint32_t stride = *entry_size;
  const uint32_t n = min32(*count, gpu_count_);
  *count = gpu_count_;
  *entry_size = min32(stride, f::kSize);
  if (n == 0) return 0;
  kernel::ScopedMutex hold(event_lock_);
  uint64_t at = buffer;
  for (uint32_t i = 0; i < n; ++i) {
    Gpu& g = gpus_[i];
    KfdDebugDeviceInfo info;
    if (!platform_.device_info(g.info.gpu_id, &info)) [[unlikely]] return kEinval;
    uint8_t entry[f::kSize] = {};
    ByteView e(entry);
    store(e, f::exception_status, g.exception_status);
    store(e, f::lds_base, info.lds_base);
    store(e, f::lds_limit, info.lds_limit);
    store(e, f::scratch_base, info.scratch_base);
    store(e, f::scratch_limit, info.scratch_limit);
    store(e, f::gpuvm_base, info.gpuvm_base);
    store(e, f::gpuvm_limit, info.gpuvm_limit);
    store(e, f::gpu_id, g.info.gpu_id);
    store(e, f::location_id, info.location_id);
    store(e, f::vendor_id, info.vendor_id);
    store(e, f::device_id, info.device_id);
    store(e, f::revision_id, info.revision_id);
    store(e, f::subsystem_vendor_id, info.subsystem_vendor_id);
    store(e, f::subsystem_device_id, info.subsystem_device_id);
    store(e, f::fw_version, info.fw_version);
    store(e, f::gfx_target_version, info.gfx_target_version);
    store(e, f::simd_count, info.simd_count);
    store(e, f::max_waves_per_simd, info.max_waves_per_simd);
    store(e, f::array_count, info.array_count);
    store(e, f::simd_arrays_per_engine, info.simd_arrays_per_engine);
    store(e, f::num_xcc, static_cast<uint32_t>(__builtin_popcount(g.info.xcc_mask)));
    store(e, f::capability, info.capability);
    store(e, f::debug_prop, info.debug_prop);
    store(e, f::capability2, info.capability2);
    if (clear_mask != 0) g.exception_status &= ~clear_mask;
    if (!copy_out(caller, at, ConstByteView(entry).first(*entry_size))) [[unlikely]] return kEfault;
    at += stride;
  }
  return 0;
}

// --- the ioctl ----------------------------------------------------------------------------------------------------------------------

namespace {

// The target's reference, given back on every path.
class TargetHold {
 public:
  TargetHold(IKfdDebugTargets& targets, const KfdDebugTarget& target) : targets_(targets), target_(target) {}
  ~TargetHold() { targets_.put_target(target_); }
  TargetHold(const TargetHold&) = delete;
  TargetHold& operator=(const TargetHold&) = delete;

 private:
  IKfdDebugTargets& targets_;
  KfdDebugTarget target_;
};

// The operations that need the runtime enabled in the target (EPERM otherwise).
bool needs_runtime(uint32_t op) {
  return op == ops::kKfdIocDbgTrapSetWaveLaunchOverride || op == ops::kKfdIocDbgTrapSetWaveLaunchMode ||
         op == ops::kKfdIocDbgTrapSuspendQueues || op == ops::kKfdIocDbgTrapResumeQueues ||
         op == ops::kKfdIocDbgTrapSetNodeAddressWatch || op == ops::kKfdIocDbgTrapClearNodeAddressWatch ||
         op == ops::kKfdIocDbgTrapSetFlags;
}

}  // namespace

int kfd_ioctl_dbg_trap(ByteView args, const KfdDebugCaller& caller, IKfdDebugTargets& targets) {
  namespace f = k::kfd_ioctl_dbg_trap_args;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  if (!caller.primary) [[unlikely]] return kEopnotsupp;
  if (caller.no_hws) [[unlikely]] return kEinval;
  const uint32_t pid = field32(args, f::pid), op = field32(args, f::op);

  KfdDebugTask task;
  if (!targets.find_task(pid, &task)) [[unlikely]] return kEsrch;
  // ENABLE on a ptrace-attached process that has not opened /dev/kfd creates its KFD process.
  const bool create = op == ops::kKfdIocDbgTrapEnable && !task.is_caller && task.ptraced_by_caller;
  KfdDebugTarget target;
  const int found = targets.get_target(pid, create, &target);
  if (found < 0) [[unlikely]] return found;
  TargetHold hold_target(targets, target);
  if (target.debug == nullptr) [[unlikely]] return kEsrch;
  if (!target.primary) [[unlikely]] return kEopnotsupp;
  AmdCoreKfdDebug& d = *target.debug;

  kernel::ScopedMutex hold(d.lock_);
  // Another process needs the ptrace attachment or to be the session's debugger.
  const bool self = d.process_id_ == caller.process_id;
  const bool is_debugger = d.debugger_ != 0 && d.debugger_ == caller.process_id;
  if (!self && !target.lead_ptraced_by_caller && !is_debugger) [[unlikely]] return kEperm;
  bool enabled;
  {
    kernel::ScopedMutex events(d.event_lock_);
    enabled = d.enabled_;
  }
  if (op != ops::kKfdIocDbgTrapEnable && !enabled) [[unlikely]] return kEinval;
  if (d.runtime_.runtime_state != rs::kDebugRuntimeStateEnabled && needs_runtime(op)) [[unlikely]] return kEperm;
  AmdCoreKfdDebug::Gpu* watch_gpu = nullptr;
  if (op == ops::kKfdIocDbgTrapSetNodeAddressWatch || op == ops::kKfdIocDbgTrapClearNodeAddressWatch) {
    const uint32_t gpu_id = field32(args, op == ops::kKfdIocDbgTrapSetNodeAddressWatch ? f::set_node_address_watch_gpu_id
                                                                                         : f::clear_node_address_watch_gpu_id);
    watch_gpu = d.gpu(gpu_id);
    if (watch_gpu == nullptr) [[unlikely]] return kEnodev;
  }

  switch (op) {
    case ops::kKfdIocDbgTrapEnable: {
      const uint64_t previous_debugger = d.debugger_;
      if (!self) d.debugger_ = caller.process_id;
      int r = d.trap_enable_checks();
      if (r == 0) {
        const Optional<uint64_t> file = caller.files.get_file(field32(args, f::enable_dbg_fd));
        if (!file.has_value()) [[unlikely]] {
          r = kEbadf;
        } else {
          uint32_t size = field32(args, f::enable_rinfo_size);
          r = d.trap_enable(caller.memory, *file, field(args, f::enable_rinfo_ptr), &size);
          store(args, f::enable_rinfo_size, size);
        }
      }
      if (r == 0) {
        kernel::ScopedMutex events(d.event_lock_);
        d.enable_mask_ = field(args, f::enable_exception_mask);
      } else {
        d.debugger_ = previous_debugger;   // a refused ENABLE leaves no debugger behind
      }
      return r;
    }
    case ops::kKfdIocDbgTrapDisable:
      return d.trap_disable();
    case ops::kKfdIocDbgTrapSendRuntimeEvent:
      return d.send_exception_to_runtime(field32(args, f::send_runtime_event_gpu_id), field32(args, f::send_runtime_event_queue_id),
                                         field(args, f::send_runtime_event_exception_mask));
    case ops::kKfdIocDbgTrapSetExceptionsEnabled:
      d.set_exceptions_enabled(field(args, f::set_exceptions_enabled_exception_mask));
      return 0;
    case ops::kKfdIocDbgTrapSetWaveLaunchOverride: {
      uint32_t previous = field32(args, f::launch_override_enable_mask), supported = 0;
      const int r = d.set_wave_launch_override(field32(args, f::launch_override_override_mode), previous,
                                               field32(args, f::launch_override_support_request_mask), &previous, &supported);
      store(args, f::launch_override_enable_mask, previous);
      store(args, f::launch_override_support_request_mask, supported);
      return r;
    }
    case ops::kKfdIocDbgTrapSetWaveLaunchMode:
      return d.set_wave_launch_mode(field32(args, f::launch_mode_launch_mode));
    case ops::kKfdIocDbgTrapSuspendQueues:
      return d.suspend_queues(caller.memory, field32(args, f::suspend_queues_num_queues),
                              field32(args, f::suspend_queues_grace_period), field(args, f::suspend_queues_exception_mask),
                              field(args, f::suspend_queues_queue_array_ptr));
    case ops::kKfdIocDbgTrapResumeQueues:
      return d.resume_queues(&caller.memory, field32(args, f::resume_queues_num_queues), field(args, f::resume_queues_queue_array_ptr));
    case ops::kKfdIocDbgTrapSetNodeAddressWatch: {
      uint32_t id = field32(args, f::set_node_address_watch_id);
      const int r = d.set_address_watch(*watch_gpu, field(args, f::set_node_address_watch_address),
                                        field32(args, f::set_node_address_watch_mask), field32(args, f::set_node_address_watch_mode),
                                        &id);
      store(args, f::set_node_address_watch_id, id);
      return r;
    }
    case ops::kKfdIocDbgTrapClearNodeAddressWatch:
      return d.clear_address_watch(*watch_gpu, field32(args, f::clear_node_address_watch_id));
    case ops::kKfdIocDbgTrapSetFlags: {
      uint32_t flags = field32(args, f::set_flags_flags);
      const int r = d.set_flags(&flags);
      store(args, f::set_flags_flags, flags);
      return r;
    }
    case ops::kKfdIocDbgTrapQueryDebugEvent: {
      uint32_t queue_id = field32(args, f::query_debug_event_queue_id), gpu_id = field32(args, f::query_debug_event_gpu_id);
      uint64_t status = field(args, f::query_debug_event_exception_mask);
      const int r = d.query_debug_event(status, &queue_id, &gpu_id, &status);
      store(args, f::query_debug_event_queue_id, queue_id);
      store(args, f::query_debug_event_gpu_id, gpu_id);
      store(args, f::query_debug_event_exception_mask, status);
      return r;
    }
    case ops::kKfdIocDbgTrapQueryExceptionInfo: {
      uint32_t size = field32(args, f::query_exception_info_info_size);
      const int r = d.query_exception_info(caller.memory, field32(args, f::query_exception_info_source_id),
                                           field32(args, f::query_exception_info_exception_code),
                                           field32(args, f::query_exception_info_clear_exception) != 0,
                                           field(args, f::query_exception_info_info_ptr), &size);
      store(args, f::query_exception_info_info_size, size);
      return r;
    }
    case ops::kKfdIocDbgTrapGetQueueSnapshot: {
      uint32_t count = field32(args, f::queue_snapshot_num_queues), size = field32(args, f::queue_snapshot_entry_size);
      const int r = d.queue_snapshot(caller.memory, field(args, f::queue_snapshot_exception_mask),
                                     field(args, f::queue_snapshot_snapshot_buf_ptr), &count, &size);
      store(args, f::queue_snapshot_num_queues, count);
      store(args, f::queue_snapshot_entry_size, size);
      return r;
    }
    case ops::kKfdIocDbgTrapGetDeviceSnapshot: {
      uint32_t count = field32(args, f::device_snapshot_num_devices), size = field32(args, f::device_snapshot_entry_size);
      const int r = d.device_snapshot(caller.memory, field(args, f::device_snapshot_exception_mask),
                                      field(args, f::device_snapshot_snapshot_buf_ptr), &count, &size);
      store(args, f::device_snapshot_num_devices, count);
      store(args, f::device_snapshot_entry_size, size);
      return r;
    }
    default:
      return kEinval;
  }
}

}  // namespace hardware::amd_core
