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

// The MCU of a Mali CSF GPU and its global interface (docs/Hardware/Arm/MaliValhallCsf.md 8.2, 8.4..8.7, 15.2, 16):
//
//   - boot (8.4 steps 1..8): AS0 with the MCU VM, every JOB IRQ bit, MCU_CONTROL = AUTO, the global-interface interrupt and MCU_STATUS ENABLED
//     within 1 s, the interface layout checked (first boot only), the global input initialised, doorbell 0, the acks, the watchdog armed;
//   - the watchdog PING every 12 s with its 100 ms ack (a missing ack means a full reset, which the caller does);
//   - halt, stop, fast and slow restart (8.7), and the halt / stop / L2 power-off order of 7.6 and 15.2 with erratum TITANHW_2922;
//   - fatal errors (MCU_STATUS FATAL, GLB ack FATAL, halt_status, 8.6);
//   - CONFIG values (FWCFG_UPDATE or a restart), trace buffers such as `fwlog`, and the core dump (8.2).
//
//   MaliCsfMcu mcu(gpu, time, mmu, mcu_vm, firmware, allocator, config);   // the firmware loaded into mcu_vm (MaliCsfFirmwareLoader)
//   (void)mcu.setup_trace_buffer("fwlog", 4, {});                         // optional, before boot
//   if (mcu.boot() != Status::Ok) ...                                     // the MCU is stopped and AS0 off again on failure
//   if (mcu.watchdog_due() && mcu.ping() != Status::Ok) ...                // full reset (15.4)
//   (void)mcu.halt_and_power_off(power, {});                              // runtime suspend (15.2 steps 3..5)
//   if (mcu.restart(true, &fast) != Status::Ok) ...                       // resume (15.2 step 5)
//
// Interrupts: boot waits for JOB_IRQ bit 31 by reading JOB_IRQ_RAWSTAT; a job interrupt routine that cleared the bit first hands it over with
// note_global_interrupt(). Every wait calls the WaitHook (set_wait_hook) in each iteration, so a device without interrupt delivery runs its own
// interrupt routine from there.
//
// Locking: not synchronized. The owner serializes boot, halt, stop, restart and the configuration calls with each other (the device's power and
// reset mutex); ping() and the request helpers touch only the GLB words a configuration call may also write, so they are under the same mutex.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfInterface.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfLoader.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPowerOps.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_csf {

// MCU_CONTROL and MCU_STATUS values (5.2).
inline constexpr uint32_t kMcuDisable = 0, kMcuEnable = 1, kMcuAuto = 2;
inline constexpr uint32_t kMcuStatusDisabled = 0, kMcuStatusEnabled = 1, kMcuStatusHalt = 2, kMcuStatusFatal = 3;
inline constexpr uint32_t kJobIrqGlobal = 1u << 31;

// The timeouts of 8.4, 8.7 and 15.3.
inline constexpr uint64_t kBootTimeoutUs = 1'000'000, kBootPollUs = 100;
inline constexpr uint64_t kHaltTimeoutUs = 1'000'000, kHaltPollUs = 10;
inline constexpr uint64_t kStopTimeoutUs = 100'000, kStopPollUs = 10;
inline constexpr uint64_t kWatchdogPeriodUs = 12'000'000;

