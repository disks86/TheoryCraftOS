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

// One VMware SVGA device with every part of the unit assembled in the order of Svga.md 7.1, taken down in the order of 7.2, and put to sleep and woken
// as 15 says. The registration (VmwSvgaRegistration.cpp) builds it over the PCI function; a host test builds it over the device model.
//
// start()     7.1: the register window checked, identification (twice on SVGA II: the FIFO's size comes from SVGA_REG_MEM_SIZE, and step 8 reads the
//             FIFO's capability word), the FIFO and VRAM windows, the interrupt (step 9), enable (14), command buffers (15; on SVGA II a failure leaves the
//             FIFO as the only path, as Linux does, while SVGA3 then has no command path and is refused), fences and the interrupt self-check, GMRs, MOBs
//             and the OTables (16), the large pool (17; without it inline buffers only), the dummy query (18), the driver id (19), surfaces, the display
//             back end of step 13 (screen targets need the OTables) with its preferred mode, the cursor, and ENABLE = 1 (20). A failing step undoes
//             every earlier one: the device is left as it was found (its registers restored, the interrupt detached, nothing allocated).
// stop()      7.2: ENABLE | HIDE, the display taken down, the cursor and dummy query released, the pool given back, the MOBs and OTables taken down,
//             fences stopped, the command buffers drained and stopped, SYNC/BUSY, the saved registers restored, the interrupt uninstalled. Memory the
//             device could still read is freed only after this point.
// suspend()   15 step 1, for suspend to RAM and to disk alike (Svga.md 15: no source says the host keeps the device's state across S3): the display units
//             off (their layout kept), the cursor hidden, every device object gone (no other guest-backed or host-backed surface may be alive: they
//             could not be read back, so suspend is refused, as Linux refuses to hibernate), the pool, MOBs and OTables taken down, fences stopped,
//             ENABLE | HIDE, 7.2 steps 3 to 6. The interrupt is uninstalled too, so resume programs the message again (the PCI state may not survive).
// resume()    15 step 2: SVGA_REG_ID negotiated again (the whole identification runs: a device that changed underneath, other capabilities, VRAM or
//             back end, is refused), 7.1 steps 9 and 14 to 18, the driver id, ENABLE, fences restarted, and the display layout and cursor restored.
//
// Threads: start, stop, suspend and resume come from the driver host one at a time. The parts lock themselves; the interrupt's thread half reaches the
// command buffers and fences only, which exist (constructed, maybe not started) before the interrupt is installed and until it is uninstalled.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaBackdoor.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandBuffers.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCursor.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDummyQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDxState.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnable.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaGmr.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaLegacyDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaMobs.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaOverlay.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaQueries.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisterFile.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaScreenObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaScreenTargets.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaSurfaces.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vmw_svga {

// The memory windows whose size only the device tells (SVGA_REG_MEM_SIZE, SVGA_REG_VRAM_SIZE): mapped when the device asks for them. Asking again with a
// size that fits the existing mapping returns it (resume).
class IVmwSvgaWindows {
 public:
  // The SVGA II FIFO memory (BAR2), at least `bytes` long. Null if there is none or it cannot be mapped.
  virtual IVmwSvgaFifoMemory* map_fifo(uint32_t bytes) = 0;
  // The CPU view of VRAM (BAR1 on SVGA II, BAR2 on SVGA3), `bytes` long. Empty if it cannot be mapped.
  virtual ByteView map_vram(uint32_t bytes) = 0;

 protected:
  constexpr IVmwSvgaWindows() = default;
  ~IVmwSvgaWindows() = default;
};

struct VmwSvgaDeviceConfig {
  Personality personality = Personality::Svga2;
  driver::IRegisterSpace* registers = nullptr;    // BAR0: the SVGA II I/O ports or the SVGA3 register MMIO
  IVmwSvgaWindows* windows = nullptr;
  allocators::IAllocator* allocator = nullptr;    // device-reachable memory (command buffers, page tables, OTables, MOBs)
  driver::ITimeSource* time = nullptr;
  driver::IInterruptLines* lines = nullptr;       // null: polled
  IVmwSvgaMessageTarget* messages = nullptr;      // the function's MSI or MSI-X capability; null: polled
  uint32_t os_version = 0;                        // GUEST_DRIVER_VERSION1 (7.1 step 19)
  IVmwSvgaBackdoor* backdoor = nullptr;           // the host's message channel (13.2): a failing start or resume is logged there; null: not logged
};

