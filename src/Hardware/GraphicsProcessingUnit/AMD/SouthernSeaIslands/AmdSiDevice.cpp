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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
constexpr uint16_t kPciRevisionOffset = 0x08;   // class code / revision dword; the revision is the low byte

}  // namespace

AmdSiDevice::AmdSiDevice(const driver::DriverBindContext& context) : context_(context) {
  (void)name_.assign("AMD GFX6/GFX7 GPU");
}

bool AmdSiDevice::fail(const char* status) {
  status_ = status;
  smc_ = UniquePointer<AmdSiSmc>();
  access_ = UniquePointer<AmdSiRegisterAccess>();
  bar_ = nullptr;
  started_ = false;
  return false;
}

bool AmdSiDevice::start() {
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci) [[unlikely]] return fail("missing services");
  const PciDeviceInfo& pci = context_.pci_device;
  const uint8_t revision = static_cast<uint8_t>(services.pci->read32(pci.address, kPciRevisionOffset) & 0xFF);
  Identity identity;
  if (!identify(pci.vendor_id, pci.device_id, revision, &identity)) [[unlikely]] return fail("not a GFX6/GFX7 device");
  const ChipInfo& info = chip_info(identity.chip);
  const uint64_t base = services.pci->memory_bar(pci.address, register_bar(info.generation));
  if (base == 0) [[unlikely]] return fail("no register BAR");
  bar_ = driver::driver_register_space(services, base, kRegisterWindowBytes, mmio_storage_);
  if (!bar_) [[unlikely]] return fail("cannot map the registers");
  access_ = UniquePointer<AmdSiRegisterAccess>::make(*services.allocator, *bar_, info.generation, *services.time);
  if (!access_) [[unlikely]] return fail("out of memory");
  smc_ = UniquePointer<AmdSiSmc>::make(*services.allocator, *access_, identity.chip);
  if (!smc_) [[unlikely]] return fail("out of memory");
  facts_ = DeviceFacts();
  facts_.identity = identity;
  if (!read_facts()) [[unlikely]] return fail("not answering");
  name_.clear();
  if (!name_.append("AMD ") || !name_.append(info.name) || !name_.append(is_gfx7(info) ? " (Sea Islands)" : " (Southern Islands)")) [[unlikely]] {
    (void)name_.assign(info.name);
  }
  status_ = "identified";
  started_ = true;
  return true;
}

bool AmdSiDevice::read_facts() {
  AmdSiRegisterAccess& r = *access_;
  // A device that fell off the bus (or never woke) reads all ones everywhere; GRBM_STATUS and CONFIG_MEMSIZE never do on a live chip.
  const uint32_t grbm = r.read(g6::kGrbmStatus);
  const uint32_t memsize = r.read(g6::kConfigMemsize);
  if (grbm == 0xFFFFFFFFu || memsize == 0xFFFFFFFFu) [[unlikely]] return false;
  const ChipInfo& info = chip_info(facts_.identity.chip);
  facts_.internal_revision = internal_revision(r.read(kCcDrmIdStraps));
  facts_.external_revision = external_revision(facts_.identity.chip, facts_.identity.device, facts_.internal_revision);
  facts_.product = product_name(facts_.identity.device, facts_.identity.revision);
  facts_.vram_bytes = amd_si::vram_bytes(info.generation, memsize);
  if (!info.apu) facts_.memory = decode_mc_seq_misc0(r.read(g6::kMcSeqMisc0));
  facts_.fb = decode_fb_location(r.read(g6::kMcVmFbLocation));
  return true;
}

void AmdSiDevice::stop() {
  // Nothing was enabled: give the window back.
  smc_ = UniquePointer<AmdSiSmc>();
  access_ = UniquePointer<AmdSiRegisterAccess>();
  bar_ = nullptr;
  started_ = false;
  status_ = "stopped";
}

bool AmdSiDevice::resume() {
  if (!access_) [[unlikely]] return false;
  // The probe keeps nothing in the device; read the facts again (the GPU may have been powered off) and check it answers.
  if (!read_facts()) [[unlikely]] {
    status_ = "not answering";
    return false;
  }
  status_ = "identified";
  return true;
}

int32_t AmdSiDevice::temperature_millicelsius() {
  if (!smc_) [[unlikely]] return -1;
  return smc_->temperature_millicelsius();
}

}  // namespace hardware::amd_si
