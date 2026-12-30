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
// One GFX8 GPU (docs/Hardware/AMD/VolcanicIslandsPolaris.md), brought up in the order of section 18: identification (1, 4), the
// firmware files (8.1; read before anything is written, so a machine without them is left as the firmware set it up), the video BIOS
// (7.0 step 2) with the "needs reset on init" decision (7.0 step 3) and the whole-device reset (15.6), the posting through ASIC_Init and the
// Polaris 10 regulator writes (16.1), the common block (7.1) with ASPM (15.5), bus mastering and the interrupt line (4: MSI, else polling),
// then the engines (AmdPolarisEngines: 7.2 to 7.4.8, 13.2, 15) and the display engine (AmdPolarisDisplayEngine: section 12 through
// DisplayCore 7.1, started after the engines; a display that cannot start leaves the GPU running headless, its result in
// display_status()). It offers the sensor probe (IGpuProbe) once identified.
//
// Threads: start, stop, suspend and resume run in the host's thread. The interrupt line's fast routine only asks the IH whether entries
// are pending and signals the deferred work, whose thread processes them (AmdPolarisEngines::process_interrupts); without a thread or a
// line poll() does the same.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDisplayEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisEarly.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_polaris {

// What start() learned.
struct DeviceFacts {
  Identity identity;
  uint32_t rev_id = 0;              // 1.3 silicon revision
  uint32_t external_revision = 0;
  Variants variants;
  uint64_t vram_bytes = 0;
  VramType vram_type = VramType::Unknown;
  uint32_t vram_width_bits = 0;
  FbRange fb;
  ResetReason reset_reason = ResetReason::None;   // 7.0 step 3
  bool posted_by_driver = false;                  // ASIC_Init ran
};

// The SMU 7 temperature (FirmwarePspSmu.md 15.4): CG_MULT_THERMAL_STATUS.CTF_TEMP (bits 17:9) in degrees C.
int32_t smu7_temperature_millicelsius(uint32_t cg_mult_thermal_status);

// The CPU window onto VRAM the unit maps (BAR 0 has no size in IPciBus: status file, request R2), and the doorbell window (slots 0..0x3FF).
inline constexpr uint64_t kVramWindowMaxBytes = 256ull << 20;
inline constexpr uint64_t kDoorbellWindowBytes = 0x400 * kDoorbellBytes;
inline constexpr uint64_t kMsiAddressBase = 0xFEE00000ull;   // x86 message address; destination APIC ID in bits 19:12
inline constexpr uint64_t kMsiMaxDestination = 0xFF;
inline constexpr uint32_t kPciCommandMemory = 1u << 1;

struct DeviceOptions {
  bool engines = true;                  // false: identification and the probe only (the device is left as the firmware set it up)
  bool aspm = true;                     // 7.1 step 2: "only if the platform allows ASPM"
  bool interrupts = true;               // false: the IH is polled
  bool graphics = true;                 // the 3D device over the graphics ring (graphics_device(); not on AArch64)
  Optional<uint64_t> msi_destination;   // the APIC ID messages go to (default: core 0's)
  EngineConfig engine;                  // the parts of the engine configuration the device does not fill in (num_kcq, gating, ...)
};

class AmdPolarisDevice final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit AmdPolarisDevice(const driver::DriverBindContext& context);
  ~AmdPolarisDevice() { stop(); }
  AmdPolarisDevice(const AmdPolarisDevice&) = delete;
  AmdPolarisDevice& operator=(const AmdPolarisDevice&) = delete;

  // Before start().
  void set_options(const DeviceOptions& options) { options_ = options; }

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_; }
  bool start() override;
  void stop() override;
  bool suspend() override;
  bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }
  // The screen (AmdPolarisScreen) once the display engine runs and a connected monitor lit (null when headless: no monitor at the
  // start, no display engine, or an SR-IOV virtual function).
  IGraphicsProcessingUnit* display() override { return started_ && screen_ ? screen_.get() : nullptr; }
