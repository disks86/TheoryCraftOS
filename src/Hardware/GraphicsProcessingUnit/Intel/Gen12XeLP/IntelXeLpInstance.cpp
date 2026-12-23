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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTables.hpp"

namespace hardware::intel_xelp {

using intel_mem::ForcewakeStatus;
using intel_mem::MemStatus;

// ---------------------------------------------------------------- configuration space

uint64_t XeLpPciConfig::read(uint64_t offset, uint8_t bytes) {
  const uint64_t all = bytes >= 8 ? ~uint64_t{0} : ((uint64_t{1} << (8 * bytes)) - 1);
  if (!bus_ || (bytes != 1 && bytes != 2 && bytes != 4) || offset >= length() || (offset & (bytes - 1)) != 0) [[unlikely]] return all;
  const uint32_t dword = bus_->read32(address_, static_cast<uint16_t>(offset & ~uint64_t{3}));
  return (dword >> (8 * (offset & 3))) & all;
}

void XeLpPciConfig::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (!bus_ || (bytes != 1 && bytes != 2 && bytes != 4) || offset >= length() || (offset & (bytes - 1)) != 0) [[unlikely]] return;
  const uint16_t aligned = static_cast<uint16_t>(offset & ~uint64_t{3});
  if (bytes == 4) {
    bus_->write32(address_, aligned, static_cast<uint32_t>(value));
    return;
  }
  const uint32_t shift = static_cast<uint32_t>(8 * (offset & 3));
  const uint32_t mask = ((1u << (8 * bytes)) - 1) << shift;
  const uint32_t old = bus_->read32(address_, aligned);
  bus_->write32(address_, aligned, (old & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask));
}

uint64_t pci_bar_length(driver::IRegisterSpace& config, uint16_t offset) {
  const uint32_t low = config.read32(offset);
  if (low == 0xFFFFFFFFu || (low & 0x7u) != 0x4u) [[unlikely]] return 0;   // bit 0 clear (memory), bits 2:1 = 2 (64-bit)
  const uint32_t high = config.read32(offset + 4u);
  const uint16_t command = config.read16(kPciCommand);
  config.write16(kPciCommand, static_cast<uint16_t>(command & ~kPciMemoryEnable));   // no decode while the BAR holds all-ones
  config.write32(offset, 0xFFFFFFFFu);
  config.write32(offset + 4u, 0xFFFFFFFFu);
  const uint64_t mask = (uint64_t{config.read32(offset + 4u)} << 32) | (config.read32(offset) & ~uint64_t{0xF});
  config.write32(offset, low);
  config.write32(offset + 4u, high);
  config.write16(kPciCommand, command);
  if (mask == 0) [[unlikely]] return 0;
  return ~mask + 1;
}

namespace {
template <uint32_t N>
struct MatchTable {
  driver::PciMatch rows[N];
};
constexpr MatchTable<tables::kDeviceCount> make_matches() {
  MatchTable<tables::kDeviceCount> t{};
  for (uint32_t i = 0; i < tables::kDeviceCount; ++i) t.rows[i] = driver::PciMatch{0x8086, tables::kDevices[i].device_id, 0xFFFF, kPciClassDisplay, 0xFF};
  return t;
}
constexpr MatchTable<tables::kDeviceCount> kMatches = make_matches();
}  // namespace

ArrayView<const driver::PciMatch> xelp_pci_matches() { return ArrayView<const driver::PciMatch>(kMatches.rows, tables::kDeviceCount); }

// ---------------------------------------------------------------- probe

const char* IntelXeLpProbe::name() const { return owner_.name(); }
const char* IntelXeLpProbe::status() const { return owner_.status(); }
bool IntelXeLpProbe::start() { return owner_.started(); }
bool IntelXeLpProbe::resume() { return owner_.started(); }
uint64_t IntelXeLpProbe::vram_bytes() const {
  const XeLpMemory& m = owner_.memory();
  return m.has_local ? m.local.allocatable_bytes() : m.stolen.stolen_bytes;
}

// ---------------------------------------------------------------- instance

const char* IntelXeLpInstance::name() const {
  if (!identity_.valid()) return "Intel Xe-LP";
  switch (identity_.subplatform) {
    case Subplatform::TigerLake: return "Intel Tiger Lake (Xe-LP)";
    case Subplatform::RocketLake: return "Intel Rocket Lake (Xe-LP)";
    case Subplatform::Dg1: return "Intel DG1 (Xe-LP)";
    case Subplatform::AlderLakeS: return "Intel Alder Lake S (Xe-LP)";
    case Subplatform::AlderLakeP: return "Intel Alder Lake P (Xe-LP)";
    case Subplatform::AlderLakeN: return "Intel Alder Lake N (Xe-LP)";
    case Subplatform::RaptorLakeS: return "Intel Raptor Lake S (Xe-LP)";
    case Subplatform::RaptorLakeU: return "Intel Raptor Lake U (Xe-LP)";
    case Subplatform::RaptorLakeP: return "Intel Raptor Lake P (Xe-LP)";
    default: return "Intel Xe-LP";
  }
}

bool IntelXeLpInstance::fail(const char* status) {
  status_ = status;
  release();
  return false;
}

void IntelXeLpInstance::release() {
  if (forcewake_) forcewake_->put_now(forcewake_->domains());
  pcode_.reset();
  uncore_.reset();
  forcewake_.reset();
  bar0_ = nullptr;
  if (command_changed_) {
    config_.write16(kPciCommand, saved_command_);
    command_changed_ = false;
  }
  started_ = false;
}

