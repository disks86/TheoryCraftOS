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

// The PCI configuration of an amdgpu function (docs/Hardware/AMD/AmdgpuCore.md 4.1, 4.3, 15.3) through the shared PCI layer (IPciBus):
//
//   - memory decoding and bus mastering, enabled before the IH ring and the engines start and cleared around a full reset;
//   - the AtomicOp request to the root port: the PCIe topology from the GPU up to its root port is walked, and AtomicOp requests are
//     enabled in the GPU's DEVCTL2 only when every port on the way passes them on and the root port completes 32-bit and 64-bit ones;
//   - the GPU's own DEVCAP2 completer bits, which decide the CPU link's NO_ATOMICS flags in the compute topology (A7);
//   - the frame-buffer BAR resize "up to the VRAM size" through the Resizable BAR extended capability;
//   - saving and restoring the configuration space around a MODE1 reset.
//
// The register offsets are those of the PCI and PCI Express base specifications. The function never moves a BAR: the shared PCI layer has no
// allocator of bus address space (see the status file), so a larger frame-buffer BAR is set only where it fits at its current address.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

namespace pcicfg {
inline constexpr uint16_t kVendor = 0x00;
inline constexpr uint16_t kCommand = 0x04;          // command in bits 15:0, status (write-one-to-clear) in bits 31:16
inline constexpr uint16_t kHeaderDword = 0x0C;      // cache line, latency timer, header type (bits 22:16), BIST (bits 31:24)
inline constexpr uint16_t kBar0 = 0x10;
inline constexpr uint16_t kBridgeBuses = 0x18;      // primary 7:0, secondary 15:8, subordinate 23:16
inline constexpr uint16_t kBridgeMemory = 0x20;     // non-prefetchable window: base 15:4 and limit 31:20 give address bits 31:20
inline constexpr uint16_t kBridgePrefetch = 0x24;   // prefetchable window, bits 3:0 = 1 for a 64-bit window
inline constexpr uint16_t kBridgePrefetchBaseHigh = 0x28;
inline constexpr uint16_t kBridgePrefetchLimitHigh = 0x2C;
inline constexpr uint16_t kSubsystem = 0x2C;        // type 0: subsystem vendor 15:0, subsystem 31:16
inline constexpr uint32_t kCommandMemory = 1u << 1;
inline constexpr uint32_t kCommandMaster = 1u << 2;
inline constexpr uint32_t kCommandIo = 1u << 0;
inline constexpr uint32_t kBistStart = 1u << 30;    // BIST "start" in the header dword (never written back as 1)

inline constexpr uint8_t kCapPm = 0x01;
inline constexpr uint8_t kCapPcie = 0x10;
inline constexpr uint16_t kExtCapRebar = 0x0015;
inline constexpr uint16_t kExtCapStart = 0x100;
inline constexpr uint16_t kConfigBytes = 0x1000;

// PCI Express capability (offsets from the capability).
inline constexpr uint16_t kPcieFlags = 0x00;        // capability ID 7:0, next 15:8, version 19:16, device/port type 23:20
inline constexpr uint16_t kPcieDevCtl = 0x08;
inline constexpr uint16_t kPcieLnkCtl = 0x10;
inline constexpr uint16_t kPcieSltCtl = 0x18;
inline constexpr uint16_t kPcieRtSta = 0x20;
inline constexpr uint16_t kPcieDevCap2 = 0x24;
inline constexpr uint16_t kPcieDevCtl2 = 0x28;
inline constexpr uint16_t kPcieLnkCtl2 = 0x30;
inline constexpr uint16_t kPcieV1Bytes = 0x24;      // a version 1 capability ends before DEVCAP2
inline constexpr uint16_t kPcieV2Bytes = 0x3C;
inline constexpr uint32_t kDevCap2AtomicRouting = 1u << 6;
inline constexpr uint32_t kDevCap2Completer32 = 1u << 7;
inline constexpr uint32_t kDevCap2Completer64 = 1u << 8;
inline constexpr uint32_t kDevCtl2AtomicRequester = 1u << 6;
inline constexpr uint32_t kDevCtl2AtomicEgressBlocking = 1u << 7;
inline constexpr uint32_t kPmcsrPmeStatus = 1u << 15;

enum class PortType : uint8_t {
  kEndpoint = 0, kLegacyEndpoint = 1, kRootPort = 4, kSwitchUpstream = 5, kSwitchDownstream = 6, kPcieToPci = 7, kPciToPcie = 8,
  kRootComplexEndpoint = 9, kRootComplexEventCollector = 10,
};

// Resizable BAR capability: entry k at +4 + 8k (sizes 1 MiB << (bit - 4) in bits 31:4) and +8 + 8k (control: BAR index 2:0, number of
// resizable BARs 7:5 in entry 0, size 13:8, sizes from 256 TiB up in bits 31:16).
inline constexpr uint32_t kRebarMaxEntries = 6;
inline constexpr uint32_t kRebarMaxSizeIndex = 43;  // 8 EiB
}  // namespace pcicfg

