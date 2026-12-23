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

// The PCI side of a VMware SVGA function (Svga.md 4, 7.1 step 1, 7.2), for VmwSvgaRegistration.cpp:
//
//   VmwSvgaPciBars       the BAR layout of the two personalities: SVGA II BAR0 I/O ports, BAR1 VRAM, BAR2 FIFO; SVGA3 BAR0 register MMIO, BAR2 VRAM.
//                        decode() reads them from configuration space; enable() switches on I/O (SVGA II) and memory decoding and bus mastering (the
//                        device reads command buffers, GMR and MOB pages by DMA), restore() puts the command register back as it was found.
//   VmwSvgaPciWindows    IVmwSvgaWindows over the register mapper: the FIFO mapped write-back where the mapper can (Linux maps it cacheable: on x86 the host
//                        reads it as plain memory), else as registers; VRAM mapped and its writes combined.
//   VmwSvgaPciMessages   IVmwSvgaMessageTarget: MSI-X entry 0 if the function has the capability, else MSI, delivering the vector to the boot core. Only
//                        the x86-64 kernel delivers message interrupts (DriverArchitecture.md 12): elsewhere program_message() is false and the unit polls.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFifoMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisterFile.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Utility/ArrayView.hpp"
#if defined(__x86_64__)
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Bus/Pci/PciMsix.hpp"
#endif

namespace hardware::vmw_svga {

inline constexpr uint16_t kPciCommand = 0x04;
inline constexpr uint16_t kPciBar0 = 0x10;
inline constexpr uint32_t kPciCommandIo = 1u << 0, kPciCommandMemory = 1u << 1, kPciCommandBusMaster = 1u << 2;
// The SVGA3 register window: SVGA_REG_TOP words, mapped as one page.
inline constexpr uint64_t kSvga3RegisterBytes = 4096;

enum class PciBarStatus : uint8_t {
  Ok,
  NotPci,        // not 15AD:0405 or 15AD:0406
  NoRegisters,   // BAR0 is not of the personality's kind, or not assigned
  NoVram,        // the VRAM BAR is not assigned
};
const char* pci_bar_status_name(PciBarStatus status);

struct VmwSvgaPciBars {
  Personality personality = Personality::Svga2;
  uint64_t registers = 0;   // SVGA II: the I/O port base; SVGA3: the MMIO base
  uint64_t vram = 0;
  uint64_t fifo = 0;        // SVGA II only (0: none assigned, the FIFO is then missing)

  [[nodiscard]] PciBarStatus decode(const IPciBus& bus, const PciDeviceInfo& function);
};

// The command register: saved by enable(), put back by restore().
class VmwSvgaPciCommand {
 public:
  VmwSvgaPciCommand(const IPciBus& bus, PciAddress function) : bus_(bus), function_(function) {}
  void enable(Personality personality);
  void restore();
  bool saved() const { return saved_; }

 private:
  const IPciBus& bus_;
  PciAddress function_;
  uint32_t command_ = 0;
  bool saved_ = false;
};

class VmwSvgaPciWindows final : public IVmwSvgaWindows {
 public:
  VmwSvgaPciWindows() = default;
  VmwSvgaPciWindows(IRegisterMapper* mapper, uint64_t fifo_physical, uint64_t vram_physical)
      : mapper_(mapper), fifo_physical_(fifo_physical), vram_physical_(vram_physical) {}
  IVmwSvgaFifoMemory* map_fifo(uint32_t bytes) override;
  ByteView map_vram(uint32_t bytes) override;

 private:
  IRegisterMapper* mapper_ = nullptr;
  uint64_t fifo_physical_ = 0, vram_physical_ = 0;
  VmwSvgaMappedFifo fifo_;
  MmioRegion vram_;
};

class VmwSvgaPciMessages final : public IVmwSvgaMessageTarget {
 public:
  // `destination`: the local APIC id the message goes to.
  VmwSvgaPciMessages(const IPciBus& bus, IRegisterMapper& mapper, PciAddress function, uint64_t destination);
  ~VmwSvgaPciMessages() { clear_message(); }
  VmwSvgaPciMessages(const VmwSvgaPciMessages&) = delete;
  VmwSvgaPciMessages& operator=(const VmwSvgaPciMessages&) = delete;

  [[nodiscard]] bool program_message(uint32_t vector) override;
  void clear_message() override;
  // Which capability carries the message now: 0 none, 1 MSI, 2 MSI-X.
  uint32_t kind() const { return kind_; }

 private:
  PciAddress function_;
  uint64_t destination_;
  uint32_t kind_ = 0;
#if defined(__x86_64__)
  PciMsix msix_;
  PciMsi msi_;
#endif
};

}  // namespace hardware::vmw_svga
