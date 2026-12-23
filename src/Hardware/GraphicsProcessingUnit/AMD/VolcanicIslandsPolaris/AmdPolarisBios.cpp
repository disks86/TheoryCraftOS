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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomGfxInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisEarly.hpp"

namespace hardware::amd_polaris {

const char* bios_status_name(BiosStatus status) {
  switch (status) {
    case BiosStatus::Done: return "ok";
    case BiosStatus::NotPresent: return "no video BIOS";
    case BiosStatus::BadImage: return "bad video BIOS";
    case BiosStatus::NoGfxInfo: return "no GFX info in the video BIOS";
    case BiosStatus::ScratchFailed: return "video BIOS scratch";
    case BiosStatus::PostFailed: return "ASIC_Init failed";
    case BiosStatus::I2cFailed: return "regulator I2C write failed";
  }
  return "unknown";
}

// ------------------------------------------------------------------------------------------------------------------- the host

bool AmdPolarisAtomHost::read_config(uint32_t offset, uint8_t bytes, uint32_t* value) {
  *value = 0;
  if (!pci_ || offset > 0xFFF || (bytes != 1 && bytes != 2 && bytes != 4) || (offset & (bytes - 1u)) != 0) [[unlikely]] return false;
  const uint32_t dword = pci_->read32(function_, static_cast<uint16_t>(offset & ~3u));
  const uint32_t shift = (offset & 3u) * 8;
  const uint32_t mask = bytes == 4 ? 0xFFFFFFFFu : ((1u << (bytes * 8)) - 1);
  *value = (dword >> shift) & mask;
  return true;
}

bool AmdPolarisAtomHost::write_config(uint32_t offset, uint8_t bytes, uint32_t value) {
  if (!pci_ || offset > 0xFFF || (bytes != 1 && bytes != 2 && bytes != 4) || (offset & (bytes - 1u)) != 0) [[unlikely]] return false;
  const uint16_t aligned = static_cast<uint16_t>(offset & ~3u);
  if (bytes == 4) {
    pci_->write32(function_, aligned, value);
    return true;
  }
  const uint32_t shift = (offset & 3u) * 8;
  const uint32_t mask = ((1u << (bytes * 8)) - 1) << shift;
  const uint32_t old = pci_->read32(function_, aligned);
  pci_->write32(function_, aligned, (old & ~mask) | ((value << shift) & mask));
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- the BIOS

AmdPolarisBios::AmdPolarisBios(allocators::IAllocator& allocator, AmdPolarisAccess& access, driver::ITimeSource& time, const IPciBus* pci,
                               PciAddress function)
    : allocator_(allocator), access_(access), time_(time), host_(access, pci, function), rom_(allocator) {}

BiosStatus AmdPolarisBios::fetch() {
  if (access_.info().apu) return BiosStatus::NotPresent;   // 7.0 step 2: from ACPI (VFCT)
  rom_.clear();
  if (!rom_.put_zeros(kRomHeaderBytes)) [[unlikely]] return BiosStatus::ScratchFailed;
  if (!read_disabled_rom(access_, rom_.writable_view())) [[unlikely]] return BiosStatus::NotPresent;
  const ConstByteView header = rom_.view();
  if (header[0] != 0x55 || header[1] != 0xAA) [[unlikely]] return BiosStatus::NotPresent;
  // Byte 2: the image length in 512-byte units (AtomBios.md 1.2).
  const uint32_t bytes = uint32_t{header[2]} * 512;
  if (bytes < kRomHeaderBytes) [[unlikely]] return BiosStatus::BadImage;
  rom_.clear();
  if (!rom_.put_zeros(bytes)) [[unlikely]] return BiosStatus::ScratchFailed;
  if (!read_disabled_rom(access_, rom_.writable_view())) [[unlikely]] return BiosStatus::NotPresent;
  return open();
}

BiosStatus AmdPolarisBios::use_image(ConstByteView image) {
  if (image.size() > kRomMaxBytes * 2ull) [[unlikely]] return BiosStatus::BadImage;
  rom_.clear();
  if (!rom_.append(image)) [[unlikely]] return BiosStatus::ScratchFailed;
  return open();
}

BiosStatus AmdPolarisBios::open() {
  interpreter_.reset();
  if (image_.open(rom_.view()) != amd_atom::AtomError::None) [[unlikely]] return BiosStatus::BadImage;
  if (amd_atom::plan_scratch(image_, amd_atom::kAmdgpuLegacyScratchBase, false, &plan_) != amd_atom::AtomError::None) [[unlikely]] {
    return BiosStatus::BadImage;
  }
  amd_atom::AmdAtomInterpreter& interpreter = interpreter_.emplace(image_, host_, time_, allocator_);
  amd_atom::AmdAtomInterpreter::Config config;
  config.scratch_bytes = plan_.scratch_bytes;
  if (interpreter.initialize(config) != amd_atom::AtomError::None) [[unlikely]] {
    interpreter_.reset();
    return BiosStatus::ScratchFailed;
  }
  // AtomBios.md 7.5 steps 2 and 3 (legacy images; amdgpu clears the DPMS bit).
  if (!plan_.atomfirmware) amd_atom::init_scratch_registers(host_, plan_.scratch_base, true);
  return BiosStatus::Done;
}

BiosStatus AmdPolarisBios::gfx_counts(BiosGfxCounts* out) const {
  if (!image_.is_open()) [[unlikely]] return BiosStatus::NotPresent;
  amd_atom::AtomGfxConfig gfx;
  if (amd_atom::read_gfx_config(image_, &gfx) != amd_atom::AtomError::None) [[unlikely]] return BiosStatus::NoGfxInfo;
  BiosGfxCounts counts;
  counts.shader_engines = gfx.max_shader_engines;
  counts.sh_per_se = gfx.max_sh_per_se;
  counts.backends_per_se = gfx.max_backends_per_se;
  counts.tile_pipes = gfx.max_tile_pipes;
  counts.cu_per_sh = gfx.max_cu_per_sh;
  counts.texture_channel_caches = gfx.max_texture_channel_caches;
  if (counts.shader_engines == 0 || counts.sh_per_se == 0 || counts.backends_per_se == 0 || counts.tile_pipes == 0 ||
      counts.cu_per_sh == 0 || counts.texture_channel_caches == 0) [[unlikely]] {
    return BiosStatus::NoGfxInfo;
  }
  *out = counts;
  return BiosStatus::Done;
}

BiosStatus AmdPolarisBios::post(bool force, bool* posted) {
  if (posted) *posted = false;
  if (!ready()) [[unlikely]] return BiosStatus::NotPresent;
  amd_atom::AtomPostPlan plan;
  plan.form = plan_.atomfirmware ? amd_atom::AtomPostForm::V2_1 : amd_atom::AtomPostForm::Legacy;
  plan.test = amd_atom::AtomPostTest::Scratch7;
  plan.scratch_base = plan_.scratch_base;
  amd_atom::AmdAtomInterpreter& interpreter = interpreter_.value();
  const amd_atom::AtomPostResult result =
      force ? amd_atom::post_after_reset(interpreter, image_, host_, plan) : amd_atom::post_on_resume(interpreter, image_, host_, plan);
  last_run_ = result.run;
  if (result.error != amd_atom::AtomError::None) [[unlikely]] return BiosStatus::PostFailed;
  if (posted) *posted = result.posted;
  return BiosStatus::Done;
}

BiosStatus AmdPolarisBios::polaris10_regulator_writes() {
  if (!ready()) [[unlikely]] return BiosStatus::NotPresent;
  for (const I2cWrite& write : kPolaris10RegulatorWrites) {
    amd_atom::AtomRun run;
    if (amd_atom::hw_i2c_register_write(interpreter_.value(), image_, write.line, write.address, write.reg, write.value, &run) !=
        amd_atom::AtomError::None) [[unlikely]] {
      last_run_ = run;
      return BiosStatus::I2cFailed;
    }
    last_run_ = run;
  }
  return BiosStatus::Done;
}

}  // namespace hardware::amd_polaris
