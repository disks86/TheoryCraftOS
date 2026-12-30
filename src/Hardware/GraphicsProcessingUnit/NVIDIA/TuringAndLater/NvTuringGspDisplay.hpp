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

// The display through GSP-RM (status file item H3; docs/Hardware/Nvidia/TuringAndLater.md 7.4, 12; GspRm.md 12 and 14.3; DisplayEvo.md 3.3,
// 6.3 to 6.5, 7.5, 14.4) on TU10x, TU11x, GA10x and AD10x, the chips whose GSP-RM path has a running host (NvTuringGspHost: Hopper and
// Blackwell are refused there, see the status file). RM owns the supervisor, the ORs, DP link training, HDMI, I2C and GPIO; the host keeps
// the instance memory, the push buffers, the RAMHT and the methods.
//
// NvTuringRmDisplayCalls is DisplayEvo's INvEvoRmDisplay over the GspRm unit's RM client: each call is the RM control or allocation of
// GspRm.md 12.2 to 12.4 with the structures of both versions (GspRm.R535Structures.md, GspRm.R570Structures.md), the output controls through
// GspRm's builders (NvGspDisplayControl.hpp), the push-buffer and channel parameters through GspRm's (NvGspDisplay.hpp), and RM's statuses
// turned into DisplayEvo's.
//
// NvTuringGspDisplay::start() does, in order:
//   0. identification: section 12's classes for the chip (the chip table, A7) checked against DisplayEvo's identification of the chipset
//      (an NVDisplay engine with ctxdmas that GSP-RM may drive);
//   1. memory: the 64 KiB display instance memory in VRAM (GspRm.md 12.2 step 1, 64 KiB aligned; the CPU writes it through PRAMIN), and in
//      coherent system memory the sync buffer, the 4 KiB push buffers of the core and of window 2h of every head (12.3 step 1: RM is told
//      ADDR_SYSMEM with cacheSnoop) and the scanout area (32 MiB, or the largest power of two down to 8 MiB). The host has no CPU view of
//      VRAM on this path (BAR1 is RM's directory, GspRm.md 9.3), so the picture is scanned out of system memory through a coherent PCI
//      ctxdma (DisplayEvo.md 6.5: the GV100 manual's target codes; never tried on hardware, status file);
//   2. the RM bring-up of 12.2 steps 1 to 10 (NvEvoRmDisplay): instance memory, NV04_DISPLAY_COMMON, the static information, the backlight
//      table, manual DP, heads, every display ID with its OR and connector, the hotplug and DP IRQ event objects, the root object;
//   3. the instance memory: the SYNCBUF ctxdma over the sync buffer and the framebuffer ctxdma 0xfb000000 over the scanout area (GV100
//      form, coherent PCI target), each bound in NVIDIA's RAMHT (12.3 step 4, NvEvoRmRamht) for the core (channel 0) and every planned
//      window (1 + w) with the client's handle, and the whole 64 KiB written through PRAMIN before any channel exists;
//   4. the core channel (12.3 steps 1 and 2: the push buffer told to RM, the channel object with the PUT saved at the last teardown) and
//      the core init methods (7.5 step 4, SET_CONTEXT_DMA_NOTIFIER = SYNCBUF and the window usage bounds);
//   5. the window channels: window 2h of every head RM reported whose window is present (the static mapping the display device uses);
//   6. the interrupt (12.2 step 11, DisplayEvo.md 14.4): the DISP vector of RM's interrupt table on this unit's interrupt path, NvEvoIrq in
//      its GSP-RM form (only vblank is the host's);
//   7. the output engine through RM (NvEvoRmOutputEngine) and NvEvoDisplayDevice with RM's displays as its outputs and EDID source; RM owns
//      the heads, so there is no boot state to take over: a connected monitor is lit at its preferred timing;
//   8. hot plug: the HOTPLUG and DP IRQ events RM posts (14.3) are handed over by NvTuringGsp's event dispatch (on_rm_event, which only
//      records them: an RM call from the dispatching thread would wait on the queue that thread drains) and a deferred work runs the
//      connector refresh on its own thread (or from service() where there is none).
//
// stop() takes it down in reverse: the event work and the vector, the device, the window and core channels with their PUTs read back and
// kept for the next start (12.3 step 3: a resume continues where the channels stopped), the root and common objects, the event objects, and
// the instance memory once RM no longer holds an object that reads it. abandon() is for a GSP-RM that is gone: no RPC, the PUTs forgotten.
//
// Threading: start(), stop() and abandon() come from NvTuringGsp's life-cycle path (the host start and stop), one at a time. on_rm_event()
// runs on GSP-RM's dispatching thread, the fast routine in interrupt context, the hot-plug work on its own thread; the display device has its
// own mutex for the desktop's thread.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGsp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRmOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringIrq.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

