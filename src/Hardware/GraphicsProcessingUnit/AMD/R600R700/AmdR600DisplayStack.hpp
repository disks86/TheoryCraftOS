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

// The display stack of an R600/R700 (docs/Hardware/AMD/R600R700.md 7.1 steps 1 and 2, 12, 18 step 5; DriverArchitecture.md 3.14):
// the video BIOS (RadeonKmsCore 7.2), the ATOM image and interpreter (AtomBios.md), the post when the card is not posted (7.3,
// AtomBios.md 7.6), the AUX transport of the DisplayPort outputs (ProcessAuxChannelTransaction on the same interpreter), the outputs,
// the mode setter and the screen.
//
// BIOS sources (IAmdRadeonBiosSources): the PCI expansion ROM (PCI 3.0 6.2.5.2: sized through the ROM BAR, enabled for the read and
// put back), the IGP aperture (the BIOS copy at the start of VRAM, read through the CPU view), and the legacy shadow at 0xC0000 on x86
// for the boot VGA device. The ACPI ATRM method and the VFCT table need an ACPI service the driver services do not offer: the status
// file lists it as an integration request; those sources answer false.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Atom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Dp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Kms.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Screen.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_r600 {

inline constexpr uint16_t kPciRomBar = 0x30;
inline constexpr uint32_t kPciRomEnable = 0x1;
inline constexpr uint32_t kPciRomAddressMask = 0xFFFFF800u;
inline constexpr uint64_t kMaxRomBytes = 1u << 20;          // the largest image read (ATOM images are 64 to 128 KiB)
inline constexpr uint64_t kLegacyShadow = 0xC0000, kLegacyShadowBytes = 128 * 1024;

// The PCI and mapping side of the BIOS sources.
class AmdR600BiosSources final : public amd_radeon::IAmdRadeonBiosSources {
 public:
  // `mapper` may be null (no expansion ROM or shadow read then). `aperture` is the CPU view of the start of VRAM (may be empty).
  AmdR600BiosSources(const IPciBus& pci, PciAddress address, IRegisterMapper* mapper, ConstByteView aperture, bool boot_vga)
      : pci_(pci), address_(address), mapper_(mapper), aperture_(aperture), boot_vga_(boot_vga) {}

  bool atrm(ByteBuffer&) override { return false; }   // no ACPI service in the driver services (status file)
  bool vfct(ByteBuffer&) override { return false; }   // the same
  bool expansion_rom(ByteBuffer& out) override;
  bool platform_rom(ByteBuffer& out) override;
  bool read_aperture(ByteView out) override;

  // The ROM BAR's size from the write-ones probe (0: no ROM BAR or not assigned).
  uint64_t rom_bar_bytes() const;

 private:
  bool copy_image(uint64_t physical, uint64_t length, ByteBuffer& out);

  const IPciBus& pci_;
  PciAddress address_;
  IRegisterMapper* mapper_;
  ConstByteView aperture_;
  bool boot_vga_;
};

// A mapped window (a ROM, the CPU-visible VRAM behind BAR 0) as bytes: for the CPU it reads and writes like memory (a ROM answers every
// byte read; BAR 0 decodes every access, write-combined where the platform can). Valid as long as the mapping is; the one place a
// mapped address becomes a pointer.
ByteView mapped_bytes(const MmioRegion& region);

// Copies an option-ROM image (0x55 0xAA, length byte 2 in 512-byte units) from `rom` into `out`. False when `rom` holds none.
[[nodiscard]] bool copy_rom_image(ConstByteView rom, ByteBuffer& out);

struct AmdR600DisplayInputs {
  AmdR600Mmio* mmio = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::ITimeSource* time = nullptr;
  const IPciBus* pci = nullptr;
  PciAddress address{};
  AmdR600BoardIds ids;
  amd_radeon::IAmdRadeonBiosSources* sources = nullptr;
  AmdR600ScreenMemory memory;
  const char* name = "AMD Radeon";
  AmdR600Audio* audio = nullptr;   // the HDMI blocks (null: HDMI sinks run in DVI mode)
};

enum class AmdR600DisplayStatus : uint8_t {
  Ok, BadInputs, NoMemory, NoBios, BadBios, InterpreterFailed, PostFailed, NoOutputs, NoClocks, NoMonitor,
};
const char* display_status_name(AmdR600DisplayStatus status);

class AmdR600DisplayStack {
 public:
  AmdR600DisplayStack() = default;
  AmdR600DisplayStack(const AmdR600DisplayStack&) = delete;
  AmdR600DisplayStack& operator=(const AmdR600DisplayStack&) = delete;

  // Builds every layer and lights the primary output (open() then light()). On failure everything built is released again.
  [[nodiscard]] AmdR600DisplayStatus start(const AmdR600DisplayInputs& in);
  // The first half: the video BIOS, the ATOM image, the interpreter and its runner, and the post when the card needs one. On failure
  // everything built is released again. The interpreter and the image stay until stop() (the sequence driver's post and the DPM
  // queries use them too).
  [[nodiscard]] AmdR600DisplayStatus open(const AmdR600DisplayInputs& in);
  // The second half, after open(): outputs, mode setter and screen over `in.memory`, the primary output lit. On failure only this half
  // is released (the interpreter stays). Calling it again builds the half anew (after stop_screen(), or when the MC address moved).
  [[nodiscard]] AmdR600DisplayStatus light(const AmdR600DisplayInputs& in);
  // Releases the second half (the screen is shut down first).
  void stop_screen();
  void stop();
  bool opened() const { return interpreter_.get() != nullptr; }

  AmdR600Screen* screen() { return screen_.get(); }
  AmdR600Kms* kms() { return kms_.get(); }
  amd_atom::AmdAtomInterpreter* interpreter() { return interpreter_.get(); }
  AmdR600AtomAuxTransport* aux() { return aux_.get(); }
  const amd_atom::AmdAtomImage& image() const { return image_; }
  amd_radeon::BiosSource bios_source() const { return source_; }
  bool posted_here() const { return posted_here_; }

 private:
  [[nodiscard]] AmdR600DisplayStatus fail(AmdR600DisplayStatus status);
  [[nodiscard]] AmdR600DisplayStatus light_failed(AmdR600DisplayStatus status);

  UniquePointer<ByteBuffer> bios_;
  amd_atom::AmdAtomImage image_;
  UniquePointer<AmdR600AtomHost> host_;
  UniquePointer<amd_atom::AmdAtomInterpreter> interpreter_;
  UniquePointer<AmdR600AtomRunner> runner_;
  UniquePointer<AmdR600AtomAuxTransport> aux_;
  UniquePointer<AmdR600Kms> kms_;
  UniquePointer<AmdR600Screen> screen_;
  amd_radeon::BiosSource source_ = amd_radeon::BiosSource::None;
  bool posted_here_ = false;
};

}  // namespace hardware::amd_r600