enum class PciStatus : uint8_t {
  kOk,
  kDeviceGone,            // the function answers all-ones
  kVerifyFailed,          // a value written did not read back
  kNotPcie,               // no PCI Express capability (or one too old for DEVCAP2/DEVCTL2)
  kNotEndpoint,           // AtomicOp requests are enabled for endpoints only
  kNoRootPort,            // the walk up the topology ended without reaching a root port
  kNoRouting,             // a switch downstream port on the way does not route AtomicOps
  kEgressBlocked,         // a switch upstream port on the way blocks AtomicOp egress
  kNoCompleter,           // the root port does not complete both 32-bit and 64-bit AtomicOps
  kNotAllowed,            // the request does not apply (a VF, a CPU-attached XGMI part)
  kNoRebar,               // no Resizable BAR capability, or none for BAR 0
  kNotNeeded,             // the BAR is already at least the VRAM size (or no larger size is offered)
  kNoRoom,                // the larger BAR does not fit at its current address
  kNotSaved,              // restore without a saved state
};
const char* pci_status_name(PciStatus status);

struct AtomicsCompleter {
  bool completer32 = false;
  bool completer64 = false;
};

// What decides the frame-buffer BAR resize (4.1). The size asked for is the smallest power of two of at least the VRAM size, limited to the
// largest the function offers; a VF, a GPU attached to the CPU over XGMI, a BAR already as large as VRAM and the Dell G5 SE (device 0x731F
// with subsystem vendor 0x1028) when runtime power management is on are left alone.
struct BarResizeRequest {
  uint64_t vram_bytes = 0;
  bool virtual_function = false;
  bool xgmi_cpu_attached = false;
  bool runtime_pm = false;
  bool enabled = true;            // the "rebar" module option
};
struct BarResizeResult {
  PciStatus status = PciStatus::kOk;
  uint64_t old_bytes = 0;
  uint64_t new_bytes = 0;         // the BAR's size afterwards (old_bytes when nothing changed)
  uint64_t base = 0;
};

// The size index (0 = 1 MiB) of the smallest Resizable BAR size of at least `bytes`, or empty when `bytes` is 0 or above 8 EiB.
[[nodiscard]] Optional<uint32_t> rebar_size_index(uint64_t bytes);
constexpr uint64_t rebar_size_bytes(uint32_t index) { return (1ull << 20) << index; }

class AmdCorePciFunction {
 public:
  AmdCorePciFunction(const IPciBus& bus, PciAddress address) : bus_(bus), address_(address) {}

  PciAddress address() const { return address_; }
  [[nodiscard]] bool present() const;

  // 4.3: memory decoding and bus mastering on (read back), status bits left alone.
  [[nodiscard]] PciStatus enable_device();
  [[nodiscard]] PciStatus set_memory_decode(bool enabled);
  [[nodiscard]] PciStatus set_bus_master(bool enabled);
  bool bus_master() const;

  // The offset of the PCI Express capability, 0 when there is none; the function's device/port type.
  uint16_t pcie_capability() const;
  [[nodiscard]] Optional<pcicfg::PortType> port_type() const;
  // An extended capability (offset 0x100 and up) by ID, 0 when absent or when the extended space cannot be read.
  uint16_t extended_capability(uint16_t id) const;

  // The GPU's DEVCAP2 AtomicOp completer bits (both false without a version 2 PCI Express capability).
  AtomicsCompleter completers() const;
  // 4.3: request AtomicOp completion from the root port. Enables the AtomicOp requester in DEVCTL2 when the path allows it; otherwise the
  // reason. Nothing is written on failure.
  [[nodiscard]] PciStatus enable_atomics_to_root();
  bool atomics_requester_enabled() const;

  // 4.1: BAR 0 resized in place (the base unchanged) with memory decoding off around the change.
  [[nodiscard]] BarResizeResult resize_frame_buffer_bar(const BarResizeRequest& request);
  // The current size of BAR 0 from the Resizable BAR control, or empty without the capability.
  [[nodiscard]] Optional<uint64_t> rebar_size() const;

  // 15.3: save and restore the configuration space (the 256-byte header and capability area and the Resizable BAR controls).
  [[nodiscard]] bool save_config();
  [[nodiscard]] PciStatus restore_config();
  bool has_saved_config() const { return saved_; }

 private:
  struct Bridge {
    PciAddress address{};
    pcicfg::PortType type = pcicfg::PortType::kEndpoint;
    uint16_t pcie = 0;
  };
  uint32_t read(uint16_t offset) const { return bus_.read32(address_, offset); }
  void write(uint16_t offset, uint32_t value) const { bus_.write32(address_, offset, value); }
  uint32_t read_at(PciAddress at, uint16_t offset) const { return bus_.read32(at, offset); }
  [[nodiscard]] bool set_command_bits(uint32_t bits, bool enabled);
  [[nodiscard]] Optional<PciAddress> parent_bridge(PciAddress child) const;
  uint16_t rebar_control_offset(uint32_t bar) const;
  [[nodiscard]] bool fits_in_place(uint64_t base, uint64_t old_bytes, uint64_t new_bytes) const;
  // Writes `saved` back where the function's current value differs; the status halves of the registers listed are written as zero.
  void restore_dword(uint16_t offset, uint32_t saved, uint32_t keep_mask);

  const IPciBus& bus_;
  PciAddress address_;
  bool saved_ = false;
  uint32_t saved_space_[64] = {};
  uint32_t saved_rebar_[pcicfg::kRebarMaxEntries] = {};
  uint16_t saved_rebar_offset_[pcicfg::kRebarMaxEntries] = {};
  uint32_t saved_rebar_count_ = 0;
};

}  // namespace hardware::amd_core