// The timer encoding of 8.4 (poweroff_timer, idle_timer): value = ceil(us * rate / (1000000 << 10)), clamped to 0x7FFFFFFF; the system (arch)
// timer's rate when known, else the core clock's with bit 31 set; 0xFFFFFFFF when neither is known.
constexpr uint32_t firmware_timer(uint64_t us, uint64_t system_hz, uint64_t core_hz) {
  const uint64_t rate = system_hz ? system_hz : core_hz;
  if (rate == 0) return 0xFFFFFFFFu;
  uint64_t product = 0;
  uint64_t value = 0x7FFFFFFFu;
  constexpr uint64_t kDivisor = uint64_t{1000000} << 10;
  if (!__builtin_mul_overflow(us, rate, &product)) value = product / kDivisor + (product % kDivisor != 0);
  value = value < 0x7FFFFFFFu ? value : 0x7FFFFFFFu;
  return static_cast<uint32_t>(value) | (system_hz ? 0u : 0x80000000u);
}
static_assert(firmware_timer(800, 24'000'000, 0) == 19 && firmware_timer(10'000, 24'000'000, 0) == 235);
// progress_timer (8.4 step 6): 5 * 500 * 1024 * 1024 GPU cycles in units of 1024, a raw count. The document's formula gives 2560000; the value it
// prints next to it (1280000, repeated in the hang-detection text) is an arithmetic slip: panthor writes the formula's value (checked in its source; a gap of the
// status file).
inline constexpr uint32_t kProgressTimer = static_cast<uint32_t>((5ull * 500 * 1024 * 1024) >> 10);
static_assert(kProgressTimer == 2560000);
inline constexpr uint64_t kPoweroffTimerUs = 10'000, kIdleTimerUs = 800;

// The frequency of the Arm generic timer (CNTFRQ_EL0) on AArch64, the GPU's system timestamp source; 0 elsewhere (host tests set it explicitly).
inline uint64_t system_counter_hz() {
#if defined(__aarch64__)
  uint64_t frequency = 0;
  asm volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
  return frequency;
#else
  return 0;
#endif
}

struct McuConfig {
  uint64_t core_en_mask = 0;       // SHADER_PRESENT, or the nvmem `shader-present` mask (16)
  uint64_t system_timer_hz = 0;    // system_counter_hz(); 0: unknown
  uint64_t core_clock_hz = 0;      // the `core` clock; 0: unknown
  uint32_t doorbells = 0;          // doorbell_count() of the MMIO window (5.6)
};

struct McuFatal {
  bool fatal = false;
  uint32_t mcu_status = 0;         // 3 = FATAL
  bool glb_fatal = false;          // GLB ack bit 27 (kbase)
  uint32_t halt_status = 0;        // panthor: 0x4E panic, 0x4F watchdog; kbase: 1..7 (8.6); logged raw
  uint64_t fatal_info = 0;
};

// The core-dump save area (8.2 CORE_DUMP): a status word, then r0..r12, sp, lr, pc.
struct McuCoreDump {
  uint32_t status = 0;
  uint32_t registers[16] = {};     // r0..r12, sp (13), lr (14), pc (15)
};

// An optional step between the MCU stop and the L2 power-off of halt_and_power_off(): the MMU's (15.2 step 4: mask its interrupt, disable every
// active AS).
struct PowerStep {
  Status (*routine)(void* context) = nullptr;
  void* context = nullptr;
};

class MaliCsfMcu {
 public:
  static constexpr uint32_t kMaxTraceBuffers = FirmwareImage::kMaxTraceBuffers;

  MaliCsfMcu(driver::IRegisterSpace& gpu, driver::ITimeSource& time, MaliCsfMmu& mmu, MaliCsfVm& vm, MaliCsfFirmwareLoader& firmware,
             allocators::IAllocator& allocator, const McuConfig& config)
      : gpu_(gpu), time_(time), mmu_(mmu), vm_(vm), firmware_(firmware), allocator_(allocator), config_(config) {}
  ~MaliCsfMcu() = default;   // (call shutdown() first, with AS0 disabled: the trace buffers are mapped in the MCU VM)
  MaliCsfMcu(const MaliCsfMcu&) = delete;
  MaliCsfMcu& operator=(const MaliCsfMcu&) = delete;

  // The interface section as the host reaches it: an uncached mapping of its buffer (MaliCsfFirmwareLoader::bus_address) when the platform has one,
  // else (nullptr) the unit's own MaliCsfInterfaceWindow over the cached view. Before the first boot.
  void set_interface_window(driver::IRegisterSpace* window) { window_ = window; }
  void set_wait_hook(WaitHook hook) { hook_ = hook; }
  void note_global_interrupt() { __atomic_store_n(&global_noted_, true, __ATOMIC_RELEASE); }

  // 8.4 (first boot). InvalidArgument without a loaded firmware; Busy when running already; Timeout when the MCU did not come up within 1 s
  // (boot_mcu_status() tells what MCU_STATUS read); FirmwareFatal for MCU_STATUS FATAL; BadFirmware with interface_error() for a bad layout;
  // NotResponding when the GPU reads all-ones; MmuStuck when AS0 could not be enabled; the ack wait's status. On failure the MCU is stopped again
  // and AS0 disabled.
  [[nodiscard]] Status boot();
  bool booted() const { return booted_; }
  uint32_t boot_mcu_status() const { return boot_mcu_status_; }
  InterfaceError interface_error() const { return interface_error_; }
  const InterfaceLayout& layout() const { return layout_; }
  // Trace memory kept because its unmap found the MMU stuck (9.4): buffers, and whether the shared pages are kept.
  uint32_t stale_trace_buffers() const {
    uint32_t n = 0;
    for (const Trace& t : traces_) n += t.stale;
    return n;
  }
  bool trace_pages_kept() const { return trace_pages_kept_; }
  bool layout_known() const { return layout_known_; }
  // The interface window (valid from the first boot on).
  driver::IRegisterSpace& window() { return *window_; }
  uint32_t glb_input(uint32_t field) const { return layout_.glb_input + field; }
  uint32_t glb_output(uint32_t field) const { return layout_.glb_output + field; }
  uint32_t mcu_status();

  // A doorbell page (5.6): InvalidArgument outside the MMIO window's doorbells. Doorbell 0 is the global interface.
  [[nodiscard]] Status ring_doorbell(uint32_t doorbell);

  // 8.4 step 8. watchdog_due(): armed and 12 s since boot or the last good round trip. ping(): toggle PING, doorbell 0, 100 ms for the ack; Ok
  // re-arms it; Timeout disarms it (the caller does the full reset, 15.3).
  bool watchdog_due() const { return watchdog_armed_ && time_.now_us() - last_ping_us_ >= kWatchdogPeriodUs; }
  bool watchdog_armed() const { return watchdog_armed_; }
  // When the next PING is due (0: the watchdog is not armed).
  uint64_t watchdog_deadline_us() const { return watchdog_armed_ ? last_ping_us_ + kWatchdogPeriodUs : 0; }
  [[nodiscard]] Status ping();
  void stop_watchdog() { watchdog_armed_ = false; }

  // 8.7 halt: STATE = HALT (interface >= 4.1.0) or the HALT level, doorbell 0, 1 s for MCU_STATUS HALT (and ack STATE HALT on 4.1+). Ok makes
  // the next restart a fast one. The watchdog is stopped first.
  [[nodiscard]] Status halt();
  bool halted_cleanly() const { return halted_cleanly_; }
  // 8.7 stop: JOB IRQ masked, MCU_CONTROL = 0, 100 ms for MCU_STATUS DISABLED (Timeout is counted in stop_timeouts(); the caller goes on).
  [[nodiscard]] Status stop();
  uint32_t stop_timeouts() const { return stop_timeouts_; }
  // 8.7 restart after a stop: fast (no reload) when `allow_fast` and the last halt was clean, falling back to slow; slow reloads every section.
  // `*fast` says which one succeeded. On failure the MCU is stopped and AS0 disabled.
  [[nodiscard]] Status restart(bool allow_fast, bool* fast);
  uint32_t fast_restarts() const { return fast_restarts_; }
  uint32_t slow_restarts() const { return slow_restarts_; }
  // 7.6 / 15.2 steps 3..5: halt, stop (after the L2 power-off on parts with TITANHW_2922), `between` (the MMU's step), then the L2 off when the
  // halt was clean, else a soft reset. Every step runs; the first failure is returned.
  [[nodiscard]] Status halt_and_power_off(MaliCsfPowerOps& power, PowerStep between);

  // 8.6: whether the firmware reports a fatal error. Reads MCU_STATUS, and the GLB ack, halt_status and fatal_info once the layout is known.
  [[nodiscard]] bool check_fatal(McuFatal* out);

  // 8.2 CONFIG: `value` in [min, max] written into the firmware variable (kept over reloads). Before boot it takes effect at boot; while running
  // an UPDATE entry is applied with GLB FWCFG_UPDATE (toggle, doorbell 0, ack), any other needs a restart (`*needs_restart`). NotFound,
  // InvalidArgument (outside [min, max]), the ack wait's status.
  [[nodiscard]] Status set_config(StringView name, uint32_t value, bool* needs_restart);
  [[nodiscard]] Status read_config(StringView name, uint32_t* value) const;
  // 8.2 TRACE_BUFFER, before boot: a data buffer of `pages` pages and this buffer's slots in the shared extract and insert pages, mapped in the
  // MCU VM; the description written into the firmware variables; `enable` (enable_words() words) into the enable bitmap, or the image's bits
  // kept when empty. NotFound, Busy (booted, or set up already), InvalidArgument (pages 0 or above 1024, wrong enable size), OutOfMemory.
  [[nodiscard]] Status setup_trace_buffer(StringView name, uint32_t pages, ArrayView<const uint32_t> enable);
  // Changes the enable bitmap; as set_config() for UPDATE (FWCFG_UPDATE) and the other entries (`*needs_restart`).
  [[nodiscard]] Status set_trace_enable(StringView name, ArrayView<const uint32_t> enable, bool* needs_restart);
  // The bytes the firmware wrote since the last read (from extract up to insert, wrapping), as many as fit in `out`; the extract offset moves past
  // them. NotFound (not set up), BadFirmware (an offset at or past the buffer size).
  [[nodiscard]] Status read_trace(StringView name, ByteView out, uint32_t* bytes);
  // 8.2 CORE_DUMP: GLB debug_req DEBUG_RUN toggled with RUN_MODE 1, doorbell 0, the debug ack, then the save area. NotFound without the entry;
  // Unsupported for a version other than 0.1; InvalidArgument when not booted; BadFirmware when the save area is not marked valid.
  [[nodiscard]] Status core_dump(McuCoreDump* out);

  // Unmaps and frees the trace buffers (AS0 disabled, the MCU stopped). Busy while AS0 is active.
  [[nodiscard]] Status shutdown();

 private:
  struct Trace {
    uint32_t entry = 0;            // index into the image's trace buffers
    uint32_t slot = 0;             // its line in the extract and insert pages
    driver::DmaBuffer data;
    uint64_t data_va = 0;
    bool used = false;
    bool stale = false;            // its unmap found the MMU stuck: the buffer is kept, the slot taken, until shutdown()
  };
  [[nodiscard]] Status start_mcu();        // 8.4 steps 1..4
  [[nodiscard]] Status global_init();      // 8.4 steps 6, 7 (and the acks)
  [[nodiscard]] Status fail_boot(Status status);
  [[nodiscard]] Status apply_update(bool update, bool* needs_restart);
  [[nodiscard]] Status restart_fast();
  [[nodiscard]] Status restart_slow();
  void arm_watchdog();
  Trace* find_trace(StringView name);
  void release_trace_pages();

  driver::IRegisterSpace& gpu_;
  driver::ITimeSource& time_;
  MaliCsfMmu& mmu_;
  MaliCsfVm& vm_;
  MaliCsfFirmwareLoader& firmware_;
  allocators::IAllocator& allocator_;
  McuConfig config_;
  driver::IRegisterSpace* window_ = nullptr;
  MaliCsfInterfaceWindow own_window_;
  WaitHook hook_;
  InterfaceLayout layout_;
  bool layout_known_ = false;
  InterfaceError interface_error_ = InterfaceError::None;
  bool booted_ = false, halted_cleanly_ = false, global_noted_ = false;
  uint32_t boot_mcu_status_ = 0, stop_timeouts_ = 0, fast_restarts_ = 0, slow_restarts_ = 0;
  bool watchdog_armed_ = false;
  uint64_t last_ping_us_ = 0;
  Trace traces_[kMaxTraceBuffers];
  driver::DmaBuffer extract_page_, insert_page_;
  uint64_t extract_va_ = 0, insert_va_ = 0;
  bool trace_pages_kept_ = false;   // release_trace_pages() kept them: an unmap found the MMU stuck
};

}  // namespace hardware::mali_csf