// Where start() or resume() stopped.
enum class DeviceStep : uint8_t {
  None,
  Config,           // a service is missing
  Registers,        // the register window is too small
  Identify,         // nothing answers, or a version the unit does not speak
  FifoWindow,       // SVGA II: the FIFO memory could not be mapped
  VramWindow,       // VRAM could not be mapped (legacy unit, screen objects)
  Enable,           // the FIFO set-up failed
  CommandPath,      // no way to send a command (SVGA3 whose command buffers did not start)
  OTables,          // the object tables could not be set up
  Gmrs,             // the GMR bookkeeping could not be allocated
  DummyQuery,       // the dummy query buffer could not be allocated or defined
  Display,          // no mode could be shown
  Changed,          // resume: the device is not the one that went to sleep
  NotSuspended,     // resume without suspend, suspend without start
  Refused,          // suspend: objects that cannot be re-created are alive
};
const char* device_step_name(DeviceStep step);

// The device is also the command sink every part is built with: it forwards to the command buffers or the FIFO, whichever start() chose, and fails
// while there is neither (stopped, suspended), so a part that keeps sending while the device sleeps gets an error, not a write into a stopped engine.
class VmwSvgaDevice final : public IVmwSvgaIrqListener, public IVmwSvgaCbDropHook, public IVmwSvgaCommandSink, public IVmwSvgaDxSink {
 public:
  enum class State : uint8_t { Stopped, Running, Suspended };
  static constexpr uint64_t kIdleTimeoutUs = VmwSvgaCommandBuffers::kDrainTimeoutUs;   // 7.2 step 4 bounded (Svga.md 15)

  explicit VmwSvgaDevice(const VmwSvgaDeviceConfig& config);
  ~VmwSvgaDevice();
  VmwSvgaDevice(const VmwSvgaDevice&) = delete;
  VmwSvgaDevice& operator=(const VmwSvgaDevice&) = delete;

  [[nodiscard]] bool start();
  void stop();
  // False: refused (nothing changed, the device runs on: Refused) or a take-down step did not finish (the device is down all the same and resume()
  // brings it up again).
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume();

  State state() const { return state_; }
  DeviceStep failed_step() const { return failed_; }
  const VmwSvgaDeviceInfo& info() const { return info_; }
  // 7.3, decided at start.
  bool three_d() const { return three_d_; }
  // A take-down step that did not finish at the last stop() or suspend() (a timeout): for the status text.
  bool last_take_down_clean() const { return clean_; }

  // The parts, while running (null where the device has none).
  VmwSvgaDisplay* display() { return display_.has_value() && state_ != State::Stopped ? &display_.value() : nullptr; }
  VmwSvgaCursor* cursor() { return cursor_ok_ ? &cursor_.value() : nullptr; }
  // The video overlay while running on a device that has one (FIFO VIDEO and ESCAPE), else null.
  VmwSvgaOverlay* overlay() { return overlay_ok_ ? &overlay_.value() : nullptr; }
  VmwSvgaRegisterFile& registers() { return registers_; }
  VmwSvgaIrq& irq() { return irq_; }
  VmwSvgaFifo* fifo() { return fifo_.has_value() && fifo_.value().configured() ? &fifo_.value() : nullptr; }
  VmwSvgaCommandBuffers* command_buffers() { return cbs_.has_value() && cbs_.value().running() ? &cbs_.value() : nullptr; }
  IVmwSvgaCommandSink* sink() { return __atomic_load_n(&sink_, __ATOMIC_ACQUIRE); }
  bool sink_is_command_buffers() const { return sink_cbs_; }
  VmwSvgaFences* fences() { return fences_.has_value() ? &fences_.value() : nullptr; }
  VmwSvgaMobs* mobs() { return mobs_ok_ ? &mobs_.value() : nullptr; }
  VmwSvgaGmrs* gmrs() { return gmrs_ok_ ? &gmrs_.value() : nullptr; }
  VmwSvgaGbSurfaces* gb_surfaces() { return gb_surfaces_ok_ ? &gb_surfaces_.value() : nullptr; }
  VmwSvgaHostSurfaces* host_surfaces() { return host_surfaces_ok_ ? &host_surfaces_.value() : nullptr; }
  const VmwSvgaDummyQuery& dummy_query() const { return dummy_; }
  // 3D (10.5, 11): while running with 3D (three_d()), else null.
  VmwSvgaContexts* contexts() { return three_d_ok_ ? &contexts_.value() : nullptr; }
  VmwSvgaShaders* shaders() { return three_d_ok_ ? &shaders_.value() : nullptr; }
  VmwSvgaQueries* queries() { return three_d_ok_ ? &queries_.value() : nullptr; }
  // The DX pipeline state (11.3): while running with DX contexts, else null.
  VmwSvgaDxState* dx_state() { return three_d_ok_ && dx_state_ok_ ? &dx_state_.value() : nullptr; }
  // The 3D engine as a graphics device (DriverArchitecture.md 4.3): made and started on the first call while running with 3D; null when the device
  // has no pre-DX context to render with. It survives suspend and resume (its objects are evicted and restored) and is lost at stop().
#if defined(VMW_SVGA_GRAPHICS_DEVICE)
  VmwSvgaGraphicsDevice* graphics_device();
#endif

