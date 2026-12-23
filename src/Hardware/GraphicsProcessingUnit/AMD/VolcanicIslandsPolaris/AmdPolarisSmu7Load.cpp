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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSmu7Load.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmc.hpp"

namespace hardware::amd_polaris {
namespace {

uint64_t page_round(uint64_t bytes) { return (bytes + kGpuPageBytes - 1) & ~(kGpuPageBytes - 1); }

bool same_view(ConstByteView a, ConstByteView b) { return !a.empty() && a.data() == b.data() && a.size() == b.size(); }

bool add(Smu7UcodeSet* set, UcodeId id, uint32_t version, ConstByteView data) {
  if (data.empty() || data.size() > UINT32_MAX || set->count >= kTocMaxEntries) [[unlikely]] return false;
  Smu7Ucode& entry = set->entries[set->count++];
  entry = Smu7Ucode{};
  entry.id = id;
  entry.ucode_version = version;
  entry.data = data;
  return true;
}

}  // namespace

bool smu7_ucode_set(const Smu7Images& images, bool sriov, Smu7UcodeSet* out) {
  Smu7UcodeSet set;
  const ConstByteView mec = images.mec.payload;
  const uint64_t jt_start = uint64_t{images.mec_jt_offset} * 4, jt_bytes = uint64_t{images.mec_jt_size} * 4;
  if (jt_bytes == 0 || jt_start == 0 || jt_start > mec.size() || jt_bytes > mec.size() - jt_start) [[unlikely]] return false;
  const ConstByteView jump_table = mec.subview(jt_start, jt_bytes);
  if (!add(&set, UcodeId::RlcG, images.rlc.ucode_version, images.rlc.payload) ||
      !add(&set, UcodeId::CpCe, images.ce.ucode_version, images.ce.payload) ||
      !add(&set, UcodeId::CpPfp, images.pfp.ucode_version, images.pfp.payload) ||
      !add(&set, UcodeId::CpMe, images.me.ucode_version, images.me.payload) ||
      !add(&set, UcodeId::CpMec, images.mec.ucode_version, mec.first(jt_start)) ||
      !add(&set, UcodeId::CpMecJt1, images.mec.ucode_version, jump_table) ||
      !add(&set, UcodeId::CpMecJt2, images.mec.ucode_version, jump_table) ||
      !add(&set, UcodeId::Sdma0, images.sdma0.ucode_version, images.sdma0.payload) ||
      !add(&set, UcodeId::Sdma1, images.sdma1.ucode_version, images.sdma1.payload)) [[unlikely]] {
    return false;
  }
  if (sriov) {
    if (mec.size() > UINT32_MAX) [[unlikely]] return false;
    Smu7Ucode& storage = set.entries[set.count++];
    storage = Smu7Ucode{};
    storage.id = UcodeId::MecStorage;
    storage.ucode_version = images.mec.ucode_version;
    storage.reserve = kSmu7MecStorageBytes;
    storage.size_bytes = static_cast<uint32_t>(mec.size());
  }
  *out = set;
  return true;
}

const char* smu7_load_status_name(Smu7LoadStatus status) {
  switch (status) {
    case Smu7LoadStatus::Done: return "done";
    case Smu7LoadStatus::BadImages: return "bad images";
    case Smu7LoadStatus::OutOfMemory: return "out of memory";
    case Smu7LoadStatus::NoSpace: return "no GART space";
    case Smu7LoadStatus::NotPrepared: return "not prepared";
    case Smu7LoadStatus::NotSmu7: return "not an SMU 7 chip";
    case Smu7LoadStatus::NoSoftRegisters: return "SMC firmware not running (no soft registers)";
    case Smu7LoadStatus::MessageFailed: return "SMC message failed";
    case Smu7LoadStatus::Timeout: return "firmware load timeout";
  }
  return "unknown";
}

void AmdPolarisSmu7Loader::release() {
  firmware_.release();
  toc_.release();
  scratch_.release();
  toc_bytes_ = 0;
  count_ = 0;
  chip_ = Chip::Count;
  sriov_ = false;
}

uint64_t AmdPolarisSmu7Loader::entry_address(UcodeId id) const {
  for (uint32_t i = 0; i < count_; ++i) {
    if (ids_[i] == id) return addresses_[i];
  }
  return 0;
}

Smu7LoadStatus AmdPolarisSmu7Loader::prepare(allocators::IAllocator& allocator, AmdPolarisGart& gart, const Smu7UcodeSet& set, Chip chip,
                                             bool sriov) {
  release();
  if (set.count == 0 || set.count > kTocMaxEntries) [[unlikely]] return Smu7LoadStatus::BadImages;
  // Step 1: the layout, every copy page aligned; an entry with the view of an earlier one shares its offset.
  uint64_t offsets[kTocMaxEntries] = {};
  uint64_t total = 0;
  for (uint32_t i = 0; i < set.count; ++i) {
    const Smu7Ucode& entry = set.entries[i];
    const uint64_t bytes = entry.data.empty() ? entry.reserve : entry.data.size();
    if (bytes == 0 || bytes > UINT32_MAX) [[unlikely]] return Smu7LoadStatus::BadImages;
    const uint32_t size = entry.size_bytes != 0 ? entry.size_bytes : static_cast<uint32_t>(bytes);
    if (sriov && size < kSriovDigestBytes) [[unlikely]] return Smu7LoadStatus::BadImages;
    bool shared = false;
    for (uint32_t j = 0; j < i && !shared; ++j) {
      if (same_view(entry.data, set.entries[j].data)) {
        offsets[i] = offsets[j];
        shared = true;
      }
    }
    if (shared) continue;
    offsets[i] = total;
    total += page_round(bytes);
  }
  const VmResult firmware = firmware_.allocate(allocator, gart, total);
  if (firmware != VmResult::Done) [[unlikely]] {
    release();
    return firmware == VmResult::OutOfMemory ? Smu7LoadStatus::OutOfMemory : Smu7LoadStatus::NoSpace;
  }
  TocImage toc_images[kTocMaxEntries];
  for (uint32_t i = 0; i < set.count; ++i) {
    const Smu7Ucode& entry = set.entries[i];
    const ByteView copy = firmware_.view().subview(offsets[i]);
    if (!entry.data.empty() && !copy.copy_from(entry.data)) [[unlikely]] {
      release();
      return Smu7LoadStatus::BadImages;
    }
    const uint64_t bytes = entry.data.empty() ? entry.reserve : entry.data.size();
    toc_images[i] = TocImage{entry.id, entry.ucode_version, firmware_.gpu_address(offsets[i]),
                             entry.size_bytes != 0 ? entry.size_bytes : static_cast<uint32_t>(bytes)};
    ids_[i] = entry.id;
    addresses_[i] = firmware_.gpu_address(offsets[i]);
  }
  driver::dma_clean(firmware_.view());   // the CPU wrote, the SMC will read
  // Step 2: the table of contents.
  const VmResult toc = toc_.allocate(allocator, gart, kTocBytes);
  if (toc != VmResult::Done) [[unlikely]] {
    release();
    return toc == VmResult::OutOfMemory ? Smu7LoadStatus::OutOfMemory : Smu7LoadStatus::NoSpace;
  }
  uint32_t written = 0;
  if (!build_smu7_toc(ArrayView<const TocImage>(toc_images, set.count), sriov, toc_.view(), &written)) [[unlikely]] {
    release();
    return Smu7LoadStatus::BadImages;
  }
  driver::dma_clean(toc_.view());
  // Step 4's scratch buffer.
  if (sends_smu_dram_address(chip, sriov)) {
    const VmResult scratch = scratch_.allocate(allocator, gart, kSmu7ScratchBytes);
    if (scratch != VmResult::Done) [[unlikely]] {
      release();
      return scratch == VmResult::OutOfMemory ? Smu7LoadStatus::OutOfMemory : Smu7LoadStatus::NoSpace;
    }
  }
  toc_bytes_ = written;
  count_ = set.count;
  chip_ = chip;
  sriov_ = sriov;
  return Smu7LoadStatus::Done;
}

Smu7LoadStatus AmdPolarisSmu7Loader::load(AmdPolarisAccess& access, uint32_t mask) {
  if (!prepared()) [[unlikely]] return Smu7LoadStatus::NotPrepared;
  uint32_t field = 0;
  if (access.info().chip != chip_ || !amd_fw::smu7_ucode_load_status_offset(access.info().fw_chip, &field)) [[unlikely]] {
    return Smu7LoadStatus::NotSmu7;
  }
  const uint32_t soft_registers = access.smc_read(kSmu7SoftRegistersField);
  if (soft_registers == 0 || soft_registers == 0xFFFFFFFFu) [[unlikely]] return Smu7LoadStatus::NoSoftRegisters;
  const uint32_t status_address = soft_registers + field;
  const uint32_t wanted = mask != 0 ? mask : load_ucode_mask(chip_);
  // Step 3.
  access.smc_write(status_address, 0);
  const auto send = [&](uint16_t message, uint32_t argument) {
    return access.smc_message(message, argument, true) == amd_fw::SmuStatus::Ok;
  };
  // Step 4.
  if (sends_smu_dram_address(chip_, sriov_)) {
    const uint64_t scratch = scratch_.gpu_address();
    if (!send(kMsgSmuDramAddrHi, static_cast<uint32_t>(scratch >> 32)) || !send(kMsgSmuDramAddrLo, static_cast<uint32_t>(scratch)))
        [[unlikely]] {
      return Smu7LoadStatus::MessageFailed;
    }
  }
  // Steps 5 and 6.
  const uint64_t toc = toc_.gpu_address();
  if (!send(kMsgDrvDramAddrHi, static_cast<uint32_t>(toc >> 32)) || !send(kMsgDrvDramAddrLo, static_cast<uint32_t>(toc)) ||
      !send(kMsgLoadUcodes, wanted)) [[unlikely]] {
    return Smu7LoadStatus::MessageFailed;
  }
  // Step 7.
  uint32_t last = 0;
  const bool loaded = access.wait_smc(status_address, wanted, wanted, &last);
  load_status_ = last;
  return loaded ? Smu7LoadStatus::Done : Smu7LoadStatus::Timeout;
}

}  // namespace hardware::amd_polaris