class NvTuringGspHost;

// DisplayEvo's status for an RM call: Ok, Timeout (no reply), Unsupported (NV_ERR_NOT_SUPPORTED, or a call the bound version lacks),
// NoSpace (memory on either side), BadArgument (RM refused the input or it could not be encoded), BusError (anything else: the call failed).
[[nodiscard]] nv_evo::NvEvoStatus nv_turing_rm_display_status(const nv_gsp::NvGspRmResult& result);

// INvEvoRmDisplay over the device's RM client (GspRm.md 12.2 to 12.4). The NV0073 controls go to NV04_DISPLAY_COMMON (0x00730000), the
// NV2080 internal ones to RM's internal client and subdevice. Not synchronized: the display's owner calls it from one thread at a time (the
// client underneath locks itself).
class NvTuringRmDisplayCalls final : public nv_evo::INvEvoRmDisplay {
 public:
  // `root_class`: the chip's root display class (section 12); channel objects are allocated under its object (class << 16).
  NvTuringRmDisplayCalls(nv_gsp::NvGspRmClient& client, nv_gsp::NvGspInternal internal, driver::ITimeSource& time, uint32_t root_class)
      : client_(client), internal_(internal), time_(time), root_class_(root_class) {}
  NvTuringRmDisplayCalls(const NvTuringRmDisplayCalls&) = delete;
  NvTuringRmDisplayCalls& operator=(const NvTuringRmDisplayCalls&) = delete;

  // The platform's ACPI backlight table (12.2 step 4; at most 4096 bytes). Empty: load_backlight() answers Unsupported without asking RM,
  // as RM has nothing to load. The view must stay valid while the calls are used.
  void set_backlight_table(ConstByteView table) { backlight_ = table; }
  // The cookies RM hands back with the HOTPLUG and DP IRQ events (14.3).
  void set_event_cookies(uint64_t hotplug, uint64_t dp_irq) { hotplug_cookie_ = hotplug, dp_irq_cookie_ = dp_irq; }
  // The event objects enable_events() made (0: none), and their free. A refused free keeps the handle for the next try.
  uint32_t hotplug_event() const { return hotplug_event_; }
  uint32_t dp_irq_event() const { return dp_irq_event_; }
  [[nodiscard]] nv_evo::NvEvoStatus free_events();
  // Forgets the event objects without asking RM (RM is gone).
  void forget_events() { hotplug_event_ = 0, dp_irq_event_ = 0; }
  // The RM result of the last call that failed.
  const nv_gsp::NvGspRmResult& last_error() const { return last_error_; }
  nv_evo::NvEvoRmVersion version() const;
  uint32_t client_handle() const { return client_.client(); }

  // --- INvEvoRmDisplay
  [[nodiscard]] nv_evo::NvEvoStatus write_instance_memory(uint64_t address, uint64_t bytes) override;
  [[nodiscard]] nv_evo::NvEvoStatus alloc_object(uint32_t handle, uint32_t object_class) override;
  [[nodiscard]] nv_evo::NvEvoStatus free_object(uint32_t handle) override;
  [[nodiscard]] nv_evo::NvEvoStatus static_info(uint32_t& window_present_mask) override;
  [[nodiscard]] nv_evo::NvEvoStatus load_backlight() override;
  [[nodiscard]] nv_evo::NvEvoStatus set_manual_displayport() override;
  [[nodiscard]] nv_evo::NvEvoStatus heads(uint32_t& count, uint32_t& mask) override;
  [[nodiscard]] nv_evo::NvEvoStatus supported_displays(uint32_t& mask) override;
  [[nodiscard]] nv_evo::NvEvoStatus or_info(uint32_t display, nv_evo::NvEvoRmOrInfo& out) override;
  [[nodiscard]] nv_evo::NvEvoStatus connector(uint32_t display, nv_evo::NvEvoRmConnector& out) override;
  [[nodiscard]] nv_evo::NvEvoStatus enable_events() override;
  [[nodiscard]] nv_evo::NvEvoStatus register_push_buffer(const nv_evo::NvEvoRmPushBuffer& push) override;
  [[nodiscard]] nv_evo::NvEvoStatus alloc_channel(const nv_evo::NvEvoRmChannelAlloc& channel) override;
  [[nodiscard]] nv_evo::NvEvoStatus connect_state(uint32_t mask, uint32_t& connected) override;
  uint32_t edid(uint32_t display, ByteView out) override;
  [[nodiscard]] nv_evo::NvEvoStatus dfp_assign_sor(uint32_t display, uint32_t exclude_mask, bool audio, uint32_t& sor) override;
  [[nodiscard]] nv_evo::NvEvoStatus dp_aux(uint32_t display, uint32_t cmd, uint32_t address, ByteView data, uint32_t& size, uint32_t& reply) override;
  [[nodiscard]] nv_evo::NvEvoStatus dp_ctrl(uint32_t display, nv_evo::NvEvoRmDpCtrl& io) override;
  [[nodiscard]] nv_evo::NvEvoStatus dp_caps(uint32_t sor, bool& increased_watermark) override;
  [[nodiscard]] nv_evo::NvEvoStatus dp_config_stream(const nv_evo::NvEvoRmDpStream& stream) override;
  [[nodiscard]] nv_evo::NvEvoStatus hdmi_enable(uint32_t display, bool enable) override;
  [[nodiscard]] nv_evo::NvEvoStatus eld_audio_caps(uint32_t display, ConstByteView eld, bool present) override;
  [[nodiscard]] nv_evo::NvEvoStatus audio_enable(uint32_t display, bool enable) override;

