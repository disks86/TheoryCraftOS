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

// The driver instance of a 965/G4X/Ironlake graphics device (docs/Hardware/Intel/Gen4Gen5.md sections 4, 7, 18.1; DriverArchitecture.md
// 3.14): looks the device up in the table, confirms the host bridge, sizes and maps BAR 0, reads the aperture from MSAC, switches on memory
// decoding and bus mastering, claims the function's DMA, and runs IntelGen4Core. start(), stop(), suspend() and resume() follow
// IDriverInstance.
//
// Interrupts: 965 and G4X use legacy INTx (section 4), which the x86-64 driver layer does not deliver to units; Ironlake would use MSI, whose
// message address the driver layer does not give out yet (integration requests R3 and R4 in the status file). The instance therefore polls:
// IntelGen4Core's waits run the interrupt work themselves, and INTx assertion is switched off in the command register (bit 10) so that a
// shared level-triggered line is not left asserted.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Core.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mpeg2Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4PciConfig.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen4 {

inline constexpr uint16_t kPciCommandIntxDisable = 1u << 10;

class IntelGen4Instance;

// The identification and sensor view of a bound instance (DriverArchitecture.md 4.1), offered through probe() while the unit has no
// display of its own (H1): the chip's table name, the instance's status, the stolen memory as the GPU's memory (an integrated GPU has no
// memory on a card; stolen memory is what is set aside for it, 5.6/7.2), and on Ironlake the MCH temperature of 15.4. It keeps no device
// state of its own: start() and resume() only report whether the instance's core runs (the instance itself brings the device up).
class IntelGen4Probe final : public IGpuProbe {
 public:
  explicit IntelGen4Probe(IntelGen4Instance& owner) : owner_(owner) {}
  ~IntelGen4Probe() = default;
  IntelGen4Probe(const IntelGen4Probe&) = delete;
  IntelGen4Probe& operator=(const IntelGen4Probe&) = delete;

  const char* name() const override;
  const char* status() const override;
  [[nodiscard]] bool start() override;
  [[nodiscard]] bool resume() override;
  uint64_t vram_bytes() const override;
  // Thousandths of a degree from the Ironlake MCH sensor (15.4); -1 on 965/G4X (no sensor interface, 15.5), before the energy monitor
  // is up, or when the sensor does not answer.
  int32_t temperature_millicelsius() override;

 private:
  IntelGen4Instance& owner_;
};

class IntelGen4Instance final : public driver::IDriverInstance, private IIntelGen4FlushPageMapper {
 public:
  explicit IntelGen4Instance(const driver::DriverBindContext& context);
  ~IntelGen4Instance() { stop(); }
  IntelGen4Instance(const IntelGen4Instance&) = delete;
  IntelGen4Instance& operator=(const IntelGen4Instance&) = delete;

  const char* name() const override { return row_ ? row_->name : "Intel 965/G4X/Ironlake graphics"; }
  const char* status() const override { return status_; }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  // No display of its own yet (H1), so the pool shows the GPU through this probe.
  IGpuProbe* probe() override { return &probe_; }
  // MPEG-2 decoding on the media pipeline (965GM, G4X, Ironlake; I1c) while the core runs; null on the 965G and when stopped.
  IVideoCodecDevice* video_codec() override { return video_.get(); }

  // The running core (null before start() and after stop()), for the layers the unit adds on top and for tests.
  IntelGen4Core* core() { return core_.get(); }
  const IntelGen4Core* core() const { return core_.get(); }
  uint64_t aperture_bytes() const { return aperture_bytes_; }

 private:
  driver::IRegisterSpace* map_flush_page(uint64_t bus) override;
  [[nodiscard]] bool fail(const char* status);
  void enable_command();
  void restore_command();

  driver::DriverBindContext context_;
  const DeviceRow* row_ = nullptr;
  const char* status_ = "not started";
  IntelGen4PciConfigSpace bridge_config_, device_config_;
  driver::MmioRegisterSpace mmio_storage_, flush_storage_;
  driver::IRegisterSpace* mmio_ = nullptr;
  uint64_t aperture_bytes_ = 0;
  uint16_t saved_command_ = 0;
  bool command_changed_ = false;
  bool dma_claimed_ = false;
  UniquePointer<IntelGen4Core> core_;
  UniquePointer<IntelGen4VideoCodecDevice> video_;   // destroyed before the core (its sessions then find no engine)
  IntelGen4Probe probe_{*this};
};

// The PCI matches of the device table (15 device IDs, class 0x03), for the registration and its tests.
ArrayView<const driver::PciMatch> intel_gen4_pci_matches();
// The status text of a failed core start at `step`.
const char* intel_gen4_start_failure(CoreStep step);
void register_intel_gen4(driver::DriverRegistry& registry);

}  // namespace hardware::intel_gen4