// 7.1 steps 2 to 4 and the memory probe, with every well held from step 3.
bool IntelXeLpInstance::identify_gt() {
  allocators::IAllocator& allocator = *context_.services.allocator;
  driver::ITimeSource& time = *context_.services.time;
  const intel_mem::IntelMemDevice device = mem_device(identity_);
  forcewake_ = UniquePointer<intel_mem::IntelMemForcewake>::make(allocator, *bar0_, time, forcewake_config(identity_, nullptr));
  if (!forcewake_) [[unlikely]] return fail("out of memory");
  uncore_ = UniquePointer<intel_mem::IntelMemUncore>::make(allocator, *bar0_, time, *forcewake_, device);
  pcode_ = UniquePointer<intel_mem::IntelMemPcode>::make(allocator, *bar0_, time, device);
  if (!uncore_ || !pcode_) [[unlikely]] return fail("out of memory");
  // 2. DG1: the PCODE start-up.
  if (features_.discrete) {
    XeLpPcode pcode(*bar0_, time, *pcode_);
    const XeLpPcode::InitResult init = pcode.wait_dg1_init();
    if (init == XeLpPcode::InitResult::Dead) [[unlikely]] return fail("the device does not answer (PCODE reads all-ones)");
    if (init == XeLpPcode::InitResult::Defer) [[unlikely]] return fail("PCODE not initialised: probe deferred");
    pcode_retried_ = init == XeLpPcode::InitResult::ReadyAfterRetry;
  }
  // 3. Forcewake reset, then every well.
  const ForcewakeStatus reset = forcewake_->reset();
  if (reset != ForcewakeStatus::Ok) [[unlikely]] return fail(reset == ForcewakeStatus::Dead ? "the device does not answer" : "forcewake reset failed");
  if (!uncore_->start()) [[unlikely]] return fail("the device does not answer");
  const ForcewakeStatus held = forcewake_->get(forcewake_->domains());
  if (held != ForcewakeStatus::Ok) [[unlikely]] return fail(held == ForcewakeStatus::Dead ? "the device does not answer" : "forcewake timed out");
  // 4. Fuses.
  const MemStatus fuses = read_topology(*uncore_, identity_, &topology_);
  if (fuses != MemStatus::Ok) [[unlikely]] return fail(fuses == MemStatus::Dead ? "the device does not answer" : "fuses out of range");
  // 4.1: the memory layout (DG1: local memory from GSM/DSM; integrated: GGTT and stolen from config space).
  const uint64_t bar2 = pci_bar_length(config_, kPciBar2);
  const MemStatus memory = probe_memory(identity_, *uncore_, &config_, bar2, &memory_);
  if (memory != MemStatus::Ok) [[unlikely]] return fail(memory == MemStatus::Dead ? "the device does not answer" : "memory layout invalid");
  forcewake_->put_now(forcewake_->domains());
  return true;
}

bool IntelXeLpInstance::start() {
  if (started_) [[unlikely]] return true;
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci || !context_.is_pci()) [[unlikely]] return fail("missing services");
  config_ = XeLpPciConfig(*services.pci, context_.pci_device.address);
  // 1. Identification.
  const uint8_t revision = config_.read8(kPciRevision);
  if (!identify(context_.pci_device.vendor_id, context_.pci_device.device_id, revision, &identity_)) [[unlikely]] return fail("not an Xe-LP device");
  features_ = features_of(identity_);
  const XeLpBarLayout layout = bar_layout(features_);
  const uint64_t bar0 = services.pci->memory_bar(context_.pci_device.address, 0);
  if (bar0 == 0) [[unlikely]] return fail("no BAR 0");
  saved_command_ = config_.read16(kPciCommand);
  if (saved_command_ == 0xFFFFu) [[unlikely]] return fail("the device does not answer (configuration space)");
  if ((saved_command_ & kPciMemoryEnable) == 0) {
    config_.write16(kPciCommand, static_cast<uint16_t>(saved_command_ | kPciMemoryEnable));
    command_changed_ = true;
  }
  bar0_ = driver::driver_register_space(services, bar0, layout.register_bytes, mmio_storage_);
  if (!bar0_) [[unlikely]] return fail("BAR 0 cannot be mapped");
  if (!identify_gt()) [[unlikely]] return false;
  status_ = identity_.stepping_beyond_table ? "identified (revision above the stepping table)" : "identified";
  started_ = true;
  return true;
}

void IntelXeLpInstance::stop() {
  if (!started_ && !forcewake_ && !command_changed_) return;
  release();
  status_ = "stopped";
}

bool IntelXeLpInstance::suspend() {
  // Nothing is enabled on the GPU (no interrupts, no engines): only the wells, which are released already.
  if (forcewake_) forcewake_->put_now(forcewake_->domains());
  return true;
}

bool IntelXeLpInstance::resume() {
  if (!started_) return true;
  // The configuration space may have lost the memory decode bit over the sleep.
  if (command_changed_) config_.write16(kPciCommand, static_cast<uint16_t>(saved_command_ | kPciMemoryEnable));
  // 15.5 resume: forcewake state cleared first (6.1); a device that no longer answers is lost.
  if (forcewake_->reset() != ForcewakeStatus::Ok || !uncore_->start()) [[unlikely]] {
    status_ = "lost over the sleep";
    release();
    return false;
  }
  return true;
}

}  // namespace hardware::intel_xelp
