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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemQuirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

constexpr uint64_t kPage = 4096;

// Section 9.3: the big-core table (indexes 0 to 3 low, 4 to 7 high) and the LP (Cherry View form) table.
constexpr IntelSklPat kPatBigCore = {0x00030907u, 0x3B2B1B0Bu};
constexpr IntelSklPat kPatLp = {0x00000040u, 0x40404040u};

MemStatus read_back(intel_mem::IntelMemUncore& uncore, uint32_t offset, uint32_t mask, uint32_t wanted) {
  uint32_t value = 0;
  if (!uncore.read32(offset, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == 0xFFFFFFFFu && (wanted & mask) != (0xFFFFFFFFu & mask)) [[unlikely]] return MemStatus::Dead;
  if ((value & mask) != (wanted & mask)) [[unlikely]] return MemStatus::Invalid;
  return MemStatus::Ok;
}

}  // namespace

MemStatus decode_gmch(const IntelSklIdentity& identity, uint16_t control, IntelSklGmch* out) {
  *out = IntelSklGmch{};
  const intel_mem::IntelMemDevice device = identity.mem_device();
  if (!device.valid()) [[unlikely]] return MemStatus::BadArgument;
  out->ggtt_code = (control >> 6) & 3u;
  out->stolen_code = (control >> 8) & 0xFFu;
  if (out->ggtt_code == 0) [[unlikely]] return MemStatus::Invalid;   // "0 means no GGTT"
  MemStatus st = intel_mem::decode_gtt_size(device, control, 0, 0, &out->ggtt_table_bytes);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = intel_mem::decode_stolen_size(device, control, &out->stolen_bytes);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  out->ggtt_entries = intel_mem::ggtt_entries(device, out->ggtt_table_bytes);
  out->ggtt_address_bytes = intel_mem::ggtt_address_space(device, out->ggtt_table_bytes);
  return MemStatus::Ok;
}

MemStatus read_memory_layout(const IntelSklIdentity& identity, intel_mem::IntelMemUncore& uncore, driver::IRegisterSpace& config_space,
                             intel_mem::StolenLayout* out) {
  *out = intel_mem::StolenLayout{};
  const intel_mem::IntelMemDevice device = identity.mem_device();
  if (!device.valid()) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::StolenSources sources;
  sources.device = &config_space;
  const MemStatus st = intel_mem::probe_stolen(device, uncore, sources, out);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (out->ggtt_entries == 0) [[unlikely]] return MemStatus::Invalid;   // no GGTT
  return MemStatus::Ok;
}

bool stolen_allocatable(const intel_mem::StolenLayout& layout, uint64_t* start, uint64_t* bytes) {
  *start = *bytes = 0;
  const uint64_t usable = layout.allocatable_bytes();
  if (usable <= kStolenGuardBytes) return false;
  *start = layout.stolen_base + kStolenGuardBytes;
  *bytes = usable - kStolenGuardBytes;
  return true;
}

MemStatus ggtt_config(const IntelSklIdentity& identity, const intel_mem::StolenLayout& layout, const IntelSklGgttOptions& options,
                      intel_mem::GgttConfig* out) {
  *out = intel_mem::GgttConfig{};
  if (layout.ggtt_entries == 0) [[unlikely]] return MemStatus::Invalid;
  if ((options.scratch_bus & (kPage - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t space = layout.ggtt_bytes;
  if (options.framebuffer_bytes != 0 &&
      (options.framebuffer_start >= space || options.framebuffer_bytes > space - options.framebuffer_start)) [[unlikely]]
    return MemStatus::BadArgument;
  if (options.guc && (options.guc_wopcm_bytes == 0 || options.guc_wopcm_bytes >= intel_mem::IntelMemGgtt::kGucTop)) [[unlikely]]
    return MemStatus::BadArgument;
  if (options.guc_submission && !options.guc) [[unlikely]] return MemStatus::BadArgument;
  out->entries = layout.ggtt_entries;
  // The aperture shows the first part of the GGTT; it cannot be larger than the GGTT itself.
  out->mappable_bytes = options.aperture_bytes < space ? options.aperture_bytes : space;
  out->scratch_bus = options.scratch_bus;
  out->use_scratch = true;
  out->guc = options.guc;
  out->wopcm_bytes = options.guc ? options.guc_wopcm_bytes : 0;
  out->wc_mapping = ggtt_write_combined(identity);
  out->guc_running = options.guc_submission;
  out->preserve_start = options.framebuffer_start;
  out->preserve_bytes = options.framebuffer_bytes;
  return MemStatus::Ok;
}

IntelSklPat pat_values(const IntelSklIdentity& identity) { return identity.lp() ? kPatLp : kPatBigCore; }

MemStatus program_pat(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity) {
  const MemStatus st = intel_mem::IntelMemPat::program(uncore, nullptr);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return verify_pat(uncore, identity);
}

MemStatus verify_pat(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity) {
  const IntelSklPat wanted = pat_values(identity);
  const MemStatus st = read_back(uncore, intel_mem::IntelMemPat::kGen8PatLow, 0xFFFFFFFFu, wanted.low);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return read_back(uncore, intel_mem::IntelMemPat::kGen8PatHigh, 0xFFFFFFFFu, wanted.high);
}

IntelSklWalkerValues walker_values(const IntelSklIdentity& identity, bool uses_64k_pages, bool uses_2m_pages) {
  IntelSklWalkerValues values;
  values.l3_lra = identity.lp() ? kL3LraLp : kL3LraBigCore;
  values.gtt_cache = uses_2m_pages ? 0u : kGttCacheValue;
  values.gamw_64k = uses_64k_pages;
  return values;
}

MemStatus apply_walker_workarounds(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity, bool uses_64k_pages,
                                   bool uses_2m_pages) {
  const MemStatus st = intel_mem::IntelMemQuirks::apply_gtt_workarounds(uncore, uses_64k_pages, uses_2m_pages);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return verify_walker_workarounds(uncore, identity, uses_64k_pages, uses_2m_pages);
}

MemStatus verify_walker_workarounds(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity, bool uses_64k_pages,
                                    bool uses_2m_pages) {
  const IntelSklWalkerValues wanted = walker_values(identity, uses_64k_pages, uses_2m_pages);
  MemStatus st = read_back(uncore, kL3LraGpgpu, 0xFFFFFFFFu, wanted.l3_lra);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = read_back(uncore, kGttCacheEnable, 0xFFFFFFFFu, wanted.gtt_cache);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (wanted.gamw_64k) return read_back(uncore, kGamwEcoDevRwIa, kGamw64KMask, kGamw64KMask);
  return MemStatus::Ok;
}

}  // namespace hardware::intel_skl
