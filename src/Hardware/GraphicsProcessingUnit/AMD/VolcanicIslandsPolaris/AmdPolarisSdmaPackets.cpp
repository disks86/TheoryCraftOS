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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSdmaPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVm.hpp"

namespace hardware::amd_polaris {
namespace {

uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

uint32_t header(uint32_t op, uint32_t sub_op = 0) { return sdma::kNop_Op.place(op) | sdma::kNop_SubOp.place(sub_op); }

constexpr uint32_t kNop = 0;   // SDMA_OP_NOP header with count 0: one dword

// Header plus body, room checked for the whole packet first.
template <uint32_t N>
bool emit(AmdPolarisCommandWriter& writer, const uint32_t (&words)[N]) {
  if (!writer.room(N)) [[unlikely]] return false;
  for (const uint32_t word : words) writer.put(word);
  return true;
}

uint32_t poll_regmem_header(bool hdp_flush, uint32_t function, bool memory) {
  return header(sdma::kOpPollRegmem) | sdma::kPollRegmem_HdpFlush.place(hdp_flush) | sdma::kPollRegmem_Func.place(function) |
         sdma::kPollRegmem_MemPoll.place(memory);
}

}  // namespace

SdmaConfig sdma_config(const ChipInfo& info, uint32_t engine, uint32_t feature_version) {
  SdmaConfig config;
  config.hang_workaround_nop = info.sdma.major >= 3;
  config.burst_nop = feature_version >= kSdmaBurstNopFeature;
  config.engine = engine & 1;
  return config;
}

bool sdma_pad(AmdPolarisCommandWriter& writer, const SdmaConfig& config, uint64_t position, uint32_t alignment) {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0) [[unlikely]] return false;
  const uint32_t count = static_cast<uint32_t>((alignment - ((position + writer.size()) & (alignment - 1))) & (alignment - 1));
  if (count == 0) return true;
  if (!writer.room(count)) [[unlikely]] return false;
  if (config.burst_nop && count - 1 <= sdma::kNop_Count.mask() >> sdma::kNop_Count.shift) {
    writer.put(kNop | sdma::kNop_Count.place(count - 1));
    for (uint32_t i = 1; i < count; ++i) writer.put(0);
    return true;
  }
  for (uint32_t i = 0; i < count; ++i) writer.put(kNop);
  return true;
}

bool sdma_indirect(AmdPolarisCommandWriter& writer, uint64_t position, uint32_t vmid, uint64_t address, uint32_t dwords) {
  if (vmid > 15 || (address & 31) != 0 || dwords == 0 || dwords > sdma::kIndirect_IbSize.mask()) [[unlikely]] return false;
  const uint32_t pad = static_cast<uint32_t>((2 - (position + writer.size())) & 7);
  if (!writer.room(pad + sdma::kIndirectDwords)) [[unlikely]] return false;
  for (uint32_t i = 0; i < pad; ++i) writer.put(kNop);
  writer.put(header(sdma::kOpIndirect) | sdma::kIndirect_Vmid.place(vmid));
  writer.put(lo32(address));
  writer.put(hi32(address));
  writer.put(dwords);
  writer.put(0);
  writer.put(0);
  return true;
}

bool sdma_fence(AmdPolarisCommandWriter& writer, const SdmaConfig& config, uint64_t address, uint64_t sequence, bool bits64) {
  if ((address & 3) != 0 || (bits64 && (address & 7) != 0)) [[unlikely]] return false;
  const uint32_t nop = config.hang_workaround_nop ? 1 : 0;
  const uint64_t needed = (nop + sdma::kFenceDwords) * (bits64 ? 2 : 1) + sdma::kTrapDwords;
  if (!writer.room(needed)) [[unlikely]] return false;
  for (uint32_t half = 0; half < (bits64 ? 2u : 1u); ++half) {
    if (nop != 0) writer.put(kNop);
    const uint64_t target = address + 4 * half;
    writer.put(header(sdma::kOpFence));
    writer.put(lo32(target));
    writer.put(hi32(target));
    writer.put(half == 0 ? lo32(sequence) : hi32(sequence));
  }
  writer.put(header(sdma::kOpTrap));
  writer.put(sdma::kTrap_IntContext.place(0));
  return true;
}