 private:
  [[nodiscard]] nv_evo::NvEvoStatus result(const nv_gsp::NvGspRmResult& r);
  [[nodiscard]] nv_evo::NvEvoStatus display_control(uint32_t cmd, ByteView params);
  [[nodiscard]] nv_evo::NvEvoStatus internal_control(uint32_t cmd, ByteView params);

  nv_gsp::NvGspRmClient& client_;
  nv_gsp::NvGspInternal internal_;
  driver::ITimeSource& time_;
  uint32_t root_class_;
  ConstByteView backlight_;
  uint64_t hotplug_cookie_ = 0, dp_irq_cookie_ = 0;
  uint32_t hotplug_event_ = 0, dp_irq_event_ = 0;
  nv_gsp::NvGspRmResult last_error_;
};

// Where the display instance memory lives: 64 KiB of VRAM, 64 KiB aligned, and the CPU's writes into it (PRAMIN on this path).
class INvTuringGspDisplayMemory {
 public:
  [[nodiscard]] virtual bool allocate_instance(uint64_t* address) = 0;
  virtual void free_instance(uint64_t address) = 0;
  // Writes `bytes` (a multiple of 4) at `address`. False when the GPU did not take them.
  [[nodiscard]] virtual bool write_instance(uint64_t address, ConstByteView bytes) = 0;

 protected:
  INvTuringGspDisplayMemory() = default;
  ~INvTuringGspDisplayMemory() = default;
};

// INvTuringGspDisplayMemory over a running GSP-RM host: its INvGspGpuMemory's zeroed VRAM blocks and its PRAMIN writer.
class NvTuringGspHostDisplayMemory final : public INvTuringGspDisplayMemory {
 public:
  explicit NvTuringGspHostDisplayMemory(NvTuringGspHost& host) : host_(host) {}
  [[nodiscard]] bool allocate_instance(uint64_t* address) override;
  void free_instance(uint64_t address) override;
  [[nodiscard]] bool write_instance(uint64_t address, ConstByteView bytes) override;

 private:
  NvTuringGspHost& host_;
};

inline constexpr uint32_t kNvTuringGspDisplayWindows = 8;   // window 2h of heads 0 to 3: the display device's static mapping
// The coherent system-memory block of the display: the sync buffer at 0, the core push buffer at 4 KiB, the push buffer of window n at
// 8 KiB + 4 KiB n (DisplayEvo.md 6.3 and 9.4: 4 KiB each, 4 KiB aligned).
inline constexpr uint64_t kNvTuringGspDisplaySyncOffset = 0x0000, kNvTuringGspDisplayCorePushOffset = 0x1000;
inline constexpr uint64_t kNvTuringGspDisplayWindowPushOffset = 0x2000;
inline constexpr uint64_t kNvTuringGspDisplayBlockBytes = kNvTuringGspDisplayWindowPushOffset + kNvTuringGspDisplayWindows * 0x1000;
// The ctxdma objects in the instance memory (32-byte slots from 0x2000, 12.3 step 4).
inline constexpr uint32_t kNvTuringGspSyncCtxDmaOffset = 0x2000, kNvTuringGspFramebufferCtxDmaOffset = 0x2020;
// The scanout area (as on the host-driven path: 32 MiB holds a 4K picture, 8 MiB a 1080p one).
inline constexpr uint64_t kNvTuringGspScanoutBytes = 32ull << 20, kNvTuringGspMinScanoutBytes = 8ull << 20;
inline constexpr uint64_t kNvTuringGspScanoutAlign = 1ull << 20;
// The cookies of the two RM events (14.3: handed back in every routed event).
inline constexpr uint64_t kNvTuringGspHotplugCookie = 0x4e56445049534850ull;   // "NVDPISHP"
inline constexpr uint64_t kNvTuringGspDpIrqCookie = 0x4e5644504953444aull;     // "NVDPISDJ"