#if defined(AMD_POLARIS_GRAPHICS_DEVICE)
  // The 3D device once the engines run (null without them, with DeviceOptions::graphics false, or when it did not initialise).
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
#endif

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  // Discrete parts through the SMC; -1 on APUs (the document gives no SMU 8 temperature register: status file, open gaps).
  int32_t temperature_millicelsius() override;

  const DeviceFacts& facts() const { return facts_; }
  AmdPolarisAccess* access() { return access_ ? access_.get() : nullptr; }
  AmdPolarisEngines* engines() { return engines_ ? engines_.get() : nullptr; }
  // The display engine once the engines run (null before, and on Topaz); started() says whether it came up, display_status() why not.
  AmdPolarisDisplayEngine* display_engine() { return display_ ? display_.get() : nullptr; }
  DisplayEngineStatus display_status() const { return display_status_; }
  // The display interrupts after the device's own handling: hot-plug and HPD RX are acknowledged and re-armed by the display engine
  // first (`connected` is the debounced sense of a hot-plug, false otherwise); CRTC interrupts are passed on as they are. Called in the
  // interrupt thread. Set before start().
  void set_display_listener(void (*routine)(void* context, const DisplayInterrupt& interrupt, bool connected), void* context) {
    display_listener_ = routine;
    display_listener_context_ = context;
  }
  bool interrupt_attached() const { return line_attached_; }
  // Processes the interrupt ring (the deferred work's routine; call it from a wait loop when no thread or line exists).
  uint32_t poll();

 private:
  [[nodiscard]] bool fail(const char* status);
  [[nodiscard]] bool read_facts();
  [[nodiscard]] bool bring_up(bool resume);
  [[nodiscard]] bool reset_and_post(bool resume);
  [[nodiscard]] bool whole_device_reset();
  void set_bus_master(bool on);
  void attach_interrupt();
  void detach_interrupt();
  void release();
  void publish(bool running);
  void start_display(bool resume);
  void start_graphics();
  void start_screen();
  static void on_display_interrupt(void* context, const DisplayInterrupt& interrupt);
  static bool on_interrupt(void* context);
  static void on_work(void* context);

  driver::DriverBindContext context_;
  DeviceOptions options_;
  const char* status_ = "not started";
  FixedString<64> name_;
  FixedString<96> status_text_;
  bool started_ = false;
  driver::MmioRegisterSpace mmio_storage_, vram_storage_, doorbell_storage_;
  driver::IRegisterSpace* bar_ = nullptr;
  driver::IRegisterSpace* vram_ = nullptr;
  driver::IRegisterSpace* doorbells_ = nullptr;
  UniquePointer<AmdPolarisAccess> access_;
  UniquePointer<AmdPolarisBios> bios_;
  UniquePointer<AmdPolarisEngines> engines_;
  UniquePointer<AmdPolarisDisplayVbios> display_vbios_;
  UniquePointer<AmdPolarisDisplayEngine> display_;
  UniquePointer<AmdPolarisScreen> screen_;
#if defined(AMD_POLARIS_GRAPHICS_DEVICE)
  UniquePointer<AmdPolarisDeviceQueue> graphics_queue_;
  UniquePointer<AmdPolarisGraphicsDevice> graphics_;
#endif
  DisplayEngineStatus display_status_ = DisplayEngineStatus::NotStarted;
  void (*display_listener_)(void*, const DisplayInterrupt&, bool) = nullptr;
  void* display_listener_context_ = nullptr;
  DeviceFacts facts_;
  GfxConfig gfx_;
  uint64_t kernel_vram_offset_ = 0;   // where the unit's own VRAM block starts (the scan-out area ends there)
  uint64_t vram_bus_base_ = 0;        // the VRAM window on the bus (BAR 0, or the APU carve-out)
  uint32_t saved_command_ = 0;
  bool command_saved_ = false;
  Optional<PciMsi> msi_;
  uint32_t line_ = 0;
  bool line_attached_ = false;
  driver::DeferredWork work_;
  AmdPolarisEngines* engines_published_ = nullptr;   // what the fast routine and poll() see: set only while the engines run
};

UniquePointer<driver::IDriverInstance> create_amd_polaris(const driver::DriverBindContext& context);
void register_amd_polaris(driver::DriverRegistry& registry);

}  // namespace hardware::amd_polaris
