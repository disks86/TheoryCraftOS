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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDummyJob.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmRegisters.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace hardware::mali_valhall_jm {

const char* blob_error_name(BlobError error) {
  switch (error) {
    case BlobError::None: return "none";
    case BlobError::Truncated: return "workaround blob truncated";
    case BlobError::BadSignature: return "workaround blob signature wrong";
    case BlobError::BadVersion: return "workaround blob version not 2";
    case BlobError::BadFlags: return "workaround blob flags unknown";
    case BlobError::BadPayload: return "workaround blob payload outside the file or misaligned";
    case BlobError::TooManyPayloads: return "workaround blob has too many payloads";
    case BlobError::BadSlot: return "workaround blob names an absent job slot";
    case BlobError::OutOfMemory: return "out of memory for the workaround blob";
    case BlobError::MapFailed: return "workaround blob payload cannot be mapped";
  }
  return "unknown";
}

const char* dummy_job_result_name(DummyJobResult result) {
  switch (result) {
    case DummyJobResult::Ok: return "ok";
    case DummyJobResult::PowerTimeout: return "shader cores did not power on for the dummy job";
    case DummyJobResult::SlotBusy: return "dummy job slot busy";
    case DummyJobResult::NoAddressSpace: return "no address space for the dummy job";
    case DummyJobResult::JobTimeout: return "dummy job did not finish";
    case DummyJobResult::JobFailed: return "dummy job failed";
    case DummyJobResult::PowerOffTimeout: return "shader cores did not power off after the dummy job";
  }
  return "unknown";
}

BlobError parse_dummy_job_blob(ConstByteView image, DummyJobBlob& out) {
  out = DummyJobBlob();
  ConstByteView part;
  if (!driver::firmware_slice(image, 0, kBlobHeaderBytes, &part)) [[unlikely]] return BlobError::Truncated;
  ByteReader header(part);
  const uint16_t signature = header.le16();
  const uint16_t version = header.le16();
  const uint32_t info_offset = header.le32();
  if (signature != kBlobSignature) [[unlikely]] return BlobError::BadSignature;
  if (version != kBlobVersion) [[unlikely]] return BlobError::BadVersion;
  if (!driver::firmware_slice(image, info_offset, kBlobInfoBytes, &part)) [[unlikely]] return BlobError::Truncated;
  ByteReader info(part);
  out.chain = info.le64();
  out.slot = info.le32();
  uint32_t descriptor = info.le32();
  out.flags = info.le64();
  if ((out.flags & ~kBlobKnownFlags) != 0) [[unlikely]] return BlobError::BadFlags;
  // A first descriptor at offset 0 ends the list at once: a blob without payloads, refused below (its chain would have no memory).
  while (descriptor != 0) {
    if (out.payload_count >= kMaxBlobPayloads) [[unlikely]] return BlobError::TooManyPayloads;
    if (!driver::firmware_slice(image, descriptor, kBlobDescriptorBytes, &part)) [[unlikely]] return BlobError::Truncated;
    ByteReader reader(part);
    BlobPayload& payload = out.payloads[out.payload_count];
    payload.gpu_address = reader.le64();
    payload.bytes = reader.le32();
    payload.map_flags = reader.le32();
    const uint32_t data_offset = reader.le32();
    descriptor = reader.le32();
    if (payload.bytes == 0 || payload.gpu_address == 0 || (payload.gpu_address & (kPageBytes - 1)) != 0) [[unlikely]] return BlobError::BadPayload;
    if (!driver::firmware_slice(image, data_offset, payload.bytes, &payload.data)) [[unlikely]] return BlobError::BadPayload;
    ++out.payload_count;
  }
  if (out.payload_count == 0) [[unlikely]] return BlobError::BadPayload;
  return BlobError::None;
}

MaliValhallJmDummyJob::MaliValhallJmDummyJob(allocators::IAllocator& allocator, driver::IRegisterSpace& registers, driver::ITimeSource& time,
                                             MaliValhallJmMmu& mmu)
    : allocator_(allocator), registers_(registers), time_(time), mmu_(mmu), vm_(allocator, mmu), memory_(allocator) {}

BlobError MaliValhallJmDummyJob::load(ConstByteView image, uint32_t js_present) {
  if (loaded_) return BlobError::None;
  DummyJobBlob blob;
  const BlobError error = parse_dummy_job_blob(image, blob);
  if (error != BlobError::None) [[unlikely]] return error;
  if (blob.slot >= 16 || (js_present & (1u << blob.slot)) == 0) [[unlikely]] return BlobError::BadSlot;
  if (!vm_.initialize()) [[unlikely]] return BlobError::OutOfMemory;
  uint64_t mapped[kMaxBlobPayloads] = {};
  uint32_t mapped_count = 0;
  BlobError result = BlobError::None;
  for (uint32_t i = 0; i < blob.payload_count && result == BlobError::None; ++i) {
    const BlobPayload& payload = blob.payloads[i];
    driver::DmaBuffer buffer;
    if (!buffer.allocate(allocator_, payload.bytes, kPageBytes)) [[unlikely]] {
      result = BlobError::OutOfMemory;
      break;
    }
    if (!buffer.view().first(payload.bytes).copy_from(payload.data)) [[unlikely]] {
      result = BlobError::BadPayload;
      break;
    }
    buffer.clean();
    const MapError mapped_error = vm_.map_fixed(payload.gpu_address, buffer.bus(), payload.bytes, kMapRead | kMapWrite | kMapExecute);
    if (mapped_error != MapError::None) [[unlikely]] {
      result = mapped_error == MapError::OutOfMemory ? BlobError::OutOfMemory : BlobError::MapFailed;
      break;
    }
    if (!memory_.push_back(util::move(buffer))) [[unlikely]] {
      // The buffer is freed when it leaves this scope: take its mapping out first, so no page table names freed memory.
      (void)vm_.unmap(payload.gpu_address);
      result = BlobError::OutOfMemory;
      break;
    }
    mapped[mapped_count++] = payload.gpu_address;
  }
  if (result != BlobError::None) [[unlikely]] {
    for (uint32_t i = 0; i < mapped_count; ++i) (void)vm_.unmap(mapped[i]);
    memory_.clear();
    return result;
  }
  chain_ = blob.chain;
  slot_ = blob.slot;
  blob_flags_ = blob.flags;
  loaded_ = true;
  ran_since_reset_ = false;
  return BlobError::None;
}

void MaliValhallJmDummyJob::write_mask64(uint32_t offset, uint64_t value) {
  registers_.write32(offset, static_cast<uint32_t>(value));
  if ((value >> 32) != 0) registers_.write32(offset + 4, static_cast<uint32_t>(value >> 32));   // (only LO below 32 cores: section 6)
}

bool MaliValhallJmDummyJob::poll_mask64(uint32_t offset, uint64_t mask, uint64_t expected) {
  const uint64_t start = time_.now_us();
  for (;;) {
    uint64_t value = registers_.read32(offset);
    if ((mask >> 32) != 0) value |= uint64_t{registers_.read32(offset + 4)} << 32;
    if ((value & mask) == expected) return true;
    if (time_.now_us() - start >= kDummyPowerTimeoutUs) [[unlikely]] return false;
    time_.delay_us(kDummyPollUs);
  }
}

DummyJobResult MaliValhallJmDummyJob::run(uint64_t cores) {
  ++runs_;
  // Step 1: the GPU and job interrupts masked, the masks kept.
  const uint32_t gpu_mask = registers_.read32(reg::kGpuIrqMask);
  const uint32_t job_mask = registers_.read32(reg::kJobIrqMask);
  registers_.write32(reg::kGpuIrqMask, 0);
  registers_.write32(reg::kJobIrqMask, 0);
  DummyJobResult result = DummyJobResult::Ok;
  const uint32_t base = reg::job_slot(slot_);
  const uint32_t done_bit = 1u << slot_, failed_bit = 1u << (16 + slot_);
  // Step 2.
  write_mask64(reg::kShaderPwron, cores);
  if ((blob_flags_ & kBlobWaitPowerup) != 0 && !poll_mask64(reg::kShaderReady, cores, cores)) [[unlikely]] result = DummyJobResult::PowerTimeout;
  Optional<uint32_t> as;
  if (result == DummyJobResult::Ok) {
    as = mmu_.acquire(vm_);
    if (!as.has_value()) [[unlikely]] result = DummyJobResult::NoAddressSpace;
  }
  // Step 3 and 4: once with every core, or once per core with SERIALIZE.
  uint64_t left = cores;
  while (result == DummyJobResult::Ok && left != 0) {
    const uint64_t affinity = (blob_flags_ & kBlobSerialize) != 0 ? left & (0 - left) : left;
    left &= ~affinity;
    if (registers_.read32(base + reg::kJsCommandNext) != 0) [[unlikely]] {
      result = DummyJobResult::SlotBusy;
      break;
    }
    registers_.write64_split(base + reg::kJsHeadNext, chain_);
    registers_.write64_split(base + reg::kJsAffinityNext, affinity);
    registers_.write32(base + reg::kJsConfigNext, kJsConfigDisableDescriptorWriteBack | reg::kJsConfigAddressSpace.place(*as));
    registers_.write32(base + reg::kJsCommandNext, reg::kJsCommandStart);
    uint32_t seen = 0;
    for (uint32_t attempt = 0; attempt < kDummyJobTries; ++attempt) {
      seen = registers_.read32(reg::kJobIrqRawstat) & (done_bit | failed_bit);
      if (seen != 0) break;
      time_.delay_us(kDummyPollUs);
    }
    if (seen == 0) [[unlikely]] {
      result = DummyJobResult::JobTimeout;
      break;
    }
    registers_.write32(reg::kJobIrqClear, seen);
    if ((seen & failed_bit) != 0) [[unlikely]] result = DummyJobResult::JobFailed;   // only the done bit counts as success
  }
  if (as.has_value()) mmu_.release(*as);
  // Step 5.
  if (result == DummyJobResult::Ok && (blob_flags_ & kBlobLogicalShaderPower) != 0) {
    write_mask64(reg::kShaderPwroff, cores);
    if (!poll_mask64(reg::kShaderReady, cores, 0) || !poll_mask64(reg::kShaderPwrtrans, cores, 0)) [[unlikely]] result = DummyJobResult::PowerOffTimeout;
    registers_.write32(reg::kGpuIrqClear, 0xFFFFFFFFu);
  }
  registers_.write32(reg::kGpuIrqMask, gpu_mask);
  registers_.write32(reg::kJobIrqMask, job_mask);
  last_result_ = result;
  return result;
}

bool MaliValhallJmDummyJob::shaders_on(uint64_t cores) {
  if (!loaded_) {
    write_mask64(reg::kShaderPwron, cores);
    return true;
  }
  if ((blob_flags_ & kBlobLogicalShaderPower) == 0) return run(cores) == DummyJobResult::Ok;
  if (!ran_since_reset_) {
    // Once on every present core after a reset; step 5 has powered them off again.
    if (run(shader_present_ ? shader_present_ : cores) != DummyJobResult::Ok) [[unlikely]] return false;
    ran_since_reset_ = true;
  }
  write_mask64(reg::kShaderPwron, cores);
  return true;
}

}  // namespace hardware::mali_valhall_jm
