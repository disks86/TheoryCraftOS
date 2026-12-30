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

// The running GPU behind the driver instance (docs/Hardware/AMD/R600R700.md 7.1, 7.2, 13, 15.7, 17; contract
// docs/Hardware/DriverArchitecture.md 3.10, 4.5): everything the instance builds once the display stack has opened the card's ATOM
// BIOS, from the same interpreter and image.
//
//   - The board of the sequence driver: the post (7.1 step 2, 7.2 resume) is the ATOM asic_init command table on that interpreter;
//     the PCI control of the configuration reset (15.3) writes the function's configuration space; the upstream link's 5 GT/s
//     support (15.4) is read from the bridge above the function (its PCI Express Link Capabilities).
//   - The BIOS facts (FirmwareInfo): the crystal and the PLL reference clocks, the boot engine and memory clocks, the boot VDDC, the
//     firmware capability word; on RS780/RS880 IntegratedSystemInfo for the DPM engine (Dpm 6.1).
//   - Power management (15.7): the PowerPlay table parsed into an AmdR600PowerTable (Dpm 2) with the boot values and the ATOM VDDC
//     maximum, AmdR600AtomDpmBios over the interpreter, and the AmdR600PowerManager the sequence driver runs.
//   - UVD (13.1): AmdR600UvdEngine with the chip's UPLL (AmdR600UvdClocks over the SPLL reference), HDMI audio (12.3), then the
//     sequence driver AmdR600Asic, initialised.
//   - The kernel's decoding sessions (13.2): the ring-3 submissions behind a gate, AmdR600VideoEngine over BAR 0, and the
//     IVideoCodecDevice (AmdR600VideoCodec), offered while UVD runs.
//   - The section 17 state (AmdR600InfoState) over the sequence driver and the power manager; set_crtc_objects() hands it the mode
//     setter once the screen exists.
//
// Power transitions (7.2) and the decoding sessions. Before the sequence driver suspends, recovers or stops, the gate is closed: a
// stream check or a client close in progress finishes, new ones answer "not running" (the decoders turn that into a failed picture).
// After the block stopped, the submissions forget every session (the firmware lost them) and the engine frees what it quarantined; the
// gate opens again once the sequence driver runs. A session open across a suspend therefore fails its next picture and is reopened
// by its owner; the contract's owner of the sessions closes them before stop().
//
// Threads: start, stop, suspend, resume and recover come from the instance's one thread. handle_interrupt() runs in interrupt context
// (no lock); poll() is the thread half (any thread). The gated calls come from the decoding sessions on any thread.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Asic.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Audio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DpmBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Info.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Pm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600PowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600UvdCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600VideoCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600VideoEngine.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_r600 {

// The FirmwareInfo facts the run-time pieces take (10 kHz units, mV). All 0 without a BIOS.
struct AmdR600BiosFacts {
  uint32_t crystal_10khz = 0;          // usReferenceClock: the crystal and the engine PLL reference (15.5)
  uint32_t mclk_reference_10khz = 0;   // usMemoryReferenceClock, or the crystal where the revision has none (1.x)
  uint32_t boot_sclk_10khz = 0, boot_mclk_10khz = 0;
  uint16_t boot_vddc_mv = 0;
  uint32_t capability = 0;             // usFirmwareCapability
};
// Reads them from `image`. False when the image has no FirmwareInfo the AtomBios unit reads (`*out` then all 0).
[[nodiscard]] bool read_bios_facts(const amd_atom::AmdAtomImage& image, AmdR600BiosFacts* out);

// PCI Express (PCIe base specification 7.5.3): the capability's Link Capabilities register and its Max Link Speed field, and Link
// Capabilities 2 with its Supported Link Speeds vector (bit 1: 5.0 GT/s). Configuration header type 1 is a bridge; its secondary bus
// number is byte 1 of the dword at 0x18.
inline constexpr uint16_t kPcieLinkCapabilities = 0x0C, kPcieLinkCapabilities2 = 0x2C;
inline constexpr uint16_t kPciHeaderType = 0x0C, kPciBridgeBuses = 0x18, kPciCommand = 0x04;
inline constexpr uint32_t kPciCommandBusMaster = 1u << 2;
// 15.4: whether the port above `function` (the bridge whose secondary bus is the function's bus) runs 5 GT/s links. False when no
// bridge is found or it is not PCI Express.
[[nodiscard]] bool upstream_supports_5gt(const IPciBus& pci, PciAddress function);

// The PCI side of the configuration reset over the function's configuration space.
class AmdR600PciFunction final : public IAmdR600PciControl {
 public:
  AmdR600PciFunction(const IPciBus& pci, PciAddress address) : pci_(pci), address_(address) {}
  [[nodiscard]] bool config_write32(uint32_t offset, uint32_t value) override;
  void set_bus_master(bool on) override;

 private:
  const IPciBus& pci_;
  PciAddress address_;
};

