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
// then the engines (AmdPolarisEngines: 7.2 to 7.4.8, 13.2, 15). It offers the sensor probe (IGpuProbe) once identified.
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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisEarly.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisEngines.hpp"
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

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  // Discrete parts through the SMC; -1 on APUs (the document gives no SMU 8 temperature register: status file, open gaps).
  int32_t temperature_millicelsius() override;

  const DeviceFacts& facts() const { return facts_; }
  AmdPolarisAccess* access() { return access_ ? access_.get() : nullptr; }
  AmdPolarisEngines* engines() { return engines_ ? engines_.get() : nullptr; }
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
  DeviceFacts facts_;
  GfxConfig gfx_;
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