bool sdma_pipeline_sync(AmdPolarisCommandWriter& writer, const SdmaConfig& config, uint64_t address, uint32_t sequence) {
  if ((address & 3) != 0) [[unlikely]] return false;
  if (!writer.room((config.hang_workaround_nop ? 1 : 0) + sdma::kPollRegmemDwords)) [[unlikely]] return false;
  if (config.hang_workaround_nop) writer.put(kNop);
  writer.put(poll_regmem_header(false, 3, true));
  writer.put(lo32(address));
  writer.put(hi32(address));
  writer.put(sequence);
  writer.put(0xFFFFFFFF);
  writer.put(sdma::kPollRegmem_RetryCount.place(0xFFF) | sdma::kPollRegmem_Interval.place(4));
  return true;
}

bool sdma_hdp_flush(AmdPolarisCommandWriter& writer, const SdmaConfig& config) {
  if (!writer.room((config.hang_workaround_nop ? 1 : 0) + sdma::kPollRegmemDwords)) [[unlikely]] return false;
  const uint32_t bit = config.engine == 0 ? reg::kGpuHdpFlushReq_Sdma0.mask() : reg::kGpuHdpFlushReq_Sdma1.mask();
  if (config.hang_workaround_nop) writer.put(kNop);
  writer.put(poll_regmem_header(true, 3, false));
  writer.put(reg::kGpuHdpFlushDone << 2);
  writer.put(reg::kGpuHdpFlushReq << 2);
  writer.put(bit);
  writer.put(bit);
  writer.put(sdma::kPollRegmem_RetryCount.place(0xFFF) | sdma::kPollRegmem_Interval.place(10));
  return true;
}

bool sdma_write_register(AmdPolarisCommandWriter& writer, uint32_t register_index, uint32_t value) {
  if (register_index > sdma::kSrbmWrite_Addr.mask()) [[unlikely]] return false;
  const uint32_t words[] = {header(sdma::kOpSrbmWrite) | sdma::kSrbmWrite_ByteEn.place(0xF), register_index, value};
  return emit(writer, words);
}

bool sdma_vm_flush(AmdPolarisCommandWriter& writer, const SdmaConfig& config, uint32_t vmid, uint64_t directory_address) {
  if (vmid > 15 || (directory_address & (kGpuPageBytes - 1)) != 0) [[unlikely]] return false;
  const uint32_t nop = config.hang_workaround_nop ? 1 : 0;
  if (!writer.room(2 * sdma::kSrbmWriteDwords + nop + sdma::kPollRegmemDwords)) [[unlikely]] return false;
  if (!sdma_write_register(writer, page_table_base_register(vmid), static_cast<uint32_t>(directory_address >> kGpuPageShift)) ||
      !sdma_write_register(writer, reg::kVmInvalidateRequest, 1u << vmid)) [[unlikely]] {
    return false;
  }
  if (nop != 0) writer.put(kNop);
  writer.put(poll_regmem_header(false, 0, false));
  writer.put(reg::kVmInvalidateRequest << 2);
  writer.put(0);
  writer.put(0);
  writer.put(0);
  writer.put(sdma::kPollRegmem_RetryCount.place(0xFFF) | sdma::kPollRegmem_Interval.place(10));
  return true;
}

bool sdma_copy(AmdPolarisCommandWriter& writer, uint64_t source, uint64_t destination, uint64_t bytes) {
  if (bytes == 0 || bytes > kSdmaMaxCopyBytes) [[unlikely]] return false;
  const uint32_t words[] = {header(sdma::kOpCopy, sdma::kSubopCopyLinear), static_cast<uint32_t>(bytes), 0, lo32(source), hi32(source),
                            lo32(destination), hi32(destination)};
  return emit(writer, words);
}

bool sdma_fill(AmdPolarisCommandWriter& writer, uint64_t destination, uint32_t pattern, uint64_t bytes) {
  if (bytes == 0 || bytes > kSdmaMaxCopyBytes || (bytes & 3) != 0 || (destination & 3) != 0) [[unlikely]] return false;
  const uint32_t words[] = {header(sdma::kOpConstFill), lo32(destination), hi32(destination), pattern, static_cast<uint32_t>(bytes)};
  return emit(writer, words);
}