struct NvTuringGspDisplayConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  const NvTuringChip* chip = nullptr;
  nv_gsp::NvGspRmClient* client = nullptr;          // the device's client, with its device and subdevice
  nv_gsp::NvGspInternal internal;                   // RM's internal client and subdevice
  INvTuringGspDisplayMemory* memory = nullptr;
  NvTuringIrq* irq = nullptr;                       // started by the owner
  nv_gsp::NvGspDisplayVectors vectors;              // from RM's interrupt table (nv_gsp_find_display_vectors)
  bool vectors_valid = false;
  ConstByteView backlight_table;                    // the platform's ACPI backlight table; empty when it has none
  const char* name = "NVIDIA display (GSP-RM)";
};

enum class NvTuringGspDisplayStep : uint8_t { None, Identify, Memory, BringUp, Instance, CoreChannel, CoreInit, Windows, Interrupt, Scanout, Events };
[[nodiscard]] const char* nv_turing_gsp_display_step_name(NvTuringGspDisplayStep step);

class NvTuringGspDisplay final : private nv_evo::INvEvoEventSink {
 public:
  NvTuringGspDisplay() = default;
  // Without an RPC: the owner stops it while GSP-RM is there (NvTuringGsp does, and abandons it before the client goes).
  ~NvTuringGspDisplay() { abandon(); }
  NvTuringGspDisplay(const NvTuringGspDisplay&) = delete;
  NvTuringGspDisplay& operator=(const NvTuringGspDisplay&) = delete;

  // Steps 0 to 8. BadArgument for a configuration without its services or a call while running; Unsupported for a chip this path does not
  // drive, whose two identifications disagree, or whose RM interrupt table has no DISP vector; NoSpace when memory runs out; the RM and
  // engine statuses otherwise, with step() naming where. On failure everything already done is undone (the saved PUTs are kept).
  [[nodiscard]] nv_evo::NvEvoStatus start(const NvTuringGspDisplayConfig& config);
  // Takes everything down with RM's help, keeping each channel's PUT for the next start.
  void stop();
  // GSP-RM is gone (a reset, a failed device): gives back the host's memory and routines without an RPC and forgets the saved PUTs.
  void abandon();
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  NvTuringGspDisplayStep step() const { return step_; }

  // An RM event routed to the device's client (GSP-RM's dispatching thread): HOTPLUG and DP IRQ (by their cookies) are recorded and the
  // refresh is signalled. False for an event that is not the display's.
  bool on_rm_event(const nv_gsp::NvGspRoutedEvent& event);
  // Runs the hot-plug refresh now if one is pending and the work has no thread of its own (the owner's poll loop).
  void service();

  nv_evo::NvEvoDisplayDevice* display() { return running() && device_.has_value() ? &device_.value() : nullptr; }
  bool lit() const { return __atomic_load_n(&lit_, __ATOMIC_RELAXED); }

  // For the owner and the tests.
  const nv_evo::NvEvoChip& evo_chip() const { return evo_; }
  const nv_evo::NvEvoRmDisplay* rm_display() const { return rm_display_.has_value() ? &rm_display_.value() : nullptr; }
  const NvTuringRmDisplayCalls* calls() const { return calls_.has_value() ? &calls_.value() : nullptr; }
  uint64_t instance_address() const { return instance_address_; }
  const driver::DmaBuffer& block() const { return block_; }
  const driver::DmaBuffer& scanout() const { return scanout_; }
  uint32_t window_channels() const { return window_mask_; }   // bit n: window n's channel runs
  uint32_t saved_core_put() const { return saved_core_put_; }
  uint32_t saved_window_put(uint32_t window) const { return window < kNvTuringGspDisplayWindows ? saved_window_put_[window] : 0; }
  uint32_t vector() const { return vector_; }
  uint32_t interrupts() const { return __atomic_load_n(&interrupts_, __ATOMIC_RELAXED); }
  uint32_t vblanks() const { return __atomic_load_n(&vblanks_, __ATOMIC_RELAXED); }
  uint32_t hotplug_events() const { return __atomic_load_n(&hotplug_events_, __ATOMIC_RELAXED); }
  uint32_t dp_irq_events() const { return __atomic_load_n(&dp_irq_events_, __ATOMIC_RELAXED); }
  uint32_t refreshes() const { return __atomic_load_n(&refreshes_, __ATOMIC_RELAXED); }
  uint32_t plugged_mask() const { return __atomic_load_n(&plugged_, __ATOMIC_RELAXED); }       // the last HOTPLUG event's plug mask
  uint32_t unplugged_mask() const { return __atomic_load_n(&unplugged_, __ATOMIC_RELAXED); }   // and its unplug mask
  uint32_t refused_frees() const { return refused_frees_; }   // RM objects RM refused to free at a stop (their memory is kept)