struct AmdR600RuntimeInputs {
  AmdR600Mmio* mmio = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::ITimeSource* time = nullptr;
  driver::IRegisterSpace* vram = nullptr;       // BAR 0 from its start, `visible_bytes` long
  uint64_t visible_bytes = 0;                   // the CPU-visible VRAM (9.1: BAR 0 capped at the VRAM size)
  driver::IFirmwareSource* firmware = nullptr;  // null: no microcode (mode setting only)
  // The card's ATOM BIOS (AmdR600DisplayStack::open). Null: no post, no DPM, no UVD clocks (no SPLL reference).
  amd_atom::AmdAtomInterpreter* interpreter = nullptr;
  const amd_atom::AmdAtomImage* image = nullptr;
  const IPciBus* pci = nullptr;                 // null: no configuration reset, the link is taken as 2.5 GT/s
  PciAddress address{};
  bool msi = false;                             // the interrupt is message-signalled
  AmdR600DpmOption dpm = AmdR600DpmOption::Auto;
  // The UVD clocks. Null: the chip's UPLL (AmdR600UvdClocks over the BIOS SPLL reference).
  IAmdR600UvdClocks* uvd_clocks = nullptr;
  amd_radeon::IAmdRadeonIrqEvents* events = nullptr;
  uint64_t gtt_bytes = kDefaultGttBytes;
};

enum class AmdR600RuntimeStatus : uint8_t {
  Ok,           // the sequence driver runs (accelerated or not: AmdR600Asic::accelerated())
  BadInputs,
  NoMemory,
  AsicFailed,   // AmdR600Asic::init() failed (asic_status() says why); nothing is left running
};
const char* runtime_status_name(AmdR600RuntimeStatus status);

class AmdR600Runtime {
 public:
  AmdR600Runtime() = default;
  ~AmdR600Runtime();
  AmdR600Runtime(const AmdR600Runtime&) = delete;
  AmdR600Runtime& operator=(const AmdR600Runtime&) = delete;

  // Builds every piece and runs AmdR600Asic::init(). On a failure everything is released again.
  [[nodiscard]] AmdR600RuntimeStatus start(const AmdR600RuntimeInputs& in);
  // 7.7 with the sessions' memory freed after the engine stopped. Safe to call twice.
  void stop();
  // 7.2 suspend order and resume, 15.1-15.3 recovery, with the gate around them (above).
  [[nodiscard]] AmdR600AsicStatus suspend();
  [[nodiscard]] AmdR600AsicStatus resume();
  [[nodiscard]] AmdR600AsicStatus recover();

  // The fast interrupt routine: whether the IH ring held records. Interrupt context, no lock.
  bool handle_interrupt() { return asic_ && asic_->handle_interrupt() != 0; }
  // The thread half: fences, the deferred events, the UVD idle check. Returns whether the UVD clocks are still up (the caller looks
  // again later).
  bool poll();

  bool running() const { return asic_ && asic_->running(); }
  AmdR600Asic* asic() { return asic_.get(); }
  // The HDMI blocks (12.3) while the runtime runs (the mode setter routes them).
  AmdR600Audio* audio() { return audio_.get(); }
  AmdR600AsicStatus asic_status() const { return asic_status_; }
  AmdR600PowerManager* power() { return power_.get(); }
  const AmdR600PowerTable* power_table() const { return table_ok_ ? table_.get() : nullptr; }
  AmdR600PowerStatus power_table_status() const { return table_status_; }
  const AmdR600BiosFacts& bios() const { return bios_; }
  AmdR600InfoState* info() { return info_.get(); }
  // The IVideoCodecDevice while UVD runs (13.2 "Availability"); null otherwise.
  IVideoCodecDevice* video_codec();
  AmdR600VideoEngine* video_engine() { return engine_.get(); }
  IAmdR600UvdSubmissions* submissions();
  // Section 17 CRTC_FROM_ID: the mode setter of the screen, or null while there is none.
  void set_crtc_objects(IAmdR600CrtcObjects* crtcs) {
    if (info_) info_->set_crtc_objects(crtcs);
  }
  bool gate_open() const;

 private:
  class Board;
  class Gate;
  [[nodiscard]] AmdR600RuntimeStatus fail(AmdR600RuntimeStatus status);
  void build_power(const AmdR600RuntimeInputs& in);
  // Closes the gate (waits out the call in progress); after_stop() tells the submissions and frees the quarantine.
  void close_gate();
  void after_stop();
  void open_gate();
  void release();

  allocators::IAllocator* allocator_ = nullptr;
  AmdR600BiosFacts bios_;
  UniquePointer<Board> board_;
  UniquePointer<AmdR600PciFunction> pci_;
  UniquePointer<IAmdR600UvdClocks> uvd_clocks_;
  UniquePointer<IAmdR600UvdBlock> uvd_;
  UniquePointer<AmdR600Audio> audio_;
  UniquePointer<amd_atom::AmdAtomPowerPlay> powerplay_;
  UniquePointer<AmdR600PowerTable> table_;
  UniquePointer<AmdR600AtomDpmBios> dpm_bios_;
  UniquePointer<AmdR600PowerManager> power_;
  UniquePointer<AmdR600Asic> asic_;
  UniquePointer<IAmdR600UvdSubmissions> submissions_;
  UniquePointer<Gate> gate_;
  UniquePointer<AmdR600VideoEngine> engine_;
  UniquePointer<AmdR600VideoCodec> codec_;
  UniquePointer<AmdR600InfoState> info_;
  AmdR600AsicStatus asic_status_ = AmdR600AsicStatus::NotRunning;
  AmdR600PowerStatus table_status_ = AmdR600PowerStatus::NoStates;
  bool table_ok_ = false;
};

}  // namespace hardware::amd_r600