bool sdma_copy_all(AmdPolarisCommandWriter& writer, uint64_t source, uint64_t destination, uint64_t bytes) {
  if (bytes == 0) [[unlikely]] return false;
  const uint64_t packets = (bytes + kSdmaMaxCopyBytes - 1) / kSdmaMaxCopyBytes;
  if (packets > (UINT64_MAX / sdma::kCopyLinearDwords) || !writer.room(packets * sdma::kCopyLinearDwords)) [[unlikely]] return false;
  uint64_t done = 0;
  while (done < bytes) {
    const uint64_t left = bytes - done;
    const uint64_t chunk = left < kSdmaMaxCopyBytes ? left : kSdmaMaxCopyBytes;
    if (!sdma_copy(writer, source + done, destination + done, chunk)) [[unlikely]] return false;
    done += chunk;
  }
  return true;
}

bool sdma_fill_all(AmdPolarisCommandWriter& writer, uint64_t destination, uint32_t pattern, uint64_t bytes) {
  if (bytes == 0 || (bytes & 3) != 0 || (destination & 3) != 0) [[unlikely]] return false;
  const uint64_t packets = (bytes + kSdmaMaxCopyBytes - 1) / kSdmaMaxCopyBytes;
  if (!writer.room(packets * sdma::kConstantFillDwords)) [[unlikely]] return false;
  uint64_t done = 0;
  while (done < bytes) {
    const uint64_t left = bytes - done;
    const uint64_t chunk = left < kSdmaMaxCopyBytes ? left : kSdmaMaxCopyBytes;   // 0x3FFFE0 is a multiple of 4
    if (!sdma_fill(writer, destination + done, pattern, chunk)) [[unlikely]] return false;
    done += chunk;
  }
  return true;
}

bool sdma_write_memory(AmdPolarisCommandWriter& writer, uint64_t destination, ArrayView<const uint32_t> values) {
  if (values.empty() || values.size() > kSdmaMaxWriteDwords || (destination & 3) != 0) [[unlikely]] return false;
  if (!writer.room(values.size() + 4)) [[unlikely]] return false;
  writer.put(header(sdma::kOpWrite, sdma::kSubopWriteLinear));
  writer.put(lo32(destination));
  writer.put(hi32(destination));
  writer.put(static_cast<uint32_t>(values.size()));
  for (const uint32_t value : values) writer.put(value);
  return true;
}

bool sdma_copy_ptes(AmdPolarisCommandWriter& writer, uint64_t source, uint64_t destination, uint32_t count) {
  if (count == 0 || count > kSdmaMaxCopyBytes / 8 || ((source | destination) & 7) != 0) [[unlikely]] return false;
  return sdma_copy(writer, source, destination, uint64_t{count} * 8);
}

bool sdma_write_ptes(AmdPolarisCommandWriter& writer, uint64_t destination, ArrayView<const uint64_t> entries) {
  if (entries.empty() || entries.size() > kSdmaMaxWriteDwords / 2 || (destination & 7) != 0) [[unlikely]] return false;
  if (!writer.room(entries.size() * 2 + 4)) [[unlikely]] return false;
  writer.put(header(sdma::kOpWrite, sdma::kSubopWriteLinear));
  writer.put(lo32(destination));
  writer.put(hi32(destination));
  writer.put(static_cast<uint32_t>(entries.size() * 2));
  for (const uint64_t entry : entries) {
    writer.put(lo32(entry));
    writer.put(hi32(entry));
  }
  return true;
}

bool sdma_generate_ptes(AmdPolarisCommandWriter& writer, uint64_t destination, uint64_t first, uint32_t increment, uint64_t flags,
                        uint32_t count) {
  if (count == 0 || count > kSdmaMaxGenerateEntries || (destination & 7) != 0) [[unlikely]] return false;
  const uint32_t words[] = {header(sdma::kOpGenPtepde), lo32(destination), hi32(destination), lo32(flags), hi32(flags), lo32(first),
                            hi32(first), increment, 0, count};
  return emit(writer, words);
}

bool sdma_ring_test(AmdPolarisCommandWriter& writer, uint64_t slot) {
  const uint32_t value = kRingTestValue;
  return sdma_write_memory(writer, slot, ArrayView<const uint32_t>(&value, 1));
}

}  // namespace hardware::amd_polaris