 private:
  [[nodiscard]] nv_evo::NvEvoStatus fail(NvTuringGspDisplayStep step, nv_evo::NvEvoStatus status);
  [[nodiscard]] nv_evo::NvEvoStatus identify();
  [[nodiscard]] nv_evo::NvEvoStatus memory();
  [[nodiscard]] nv_evo::NvEvoStatus bring_up();
  [[nodiscard]] nv_evo::NvEvoStatus instance();
  [[nodiscard]] nv_evo::NvEvoStatus core();
  [[nodiscard]] nv_evo::NvEvoStatus windows();
  [[nodiscard]] nv_evo::NvEvoStatus interrupt();
  [[nodiscard]] nv_evo::NvEvoStatus device();
  [[nodiscard]] nv_evo::NvEvoStatus events();
  // `talk`: RM is there to take the objects back (stop) or not (abandon).
  void teardown(bool talk);
  void release_memory(bool instance_free);

  static bool fast_routine(void* self, uint32_t vector);
  static void work_routine(void* self, uint32_t vector);
  static void hotplug_routine(void* self);
  // INvEvoEventSink: what the vblank interrupt saw.
  void on_display_events(const nv_evo::NvEvoEvents& events) override;

  NvTuringGspDisplayConfig config_;
  nv_evo::NvEvoChip evo_{};
  nv_evo::NvEvoPmcBits pmc_bits_;
  Optional<NvTuringRmDisplayCalls> calls_;
  Optional<nv_evo::NvEvoRmDisplay> rm_display_;
  bool common_up_ = false, root_up_ = false;
  uint64_t instance_address_ = 0;
  bool instance_allocated_ = false;
  driver::DmaBuffer block_, scanout_;
  ArrayView<uint32_t> sync_words_, core_words_;
  ArrayView<uint32_t> window_words_[kNvTuringGspDisplayWindows];
  uint32_t planned_windows_ = 0;
  uint32_t window_mask_ = 0;
  bool core_up_ = false;
  Optional<nv_evo::NvEvoPushBuffer> core_push_;
  Optional<nv_evo::NvEvoPushBuffer> window_push_[kNvTuringGspDisplayWindows];
  nv_evo::NvEvoPushBuffer* window_list_[kNvTuringGspDisplayWindows] = {};
  uint32_t saved_core_put_ = 0;
  uint32_t saved_window_put_[kNvTuringGspDisplayWindows] = {};
  Optional<nv_evo::NvEvoIrq> irq_;
  bool irq_started_ = false;
  uint32_t vector_ = 0;
  uint32_t routines_ = 0;   // bit 0: the stall vector, bit 1: GB20x's low-latency vector
  Optional<nv_evo::NvEvoRmOutputEngine> output_engine_;
  nv_evo::NvEvoBootState boot_;
  Optional<nv_evo::NvEvoDisplayDevice> device_;
  driver::DeferredWork hotplug_work_;
  bool work_started_ = false;
  bool lit_ = false;
  bool running_ = false;
  NvTuringGspDisplayStep step_ = NvTuringGspDisplayStep::None;
  uint32_t refused_frees_ = 0;
  // Written by the interrupt path, the dispatching thread and the hot-plug work; read by the owner.
  alignas(kCacheLineBytes) uint32_t interrupts_ = 0;
  uint32_t vblanks_ = 0;
  alignas(kCacheLineBytes) uint32_t hotplug_events_ = 0;
  uint32_t dp_irq_events_ = 0, refreshes_ = 0, plugged_ = 0, unplugged_ = 0;
  bool accepting_ = false;   // on_rm_event() signals the work only while this is set
};

}  // namespace hardware::nv_turing