  // IVmwSvgaIrqListener: the thread half.
  void on_irq_flags(uint32_t flags) override;
  // IVmwSvgaCbDropHook.
  void buffer_dropped() override;
  // IVmwSvgaCommandSink: to the current path.
  [[nodiscard]] bool submit_commands(ConstByteView commands) override;
  // IVmwSvgaDxSink: command buffers only (a DX context's commands need SVGA_CB_FLAG_DX_CONTEXT).
  [[nodiscard]] bool submit_dx(uint32_t cid, ConstByteView commands) override;

 private:
  // 7.1 steps 2 to 20 (resume: `again`, the parts already built). False with failed_ set and everything undone.
  [[nodiscard]] bool bring_up(bool again);
  // 7.2 (keep_layout: suspend, the display keeps its layout and the parts their objects). Returns whether every step finished.
  bool take_down(bool keep_layout);
  [[nodiscard]] bool identify_all(VmwSvgaDeviceInfo& out);
  void build_parts();
  void set_sink(IVmwSvgaCommandSink* sink) { __atomic_store_n(&sink_, sink, __ATOMIC_RELEASE); }
  [[nodiscard]] bool start_display(bool again);
  [[nodiscard]] bool fail(DeviceStep step);
#if defined(VMW_SVGA_GRAPHICS_DEVICE)
  VmwSvgaGraphicsParts graphics_parts();
#endif

  VmwSvgaDeviceConfig config_;
  VmwSvgaRegisterFile registers_;
  VmwSvgaIrq irq_;
  VmwSvgaDeviceInfo info_;
  VmwSvgaSavedRegisters saved_;
  IVmwSvgaFifoMemory* fifo_memory_ = nullptr;
  ByteView vram_;
  Optional<VmwSvgaFifo> fifo_;
  Optional<VmwSvgaFifoSink> fifo_sink_;
  Optional<VmwSvgaFifoProgressWaiter> fifo_waiter_;
  Optional<VmwSvgaCommandBuffers> cbs_;
  Optional<VmwSvgaFences> fences_;
  Optional<VmwSvgaMobs> mobs_;
  Optional<VmwSvgaGmrs> gmrs_;
  VmwSvgaDummyQuery dummy_;
  Optional<VmwSvgaGbSurfaces> gb_surfaces_;
  Optional<VmwSvgaHostSurfaces> host_surfaces_;
  Optional<VmwSvgaContexts> contexts_;
  Optional<VmwSvgaShaders> shaders_;
  Optional<VmwSvgaQueries> queries_;
  Optional<VmwSvgaDxState> dx_state_;
  bool dx_state_ok_ = false;
  Optional<VmwSvgaLegacyDisplay> legacy_;
  Optional<VmwSvgaScreenObjects> screen_objects_;
  Optional<VmwSvgaScreenTargets> screen_targets_;
  Optional<VmwSvgaDisplay> display_;
  Optional<VmwSvgaCursor> cursor_;
  Optional<VmwSvgaOverlay> overlay_;
#if defined(VMW_SVGA_GRAPHICS_DEVICE)
  Optional<VmwSvgaGraphicsDevice> graphics_;
#endif
  IVmwSvgaCommandSink* sink_ = nullptr;   // (atomic: parts send from other threads)
  bool sink_cbs_ = false;
  uint32_t traces_ = 0;
  State state_ = State::Stopped;
  DeviceStep failed_ = DeviceStep::None;
  bool built_ = false;
  bool enabled_ = false;        // enable_device() ran (the saved registers must be restored)
  bool irq_installed_ = false;
  bool mobs_ok_ = false;        // the OTables are set
  bool gmrs_ok_ = false;
  bool gb_surfaces_ok_ = false;
  bool host_surfaces_ok_ = false;
  bool cursor_ok_ = false;
  bool overlay_ok_ = false;
  bool display_up_ = false;
  bool three_d_ = false;
  bool three_d_ok_ = false;     // the 3D managers started
  bool clean_ = true;
};

}  // namespace hardware::vmw_svga
