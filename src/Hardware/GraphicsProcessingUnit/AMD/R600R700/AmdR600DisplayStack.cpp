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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DisplayStack.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPost.hpp"
#include "Hardware/Mmio.hpp"

namespace hardware::amd_r600 {

ByteView mapped_bytes(const MmioRegion& region) {
  return ByteView(reinterpret_cast<uint8_t*>(region.address()), region.length());
}

bool copy_rom_image(ConstByteView rom, ByteBuffer& out) {
  if (rom.size() < 512) [[unlikely]] return false;
  if (rom[0] != 0x55 || rom[1] != 0xAA) [[unlikely]] return false;
  // Byte 2 counts 512-byte blocks; 0 means "unknown" on some boards, then the whole window is taken (the checks of 7.2 bound it).
  const uint64_t declared = uint64_t{rom[2]} * 512;
  const uint64_t length = declared != 0 && declared <= rom.size() ? declared : rom.size();
  out.clear();
  return out.append(rom.first(length));
}

uint64_t AmdR600BiosSources::rom_bar_bytes() const {
  const uint32_t original = pci_.read32(address_, kPciRomBar);
  if ((original & kPciRomAddressMask) == 0) return 0;   // not assigned
  // PCI 3.0 6.2.5.2: write ones to the address bits (decoding stays off: bit 0 clear), read back the size mask, put the value back.
  pci_.write32(address_, kPciRomBar, kPciRomAddressMask);
  const uint32_t mask = pci_.read32(address_, kPciRomBar) & kPciRomAddressMask;
  pci_.write32(address_, kPciRomBar, original);
  if (mask == 0) return 0;
  return uint64_t{static_cast<uint32_t>(~mask)} + 1;   // the low 11 bits read 0, so ~mask is size - 1
}

bool AmdR600BiosSources::copy_image(uint64_t physical, uint64_t length, ByteBuffer& out) {
  if (!mapper_ || length == 0) [[unlikely]] return false;
  MmioRegion region;
  if (!mapper_->map_registers(physical, length, &region) || region.length() < length) [[unlikely]] return false;
  return copy_rom_image(ConstByteView(mapped_bytes(region)).first(length), out);
}

bool AmdR600BiosSources::expansion_rom(ByteBuffer& out) {
  uint64_t bytes = rom_bar_bytes();
  if (bytes == 0) return false;
  bytes = bytes < kMaxRomBytes ? bytes : kMaxRomBytes;
  const uint32_t original = pci_.read32(address_, kPciRomBar);
  pci_.write32(address_, kPciRomBar, original | kPciRomEnable);
  const bool ok = copy_image(original & kPciRomAddressMask, bytes, out);
  pci_.write32(address_, kPciRomBar, original);
  return ok;
}

bool AmdR600BiosSources::platform_rom(ByteBuffer& out) {
#if defined(__x86_64__) || defined(__i386__)
  // The legacy option-ROM shadow holds the boot VGA device's BIOS only.
  if (!boot_vga_) return false;
  return copy_image(kLegacyShadow, kLegacyShadowBytes, out);
#else
  // No legacy option-ROM shadow outside x86.
  (void)out;
  (void)boot_vga_;
  return false;
#endif
}

bool AmdR600BiosSources::read_aperture(ByteView out) {
  if (aperture_.size() < out.size() || out.size() == 0) return false;
  return out.copy_from(aperture_.first(out.size()));
}

const char* display_status_name(AmdR600DisplayStatus status) {
  switch (status) {
    case AmdR600DisplayStatus::Ok: return "ok";
    case AmdR600DisplayStatus::BadInputs: return "missing services";
    case AmdR600DisplayStatus::NoMemory: return "out of memory";
    case AmdR600DisplayStatus::NoBios: return "no video BIOS";
    case AmdR600DisplayStatus::BadBios: return "video BIOS not usable";
    case AmdR600DisplayStatus::InterpreterFailed: return "ATOM interpreter failed";
    case AmdR600DisplayStatus::PostFailed: return "ASIC_Init failed";
    case AmdR600DisplayStatus::NoOutputs: return "no display outputs";
    case AmdR600DisplayStatus::NoClocks: return "no pixel clock facts";
    case AmdR600DisplayStatus::NoMonitor: return "no monitor";
  }
  return "unknown";
}

AmdR600DisplayStatus AmdR600DisplayStack::fail(AmdR600DisplayStatus status) {
  stop();
  return status;
}

AmdR600DisplayStatus AmdR600DisplayStack::start(const AmdR600DisplayInputs& in) {
  const AmdR600DisplayStatus opened = open(in);
  if (opened != AmdR600DisplayStatus::Ok) [[unlikely]] return opened;
  const AmdR600DisplayStatus lit = light(in);
  if (lit != AmdR600DisplayStatus::Ok) [[unlikely]] return fail(lit);
  return AmdR600DisplayStatus::Ok;
}

AmdR600DisplayStatus AmdR600DisplayStack::open(const AmdR600DisplayInputs& in) {
  stop();
  if (!in.mmio || !in.allocator || !in.time || !in.pci || !in.sources) [[unlikely]] return AmdR600DisplayStatus::BadInputs;
  allocators::IAllocator& allocator = *in.allocator;
  AmdR600Mmio& mmio = *in.mmio;
  // RadeonKmsCore 7.2: the image.
  bios_ = UniquePointer<ByteBuffer>::make(allocator, allocator);
  if (!bios_) [[unlikely]] return fail(AmdR600DisplayStatus::NoMemory);
  const amd_radeon::BiosResult found = amd_radeon::AmdRadeonBios::find(mmio.radeon(), *in.sources, *bios_);
  if (found.out_of_memory) [[unlikely]] return fail(AmdR600DisplayStatus::NoMemory);
  if (found.source == amd_radeon::BiosSource::None) [[unlikely]] return fail(AmdR600DisplayStatus::NoBios);
  if (found.check != amd_radeon::BiosCheck::Ok || found.info.kind != amd_radeon::BiosKind::Atom) [[unlikely]] {
    return fail(AmdR600DisplayStatus::BadBios);
  }
  source_ = found.source;
  if (image_.open(bios_->view()) != amd_atom::AtomError::None) [[unlikely]] return fail(AmdR600DisplayStatus::BadBios);
  // AtomBios.md 7.5, then the interpreter.
  amd_atom::AtomScratchPlan plan;
  if (amd_atom::plan_scratch(image_, amd_atom::kAmdgpuLegacyScratchBase, false, &plan) != amd_atom::AtomError::None) [[unlikely]] {
    return fail(AmdR600DisplayStatus::BadBios);
  }
  host_ = UniquePointer<AmdR600AtomHost>::make(allocator, mmio, in.pci, in.address);
  if (!host_) [[unlikely]] return fail(AmdR600DisplayStatus::NoMemory);
  interpreter_ = UniquePointer<amd_atom::AmdAtomInterpreter>::make(allocator, image_, *host_, *in.time, allocator);
  if (!interpreter_) [[unlikely]] return fail(AmdR600DisplayStatus::NoMemory);
  amd_atom::AmdAtomInterpreter::Config config;
  config.scratch_bytes = plan.scratch_bytes;
  if (interpreter_->initialize(config) != amd_atom::AtomError::None) [[unlikely]] return fail(AmdR600DisplayStatus::InterpreterFailed);
  runner_ = UniquePointer<AmdR600AtomRunner>::make(allocator, *interpreter_, image_);
  if (!runner_) [[unlikely]] return fail(AmdR600DisplayStatus::NoMemory);
  aux_ = UniquePointer<AmdR600AtomAuxTransport>::make(allocator, *interpreter_, image_);
  if (!aux_) [[unlikely]] return fail(AmdR600DisplayStatus::NoMemory);
  // RadeonKmsCore 7.3, AtomBios.md 7.6: a card the firmware did not post (a second card, a card after a reset) is posted here.
  if (!amd_radeon::AmdRadeonBios::posted(mmio.radeon(), false, false)) {
    if (amd_atom::asic_init_legacy(*interpreter_, image_, false) != amd_atom::AtomError::None) [[unlikely]] {
      return fail(AmdR600DisplayStatus::PostFailed);
    }
    posted_here_ = true;
  }
  return AmdR600DisplayStatus::Ok;
}

AmdR600DisplayStatus AmdR600DisplayStack::light_failed(AmdR600DisplayStatus status) {
  stop_screen();
  return status;
}

AmdR600DisplayStatus AmdR600DisplayStack::light(const AmdR600DisplayInputs& in) {
  stop_screen();
  if (!runner_ || !in.mmio || !in.allocator) [[unlikely]] return AmdR600DisplayStatus::BadInputs;
  allocators::IAllocator& allocator = *in.allocator;
  AmdR600Mmio& mmio = *in.mmio;
  // 12: outputs, clocks, mode setter, screen.
  UniquePointer<amd_atom::AtomDisplayPaths> paths = UniquePointer<amd_atom::AtomDisplayPaths>::make(allocator);
  UniquePointer<AmdR600Outputs> outputs = UniquePointer<AmdR600Outputs>::make(allocator);
  if (!paths || !outputs) [[unlikely]] return light_failed(AmdR600DisplayStatus::NoMemory);
  if (read_outputs(image_, mmio.chip(), in.ids, *paths, outputs.get()) != AmdR600OutputsStatus::Ok || outputs->count == 0) [[unlikely]] {
    return light_failed(AmdR600DisplayStatus::NoOutputs);
  }
  AmdR600KmsConfig kms_config;
  if (!read_kms_config(image_, &kms_config)) [[unlikely]] return light_failed(AmdR600DisplayStatus::NoClocks);
  AmdR600KmsServices services;
  services.aux = aux_->available() ? aux_.get() : nullptr;   // a BIOS without the AUX table drives no DisplayPort output
  services.audio = in.audio;
  kms_ = UniquePointer<AmdR600Kms>::make(allocator, mmio, *runner_, allocator, *outputs, kms_config, services);
  if (!kms_) [[unlikely]] return light_failed(AmdR600DisplayStatus::NoMemory);
  screen_ = UniquePointer<AmdR600Screen>::make(allocator, *kms_, in.memory, in.name);
  if (!screen_) [[unlikely]] return light_failed(AmdR600DisplayStatus::NoMemory);
  if (!screen_->initialize()) [[unlikely]] return light_failed(AmdR600DisplayStatus::NoMonitor);
  return AmdR600DisplayStatus::Ok;
}

void AmdR600DisplayStack::stop_screen() {
  if (screen_) screen_->shutdown();
  screen_ = UniquePointer<AmdR600Screen>();
  kms_ = UniquePointer<AmdR600Kms>();
}

void AmdR600DisplayStack::stop() {
  stop_screen();
  aux_ = UniquePointer<AmdR600AtomAuxTransport>();
  runner_ = UniquePointer<AmdR600AtomRunner>();
  interpreter_ = UniquePointer<amd_atom::AmdAtomInterpreter>();
  host_ = UniquePointer<AmdR600AtomHost>();
  image_ = amd_atom::AmdAtomImage();
  bios_ = UniquePointer<ByteBuffer>();
  source_ = amd_radeon::BiosSource::None;
  posted_here_ = false;
}

}  // namespace hardware::amd_r600
