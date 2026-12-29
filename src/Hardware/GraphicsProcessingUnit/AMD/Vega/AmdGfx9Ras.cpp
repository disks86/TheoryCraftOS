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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Ras.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePacketTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"

namespace hardware::amd_gfx9 {

namespace {

// Vega.Ras.md 5: the Aldebaran UTC ECC status registers (GC segment 0) and GCEA_ERR_STATUS; 6: MMEA0_ERR_STATUS, the others at the same
// place in each MMEA block (the blocks repeat every 0x140 dwords, as the counter registers of the companion's table show).
constexpr reg::Reg kGceaErrStatus{0, 0x0712};
constexpr reg::Reg kVml2MemEccStatus{0, 0x0867};
constexpr reg::Reg kVml2WalkerMemEccStatus{0, 0x0868};
constexpr reg::Reg kUtcl2MemEccStatus{0, 0x0869};
constexpr uint16_t kMmea0ErrStatus = 0x0411;
constexpr uint16_t kMmeaBlockStride = 0x140;
static_assert(ras::mmhub17::kRegisters[3].offset - ras::mmhub17::kRegisters[0].offset == kMmeaBlockStride,
              "the MMEA blocks of Vega.Ras.md 6 are 0x140 dwords apart");
static_assert(sizeof(ras::mmhub17::kRegisters) / sizeof(ras::mmhub17::kRegisters[0]) == 3 * kMmeaBlocks);

// The 15.8 GDS size limit (11.8: 64 KiB at most on GFX9).
constexpr uint32_t kMaxGdsBytes = 64 * 1024;
constexpr uint32_t kGdsClearWords = 7;
constexpr uint32_t kGdsPollUs = 1;

template <typename T, uint32_t N>
constexpr ArrayView<const T> view(const T (&array)[N]) {
  return ArrayView<const T>(array, N);
}

void add_hit(RasQuery* out, ArrayView<RasHit> hits, const RasHit& hit) {
  out->counts.correctable += hit.correctable;
  out->counts.uncorrectable += hit.uncorrectable;
  if (out->hits < hits.size()) hits[out->hits] = hit;
  ++out->hits;
}

}  // namespace

bool AmdGfx9Ras::supported(Chip chip) { return chip == Chip::kVega20 || chip == Chip::kArcturus || chip == Chip::kAldebaran; }

AmdGfx9Ras::Tables AmdGfx9Ras::tables(Chip chip) {
  switch (chip) {
    case Chip::kVega20: return Tables{view(ras::vega20::kRegisters), view(ras::vega20::kFields)};
    case Chip::kArcturus: return Tables{view(ras::arcturus::kRegisters), view(ras::arcturus::kFields)};
    case Chip::kAldebaran: return Tables{view(ras::aldebaran::kRegisters), view(ras::aldebaran::kFields)};
    default: return Tables{};
  }
}

bool AmdGfx9Ras::registers_mapped(const Tables& t) const {
  for (const ras::CounterRegister& r : t.registers) {
    uint32_t word = 0;
    if (!gc_.gc_word(reg::Reg{r.segment, r.offset}, &word)) [[unlikely]] return false;
  }
  return true;
}

bool AmdGfx9Ras::mmhub_word(uint16_t offset, uint32_t* word) const {
  const uint32_t base = gc_.bases().mmhub[0];
  if (base == 0) [[unlikely]] return false;
  *word = base + offset;
  return true;
}

void AmdGfx9Ras::walk_counters(const Tables& t, RasQuery* out, ArrayView<RasHit> hits) {
  const bool clear_by_write = gc_.chip() == Chip::kAldebaran;
  AmdGfx9Gc::IndexSelection selection(gc_, 0, 0, 0);
  for (uint32_t r = 0; r < t.registers.size(); ++r) {
    const ras::CounterRegister& counter = t.registers[r];
    const reg::Reg address{counter.segment, counter.offset};
    for (uint32_t se = 0; se < counter.ses; ++se) {
      for (uint32_t instance = 0; instance < counter.instances; ++instance) {
        selection.select(se, 0, instance);
        const uint32_t value = gc_.read(address);
        if (clear_by_write) gc_.write(address, 0);
        if (out == nullptr || value == 0) continue;
        for (uint32_t f = 0; f < t.fields.size(); ++f) {
          const ras::CounterField& field = t.fields[f];
          if (field.reg != r) continue;
          RasHit hit;
          hit.source = RasSource::kGfxCounter;
          hit.index = static_cast<uint16_t>(f);
          hit.se = static_cast<uint8_t>(se);
          hit.instance = static_cast<uint16_t>(instance);
          hit.correctable = ras_field(value, field.sec_shift, field.sec_width);
          hit.uncorrectable = ras_field(value, field.ded_shift, field.ded_width);
          if ((hit.correctable | hit.uncorrectable) != 0) add_hit(out, hits, hit);
        }
      }
    }
  }
  // The selection's destructor restores full broadcast (0xE0000000).
}

void AmdGfx9Ras::walk_utc_legacy(ArrayView<const ras::UtcGroup> groups, RasQuery* out, ArrayView<RasHit> hits) {
  // Vega.Ras.md 4: 255 to every index register and 0 to every count register, then each memory, then 255 back. (The Arcturus driver's
  // preamble clears the 2M count twice and never the 4K count; this follows the procedure the companion states, which clears both.)
  for (const ras::UtcGroup& g : groups) {
    gc_.write(reg::Reg{0, g.index_reg}, kUtcIndexIdle);
    gc_.write(reg::Reg{0, g.count_reg}, 0);
  }
  for (uint32_t group = 0; group < groups.size(); ++group) {
    const ras::UtcGroup& g = groups[group];
    for (uint32_t i = 0; i < g.memories; ++i) {
      gc_.write(reg::Reg{0, g.index_reg}, i);
      const uint32_t value = gc_.read(reg::Reg{0, g.count_reg});   // (the read clears it)
      if (out == nullptr || value == 0) continue;
      RasHit hit;
      hit.source = RasSource::kUtc;
      hit.index = static_cast<uint16_t>(group);
      hit.instance = static_cast<uint16_t>(i);
      hit.correctable = ras_field(value, g.sec_shift, g.sec_width);
      hit.uncorrectable = ras_field(value, g.ded_shift, g.ded_width);
      if ((hit.correctable | hit.uncorrectable) != 0) add_hit(out, hits, hit);
    }
  }
  for (const ras::UtcGroup& g : groups) gc_.write(reg::Reg{0, g.index_reg}, kUtcIndexIdle);
}

void AmdGfx9Ras::walk_utc_banked(RasQuery* out, ArrayView<RasHit> hits) {
  const ArrayView<const ras::UtcGroupBanked> groups = view(ras::aldebaran::kUtcGroups);
  for (uint32_t group = 0; group < groups.size(); ++group) {
    const ras::UtcGroupBanked& g = groups[group];
    const uint32_t instances = uint32_t{g.banks} * g.ways * g.blocks;
    for (uint32_t j = 0; j < instances; ++j) {
      gc_.write(reg::Reg{0, g.index_reg}, j);
      if (out != nullptr) {
        const uint32_t value = gc_.read(reg::Reg{0, g.count_reg});
        RasHit hit;
        hit.source = RasSource::kUtc;
        hit.index = static_cast<uint16_t>(group);
        hit.instance = static_cast<uint16_t>(j);
        hit.correctable = ras_field(value, g.sec_shift, g.sec_width);
        hit.uncorrectable = ras_field(value, g.ded_shift, g.ded_width);
        if ((hit.correctable | hit.uncorrectable) != 0) add_hit(out, hits, hit);
      }
      gc_.write(reg::Reg{0, g.count_reg}, 1u << g.write_counters_bit);
    }
  }
}

GcStatus AmdGfx9Ras::query(RasQuery* out, ArrayView<RasHit> hits) {
  *out = RasQuery{};
  if (!supported(gc_.chip())) [[unlikely]] return GcStatus::kBadArgument;
  const Tables t = tables(gc_.chip());
  if (!registers_mapped(t)) [[unlikely]] return GcStatus::kBadRegister;
  kernel::ScopedMutex guard(mutex_);
  walk_counters(t, out, hits);
  switch (gc_.chip()) {
    case Chip::kVega20: walk_utc_legacy(view(ras::vega20::kUtcGroups), out, hits); break;
    case Chip::kArcturus: walk_utc_legacy(view(ras::arcturus::kUtcGroups), out, hits); break;
    default: walk_utc_banked(out, hits); break;
  }
  return GcStatus::kOk;
}

GcStatus AmdGfx9Ras::reset() {
  if (!supported(gc_.chip())) [[unlikely]] return GcStatus::kBadArgument;
  const Tables t = tables(gc_.chip());
  if (!registers_mapped(t)) [[unlikely]] return GcStatus::kBadRegister;
  kernel::ScopedMutex guard(mutex_);
  walk_counters(t, nullptr, ArrayView<RasHit>());
  switch (gc_.chip()) {
    case Chip::kVega20: walk_utc_legacy(view(ras::vega20::kUtcGroups), nullptr, ArrayView<RasHit>()); break;
    case Chip::kArcturus: walk_utc_legacy(view(ras::arcturus::kUtcGroups), nullptr, ArrayView<RasHit>()); break;
    default: walk_utc_banked(nullptr, ArrayView<RasHit>()); break;
  }
  return GcStatus::kOk;
}

bool AmdGfx9Ras::ea_status_in_error(uint32_t value) const {
  return (kEaErrStatus_SdpRdrspStatus.take(value) | kEaErrStatus_SdpWrrspStatus.take(value) |
          kEaErrStatus_SdpRdrspDataparityError.take(value)) != 0;
}

GcStatus AmdGfx9Ras::query_error_status(RasErrorStatus* out) {
  *out = RasErrorStatus{};
  if (gc_.chip() != Chip::kAldebaran) [[unlikely]] return GcStatus::kBadArgument;
  uint32_t mmea_words[kMmeaBlocks] = {};
  for (uint32_t n = 0; n < kMmeaBlocks; ++n) {
    if (!mmhub_word(static_cast<uint16_t>(kMmea0ErrStatus + n * kMmeaBlockStride), &mmea_words[n])) [[unlikely]] {
      return GcStatus::kBadRegister;
    }
  }
  kernel::ScopedMutex guard(mutex_);
  {
    AmdGfx9Gc::IndexSelection selection(gc_, 0, 0, 0);
    for (uint32_t k = 0; k < kGceaErrStatusInstances; ++k) {
      selection.select(0, 0, k);
      const uint32_t value = gc_.read(kGceaErrStatus);
      if (ea_status_in_error(value)) out->gcea_in_error |= 1u << k;
      gc_.write(kGceaErrStatus, value | kEaErrStatus_ClearErrorStatus.place(1));
    }
  }
  struct Latched {
    reg::Reg r;
    bool* flag;
  };
  const Latched latched[] = {{kVml2MemEccStatus, &out->vml2}, {kVml2WalkerMemEccStatus, &out->vml2_walker}, {kUtcl2MemEccStatus, &out->utcl2}};
  for (const Latched& l : latched) {
    const uint32_t value = gc_.read(l.r);
    if (value == 0) continue;
    *l.flag = true;
    gc_.write(l.r, kUtcEccStatusClear);
  }
  amd_core::AmdCoreMmio& mmio = gc_.mmio();
  for (uint32_t n = 0; n < kMmeaBlocks; ++n) {
    const uint32_t value = mmio.read(mmea_words[n]);
    if (ea_status_in_error(value)) out->mmea_in_error |= 1u << n;
    mmio.write(mmea_words[n], value | kEaErrStatus_ClearErrorStatus.place(1));
  }
  return GcStatus::kOk;
}

GcStatus AmdGfx9Ras::query_mmhub(RasQuery* out, ArrayView<RasHit> hits) {
  *out = RasQuery{};
  if (gc_.chip() != Chip::kAldebaran) [[unlikely]] return GcStatus::kBadArgument;
  uint32_t probe = 0;
  if (!mmhub_word(0, &probe)) [[unlikely]] return GcStatus::kBadRegister;
  kernel::ScopedMutex guard(mutex_);
  amd_core::AmdCoreMmio& mmio = gc_.mmio();
  const ArrayView<const ras::CounterRegister> registers = view(ras::mmhub17::kRegisters);
  const ArrayView<const ras::CounterField> fields = view(ras::mmhub17::kFields);
  for (uint32_t r = 0; r < registers.size(); ++r) {
    const uint32_t value = mmio.read(probe + registers[r].offset);
    if (value == 0) continue;
    for (uint32_t f = 0; f < fields.size(); ++f) {
      const ras::CounterField& field = fields[f];
      if (field.reg != r) continue;
      RasHit hit;
      hit.source = RasSource::kMmhub;
      hit.index = static_cast<uint16_t>(f);
      hit.correctable = ras_field(value, field.sec_shift, field.sec_width);
      hit.uncorrectable = ras_field(value, field.ded_shift, field.ded_width);
      if ((hit.correctable | hit.uncorrectable) != 0) add_hit(out, hits, hit);
    }
  }
  return GcStatus::kOk;
}

GcStatus AmdGfx9Ras::reset_mmhub() {
  if (gc_.chip() != Chip::kAldebaran) [[unlikely]] return GcStatus::kBadArgument;
  uint32_t base = 0;
  if (!mmhub_word(0, &base)) [[unlikely]] return GcStatus::kBadRegister;
  kernel::ScopedMutex guard(mutex_);
  for (const ras::CounterRegister& r : view(ras::mmhub17::kRegisters)) gc_.mmio().write(base + r.offset, 0);
  return GcStatus::kOk;
}

void AmdGfx9Ras::gds_clear_packet(uint32_t bytes, uint32_t (&words)[7]) {
  namespace dma = amd_core::packet::pm4_gfx10::dma_data;   // (the DMA_DATA layout is the same on GFX9: AmdgpuCore.Packets.md)
  words[0] = amd_core::pm4::type3_header(dma::kOpcode, kGdsClearWords - 2);   // count 5
  words[1] = dma::kCpSync.place(1) | (1u << dma::kDstSelShift) | (2u << dma::kSrcSelShift) | (0u << dma::kEngineShift);
  words[2] = 0;   // immediate data 0
  words[3] = 0;
  words[4] = 0;   // GDS address 0
  words[5] = 0;
  words[6] = dma::kCmdRawWait.place(1) | (bytes & ((1u << 26) - 1));
}

GcStatus AmdGfx9Ras::clear_gds(amd_core::AmdCoreRing& ring, uint64_t timeout_us) {
  if (!supported(gc_.chip())) [[unlikely]] return GcStatus::kBadArgument;
  const uint32_t bytes = gds_info(gc_.chip()).gds_bytes;
  if (bytes == 0) return GcStatus::kOk;
  if (bytes > kMaxGdsBytes) [[unlikely]] return GcStatus::kBadArgument;
  if (ring.type() != amd_core::RingType::kCompute || !ring.ready()) [[unlikely]] return GcStatus::kBadArgument;
  uint32_t start = 0;
  if (ring.begin(kGdsClearWords, &start) != amd_core::RingError::kNone) [[unlikely]] return GcStatus::kBadArgument;
  gc_.write(reg::gc::kGdsVmid0Base, 0);
  gc_.write(reg::gc::kGdsVmid0Size, bytes);
  uint32_t words[kGdsClearWords];
  gds_clear_packet(bytes, words);
  const ArrayView<uint32_t> ring_words = ring.words();
  for (uint32_t i = 0; i < kGdsClearWords; ++i) ring_words[(start + i) & (ring.size_words() - 1)] = words[i];
  ring.commit(kGdsClearWords);
  driver::ITimeSource& clock = gc_.time();
  const uint64_t begin = clock.now_us();
  GcStatus status = GcStatus::kOk;
  while (ring.read_position() != ring.position()) {
    if (clock.now_us() - begin >= timeout_us) [[unlikely]] {
      status = GcStatus::kTimeout;
      break;
    }
    clock.delay_us(kGdsPollUs);
  }
  gc_.write(reg::gc::kGdsVmid0Size, 0);
  return status;
}

const char* AmdGfx9Ras::hit_name(Chip chip, const RasHit& hit) {
  switch (hit.source) {
    case RasSource::kGfxCounter: {
      ArrayView<const char* const> names;
      switch (chip) {
        case Chip::kVega20: names = view(ras::vega20::kFieldNames); break;
        case Chip::kArcturus: names = view(ras::arcturus::kFieldNames); break;
        case Chip::kAldebaran: names = view(ras::aldebaran::kFieldNames); break;
        default: return "";
      }
      return hit.index < names.size() ? names[hit.index] : "";
    }
    case RasSource::kUtc: {
      // The UTC groups have no sub-block names in the tables; name them by their count registers' order of Vega.Ras.md 4.
      static constexpr const char* kLegacy[] = {"VM_L2_MEM", "VM_L2_WALKER_MEM", "ATC_L2_CACHE_2M", "ATC_L2_CACHE_4K"};
      static constexpr const char* kArcturus[] = {"VML2_MEM", "VML2_WALKER_MEM", "UTCL2_MEM", "ATC_L2_CACHE_2M", "ATC_L2_CACHE_4K"};
      static constexpr const char* kAldebaran[] = {"VML2_MEM", "VML2_WALKER_MEM", "UTCL2_MEM", "ATC_L2_CACHE_2M", "ATC_L2_CACHE_32K",
                                                   "ATC_L2_CACHE_4K"};
      static_assert(sizeof(kLegacy) / sizeof(kLegacy[0]) == sizeof(ras::vega20::kUtcGroups) / sizeof(ras::vega20::kUtcGroups[0]));
      static_assert(sizeof(kArcturus) / sizeof(kArcturus[0]) == sizeof(ras::arcturus::kUtcGroups) / sizeof(ras::arcturus::kUtcGroups[0]));
      static_assert(sizeof(kAldebaran) / sizeof(kAldebaran[0]) == sizeof(ras::aldebaran::kUtcGroups) / sizeof(ras::aldebaran::kUtcGroups[0]));
      ArrayView<const char* const> names;
      switch (chip) {
        case Chip::kVega20: names = view(kLegacy); break;
        case Chip::kArcturus: names = view(kArcturus); break;
        case Chip::kAldebaran: names = view(kAldebaran); break;
        default: return "";
      }
      return hit.index < names.size() ? names[hit.index] : "";
    }
    case RasSource::kMmhub: {
      const ArrayView<const char* const> names = view(ras::mmhub17::kFieldNames);
      return hit.index < names.size() ? names[hit.index] : "";
    }
  }
  return "";
}

}  // namespace hardware::amd_gfx9
