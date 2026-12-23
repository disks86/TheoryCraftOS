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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Graph.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_nv30 {

namespace {
// PGRAPH (section 5).
constexpr uint32_t kDebug0 = 0x400080;
constexpr uint32_t kDebug1 = 0x400084;
constexpr uint32_t kDebug3 = 0x40008c;
constexpr uint32_t kDebug4 = 0x400090;
constexpr uint32_t kIntr = 0x400100;
constexpr uint32_t kNstatus = 0x400104;
constexpr uint32_t kNsource = 0x400108;
constexpr uint32_t kIntrEnCurie = 0x40013c;
constexpr uint32_t kIntrEnRankine = 0x400140;
constexpr uint32_t kCtxControl = 0x400144;
constexpr uint32_t kCtxUser = 0x400148;
constexpr uint32_t kSubchannelClass = 0x400160;
constexpr uint32_t kCtxctlStatus = 0x400300;
constexpr uint32_t kCtxctl = 0x400304;
constexpr uint32_t kUcodeStat = 0x400308;
constexpr uint32_t kXferMode = 0x400310;
constexpr uint32_t kUcodeIndex = 0x400324;
constexpr uint32_t kUcodeData = 0x400328;
constexpr uint32_t kCtxCur = 0x40032c;
constexpr uint32_t kCtxNext = 0x400330;
constexpr uint32_t kLimitViolPix = 0x400610;
constexpr uint32_t kStatus = 0x400700;
constexpr uint32_t kTrappedAddr = 0x400704;
constexpr uint32_t kTrappedData = 0x400708;
constexpr uint32_t kState = 0x400714;
constexpr uint32_t kFifo = 0x400720;
constexpr uint32_t kRdiIndex = 0x400750;
constexpr uint32_t kRdiData = 0x400754;
constexpr uint32_t kCtxTable = 0x400780;
constexpr uint32_t kCtxPointer = 0x400784;
constexpr uint32_t kCtxXfer = 0x400788;
constexpr uint32_t kVtxProtection = 0x402000;
constexpr uint32_t kPixelUnit = 0x405000;
// Elsewhere.
constexpr uint32_t kPbusUnits = 0x001540;
constexpr uint32_t kPfbCfg0 = 0x100200;
constexpr uint32_t kPfbCfg1 = 0x100204;
constexpr uint32_t kPfbTagMax = 0x100320;
constexpr uint32_t kPmpegTile = 0x00b000;
constexpr uint32_t kPmpegTileRegions = 8;   // section 5: the PMPEG mirror holds regions 0-7
// RDI (Rankine).
constexpr uint32_t kRdiTile = 0x00ea0010;
constexpr uint32_t kRdiLimit = 0x00ea0030;
constexpr uint32_t kRdiPitch = 0x00ea0050;
constexpr uint32_t kRdiZcomp = 0x00ea0090;

constexpr uint32_t kRankineTableBytes = 32 * 4;
constexpr uint32_t kLoaded = 0x01000000u;
constexpr uint64_t kPollUs = 10;

struct Pair {
  uint32_t offset;
  uint32_t value;
};
// Section 7, NV30-family step 4.
constexpr Pair kRankineDebug[] = {
    {kDebug1, 0x401287c0}, {0x400890, 0x01b463ff}, {kDebug3, 0xf2de0475}, {kDebug4, 0x00008000}, {kLimitViolPix, 0xf04bdff6},
    {0x400b80, 0x1003d888}, {0x400b84, 0x0c000000}, {0x400098, 0},         {0x40009c, 0x0005ad00}, {0x400b88, 0x62ff00ff},
    {0x4000a0, 0},          {0x4000a4, 8},          {0x4008a8, 0xb784a400}, {0x400ba0, 0x002f8685}, {0x400ba4, 0x00231f3f},
    {0x4008a4, 0x40000020},
};
// Step 5, NV34 only, through RDI.
constexpr Pair kNv34Rdi[] = {{0x00ea0004, 0x00200201}, {0x00ea0008, 0x00000008}, {0x00ea0000, 0x00000032}, {0x00e00004, 0x00000002}};

template <typename... T>
constexpr bool one_of(uint8_t c, T... values) {
  return ((c == values) || ...);
}

uint64_t round_up(uint64_t value, uint64_t to) { return (value + to - 1) / to * to; }
}  // namespace

const Nv30CurieContext* nv30_curie_context(uint8_t chipset) {
  for (const Nv30CurieContext& c : kNv30CurieContexts) {
    if (c.chipset == chipset) return &c;
  }
  return nullptr;
}

const Nv30RankineContext* nv30_rankine_context(uint16_t class_3d) {
  for (const Nv30RankineContext& c : kNv30RankineContexts) {
    if (c.class_3d == class_3d) return &c;
  }
  return nullptr;
}

bool nv30_apply_context_fills(ByteView image, const Nv30ContextFill* fills, uint32_t fill_count) {
  const ArrayView<const Nv30ContextFill> list(fills, fill_count);
  for (const Nv30ContextFill& f : list) {
    if (f.count == 0) continue;
    // The last word must lie inside: offset + (count - 1) * step + 4 <= size, without wrapping.
    const uint64_t last = uint64_t{f.offset} + uint64_t{f.count - 1} * f.step;
    if ((f.offset & 3) != 0 || (f.step & 3) != 0 || last > image.size() || image.size() - last < 4) [[unlikely]] return false;
    for (uint32_t k = 0; k < f.count; ++k) {
      if (!nv_memfifo::nvmf_store32(image, f.offset + uint64_t{k} * f.step, f.value)) [[unlikely]] return false;
    }
  }
  return true;
}

Optional<Nv30TileWords> nv30_tile_words(const Nv30Chip& chip, const Nv30TileRequest& r) {
  const uint64_t granularity = chip.tile_granularity;
  if (granularity == 0 || r.bytes == 0 || r.start % granularity != 0 || r.bytes % granularity != 0) [[unlikely]] return {};
  if (r.pitch == 0 || (r.pitch & 0xff) != 0 || r.pitch > 0xff00) [[unlikely]] return {};
  if (r.start >= (uint64_t{1} << 32) || r.bytes > (uint64_t{1} << 32) - r.start) [[unlikely]] return {};
  const uint32_t start = static_cast<uint32_t>(r.start);
  Nv30TileWords w;
  switch (chip.tile_form) {
    case Nv30TileForm::Nv10:
      if (start >= 0x80000000u) [[unlikely]] return {};
      w.tile = 0x80000000u | start;
      break;
    case Nv30TileForm::Enable: w.tile = start | 1u | (r.zeta ? 0x10u : 0u); break;
    case Nv30TileForm::ModeNoBank: w.tile = start | 1u; break;
    case Nv30TileForm::ModeBank3: w.tile = start | 1u | (r.zeta ? 0x08u : 0u); break;
  }
  w.limit = static_cast<uint32_t>(r.start + r.bytes - 1);
  w.pitch = r.pitch;
  return w;
}

uint32_t nv30_zcomp_tags(const Nv30Chip& chip, uint64_t bytes, uint32_t partitions) {
  const uint64_t parts = partitions == 0 ? 1 : partitions;
  switch (chip.zcomp_form) {
    case Nv30ZcompForm::None: return 0;
    case Nv30ZcompForm::Nv30:
    case Nv30ZcompForm::Nv35:
    case Nv30ZcompForm::Nv36: return static_cast<uint32_t>(round_up(((bytes + 63) / 64) / parts, 64));
    case Nv30ZcompForm::Curie: return static_cast<uint32_t>(round_up(((bytes + 127) / 128) / parts, 256));
  }
  return 0;
}

// Section 9. The format follows the document's advice for a new driver: format 2 (Z24S8 gradient) for a 32-bit depth buffer, format 1
// (Z16 gradient) for a 16-bit one; the Linux driver picks the other way round (status file, open gap).
uint32_t nv30_zcomp_word(const Nv30Chip& chip, uint32_t first, uint32_t count, bool bpp32, bool big_endian) {
  if (count == 0) return 0;
  const uint32_t last = first + count - 1;
  const uint32_t format = bpp32 ? 2u : 1u;
  switch (chip.zcomp_form) {
    case Nv30ZcompForm::None: return 0;
    case Nv30ZcompForm::Nv30: return (format << 24) | ((first >> 6) & 0xfffu) | (((last >> 6) & 0xfffu) << 12) | (big_endian ? 1u << 28 : 0u);
    case Nv30ZcompForm::Nv35: return (format << 26) | ((first >> 6) & 0x1fffu) | (((last >> 6) & 0x1fffu) << 13) | (big_endian ? 1u << 30 : 0u);
    case Nv30ZcompForm::Nv36: return (format << 28) | ((first >> 6) & 0x3fffu) | (((last >> 6) & 0x3fffu) << 14) | (big_endian ? 1u << 31 : 0u);
    case Nv30ZcompForm::Curie:
      if (!bpp32) return 0;   // Curie compresses only the 32-bit depth format (table C value 10)
      return 0x28000000u | ((first >> 8) & 0x1fffu) | (((last >> 8) & 0x1fffu) << 13) | (big_endian ? 1u << 30 : 0u);
  }
  return 0;
}

// ---- Initialisation ----

Nv30Status Nv30Graph::initialize(const Nv30Chip& chip, driver::IRegisterSpace& bar0, Nv30Instmem& instmem, const Nv30GraphConfig& config) {
  shutdown();
  if (!instmem.ready() || (!chip.rankine && !chip.curie)) [[unlikely]] return Nv30Status::Unsupported;
  if (chip.tile_regions > kNv30MaxTileRegions) [[unlikely]] return Nv30Status::Unsupported;
  curie_ = chip.curie ? nv30_curie_context(chip.chipset) : nullptr;
  rankine_ = chip.rankine ? nv30_rankine_context(chip.row.class_3d) : nullptr;
  if (!curie_ && !rankine_) [[unlikely]] return Nv30Status::Unsupported;
  context_bytes_ = curie_ ? curie_->image_bytes : rankine_->image_bytes;
  if (rankine_ && rankine_->image_bytes != chip.rankine_context_bytes) [[unlikely]] return Nv30Status::BadArgument;   // two tables disagree
  chip_ = chip;
  bar0_ = &bar0;
  config_ = config;
  if (chip.rankine) {
    const Optional<uint32_t> table = instmem.allocate(Nv30InstRegion::Objects, kRankineTableBytes, 16);
    if (!table.has_value()) [[unlikely]] return Nv30Status::OutOfMemory;
    if (!instmem.fill(table.value(), kRankineTableBytes, 0)) [[unlikely]] {
      (void)instmem.release(table.value());
      return Nv30Status::BadArgument;
    }
    context_table_ = table.value();
  }
  instmem_ = &instmem;
  for (uint32_t i = 0; i < kNv30MaxTileRegions; ++i) {
    regions_[i] = {};
    region_tags_[i] = 0;
  }
  // The tag pool of section 9: read(0x100320) + 1 tags, none when it reads 0.
  const uint32_t tags = chip.zcomp_form == Nv30ZcompForm::None ? 0 : bar0.read32(kPfbTagMax);
  if (tags == 0 || tags == 0xffffffffu || !tags_.reset(0, uint64_t{tags} + 1)) (void)tags_.reset(0, 0);
  if (chip.rankine) {
    init_rankine();
  } else {
    init_curie();
  }
  // Rankine step 8 (and the same for Curie): every tile region starts disabled.
  for (uint32_t i = 0; i < chip.tile_regions; ++i) write_region(i, {});
  return Nv30Status::Ok;
}

void Nv30Graph::shutdown() {
  if (instmem_ && context_table_ != 0) (void)instmem_->release(context_table_);
  instmem_ = nullptr;
  context_table_ = 0;
  context_bytes_ = 0;
  curie_ = nullptr;
  rankine_ = nullptr;
}

void Nv30Graph::rdi_write(uint32_t index, uint32_t value) {
  bar0_->write32(kRdiIndex, index);
  bar0_->write32(kRdiData, value);
}

void Nv30Graph::init_rankine() {
  driver::IRegisterSpace& r = *bar0_;
  r.write32(kCtxTable, context_table_ >> 4);                              // step 1
  r.write32(kIntr, 0xffffffffu);                                          // step 2
  r.write32(kIntrEnRankine, 0xffffffffu);
  r.write32(kDebug0, 0xffffffffu);                                        // step 3
  r.write32(kDebug0, 0);
  for (const Pair& p : kRankineDebug) r.write32(p.offset, p.value);       // step 4
  if (chip_.is(0x34)) {
    for (const Pair& p : kNv34Rdi) rdi_write(p.offset, p.value);          // step 5
  }
  r.write32(0x4000c0, 0x16);                                              // step 6
  r.write32(kCtxControl, 0x10000100);
  r.write32(kState, 0xffffffffu);
  r.write32(0x40075c, 1);
  const uint32_t cfg0 = r.read32(kPfbCfg0);                               // step 7
  const uint32_t cfg1 = r.read32(kPfbCfg1);
  r.write32(0x4009a4, cfg0);
  r.write32(0x4009a8, cfg1);
  if (!chip_.is(0x34)) {
    rdi_write(0x00ea0000, cfg0);
    rdi_write(0x00ea0004, cfg1);
  }
}

void Nv30Graph::init_curie() {
  driver::IRegisterSpace& r = *bar0_;
  const uint8_t c = chip_.chipset;
  r.write32(kUcodeIndex, 0);                                              // step 1
  for (uint32_t word : ArrayView<const uint32_t>(curie_->program, curie_->program_words)) r.write32(kUcodeData, word);
  r.write32(kCtxCur, 0);                                                  // step 2
  r.write32(kIntr, 0xffffffffu);                                          // step 3
  r.write32(kIntrEnCurie, 0xffffffffu);
  r.write32(kDebug0, 0xffffffffu);                                        // step 4
  r.write32(kDebug0, 0);
  r.write32(kDebug1, 0x401287c0);
  r.write32(kDebug3, 0xe0de8055);
  r.write32(kDebug4, 0x00008000);
  r.write32(kLimitViolPix, 0x00be3c5f);
  r.write32(kCtxControl, 0x10010100);                                     // step 5
  r.write32(kState, 0xffffffffu);
  const uint32_t units = r.read32(kPbusUnits) & 0xffu;                    // step 6
  if (units != 0) r.write32(kPixelUnit, static_cast<uint32_t>(__builtin_ctz(units)));
  if (c == 0x40) {                                                        // step 7
    r.write32(0x4009b0, 0x83280fff);
    r.write32(0x4009b4, 0x000000a0);
  } else {
    r.write32(0x400820, 0x83280eff);
    r.write32(0x400824, 0x000000a0);
  }
  if (one_of(c, 0x40, 0x45)) {                                          // step 8
    r.write32(0x4009b8, 0x0078e366);
    r.write32(0x4009bc, 0x0000014c);
  } else if (one_of(c, 0x41, 0x42)) {
    r.write32(0x400828, 0x007596ff);
    r.write32(0x40082c, 0x00000108);
  } else if (c == 0x43) {
    r.write32(0x400828, 0x0072cb77);
    r.write32(0x40082c, 0x00000108);
  } else if (one_of(c, 0x44, 0x46, 0x4a, 0x4c, 0x4e)) {
    r.write32(0x400860, 0);
    r.write32(0x400864, 0);
  } else if (one_of(c, 0x47, 0x49, 0x4b)) {
    r.write32(0x400828, 0x07830610);
    r.write32(0x40082c, 0x0000016a);
  }
  r.write32(0x400b38, 0x2ffff800);                                        // step 9
  r.write32(0x400b3c, 0x00006000);
  if (one_of(c, 0x44, 0x4a)) {                                          // step 10
    r.write32(0x400bc4, 0x1003d888);
    r.write32(0x400bbc, 0xb7a7b500);
  } else if (c == 0x46) {
    r.write32(0x400bc4, 0x0000e024);
    r.write32(0x400bbc, 0xb7a7b520);
  } else if (one_of(c, 0x4c, 0x4e, 0x67)) {
    r.write32(0x400bc4, 0x1003d888);
    r.write32(0x400bbc, 0xb7a7b540);
  }
  const uint32_t cfg0 = r.read32(kPfbCfg0);                               // step 11
  const uint32_t cfg1 = r.read32(kPfbCfg1);
  const uint32_t vramsz = config_.bar1_bytes == 0 ? 0 : static_cast<uint32_t>(config_.bar1_bytes - 1);
  if (c == 0x40) {
    r.write32(0x4009a4, cfg0);
    r.write32(0x4009a8, cfg1);
    r.write32(0x4069a4, cfg0);
    r.write32(0x4069a8, cfg1);
    r.write32(0x400820, 0);
    r.write32(0x400824, 0);
    r.write32(0x400864, vramsz);
    r.write32(0x400868, vramsz);
  } else {
    const bool low = one_of(c, 0x41, 0x42, 0x43, 0x45, 0x4e, 0x44, 0x4a);
    r.write32(low ? 0x4009f0 : 0x400df0, cfg0);
    r.write32(low ? 0x4009f4 : 0x400df4, cfg1);
    r.write32(0x4069f0, cfg0);
    r.write32(0x4069f4, cfg1);
    r.write32(0x400840, 0);
    r.write32(0x400844, 0);
    r.write32(0x4008a0, vramsz);
    r.write32(0x4008a4, vramsz);
  }
}

// ---- Contexts ----

Optional<uint32_t> Nv30Graph::create_context(uint32_t channel, Nv30Fifo& fifo) {
  if (!ready() || channel >= kNv30Channels - 1) [[unlikely]] return {};
  const Optional<uint32_t> image = instmem_->allocate(Nv30InstRegion::Contexts, context_bytes_, 16);
  if (!image.has_value()) [[unlikely]] return {};
  const uint32_t at = image.value();
  const Nv30ContextFill* fills = curie_ ? curie_->fills : rankine_->fills;
  const uint32_t fill_count = curie_ ? curie_->fill_count : rankine_->fill_count;
  bool ok = instmem_->fill(at, context_bytes_, 0);
  // The defaults go word by word: a Curie image lies above the shadowed window. The generator checked every fill against the size.
  for (const Nv30ContextFill& f : ArrayView<const Nv30ContextFill>(fills, fill_count)) {
    for (uint32_t k = 0; ok && k < f.count; ++k) ok = instmem_->write32(at + f.offset + k * f.step, f.value);
  }
  if (ok && curie_) ok = instmem_->write32(at, at >> 4);                                                         // word 0: its own address
  if (ok && rankine_) ok = instmem_->write32(at + rankine_->channel_offset, rankine_->channel_base | channel << 24);
  uint32_t flushed = 0;
  ok = ok && instmem_->read32(at, &flushed);   // posting: the image is complete before PGRAPH can be told about it
  if (ok && rankine_) ok = instmem_->write32(context_table_ + 4 * channel, at >> 4) && instmem_->read32(context_table_ + 4 * channel, &flushed);
  if (ok && curie_) ok = fifo.bind_context(channel, nv_memfifo::NvMemFifoNv40Context::Graphics, at) == Nv30Status::Ok;
  if (!ok) [[unlikely]] {
    if (rankine_) (void)instmem_->write32(context_table_ + 4 * channel, 0);
    (void)instmem_->release(at);
    return {};
  }
  return at;
}

Nv30Status Nv30Graph::destroy_context(uint32_t channel, uint32_t image, driver::ITimeSource& time) {
  if (!ready() || channel >= kNv30Channels - 1 || (image & 0xf) != 0) [[unlikely]] return Nv30Status::BadArgument;
  driver::IRegisterSpace& r = *bar0_;
  bool saved = true;
  r.clear_bits32(kFifo, 1);
  if (rankine_) {
    if ((r.read32(kCtxControl) & (1u << 16)) != 0 && ((r.read32(kCtxUser) >> 24) & 0x1fu) == channel) {
      r.write32(kCtxPointer, image >> 4);
      r.write32(kCtxXfer, 2);
      saved = r.poll32(kStatus, 0xffffffffu, 0, time, kNv30WaitUs, kPollUs);
      if (saved) {
        r.write32(kCtxControl, 0x10000000);
        r.write32(kCtxUser, (r.read32(kCtxUser) & 0x00ffffffu) | 0x1f000000u);
      }
    }
  } else {
    const uint32_t value = kLoaded | image >> 4;
    if (r.read32(kCtxCur) == value) {
      r.write32(kFifo, 0);
      r.write32(kCtxPointer, value);
      r.set_bits32(kXferMode, 1u << 5);
      r.set_bits32(kCtxctl, 1u << 0);
      saved = r.poll32(kCtxctlStatus, 1u, 0, time, kNv30WaitUs, kPollUs);
      if (saved) {
        r.clear_bits32(kCtxCur, kLoaded);
      } else {
        last_program_counter_ = r.read32(kUcodeStat) >> 24;
      }
    }
    if (saved && r.read32(kCtxNext) == value) r.clear_bits32(kCtxNext, kLoaded);
  }
  r.set_bits32(kFifo, 1);
  if (!saved) [[unlikely]] return Nv30Status::Timeout;   // PGRAPH may still write the image: it is not freed
  if (rankine_) {
    uint32_t flushed = 0;
    if (!instmem_->write32(context_table_ + 4 * channel, 0) || !instmem_->read32(context_table_ + 4 * channel, &flushed)) [[unlikely]] {
      return Nv30Status::BadArgument;
    }
  }
  return instmem_->release(image) ? Nv30Status::Ok : Nv30Status::BadArgument;
}

// ---- Interrupts and idle ----

bool Nv30Graph::interrupt(Nv30GraphReport* report) {
  Nv30GraphReport out;
  if (!ready()) [[unlikely]] {
    *report = out;
    return false;
  }
  driver::IRegisterSpace& r = *bar0_;
  const uint32_t intr = r.read32(kIntr);
  if (intr == 0xffffffffu) [[unlikely]] {
    out.device_gone = true;
    *report = out;
    return false;
  }
  if (intr == 0) {
    *report = out;
    return false;
  }
  out.intr = intr;
  out.nstatus = r.read32(kNstatus);
  out.nsource = r.read32(kNsource);
  const uint32_t trapped = r.read32(kTrappedAddr);
  out.data = r.read32(kTrappedData);
  out.subchannel = (trapped >> 16) & 7u;
  out.method = trapped & 0x1ffcu;
  if (rankine_) {
    out.channel = (trapped >> 20) & 0x1fu;
    out.object_class = r.read32(kSubchannelClass + 4 * out.subchannel);
  } else {
    out.context = r.read32(kCtxCur) & 0xfffffu;
    if ((intr & kNv30PgraphError) != 0 && (out.nsource & kNv30NsourceDmaVtxProtection) != 0) {
      r.write32(kVtxProtection, r.read32(kVtxProtection));   // section 14: read and written back unchanged
      out.vtx_protection_cleared = true;
    }
  }
  r.write32(kIntr, intr);
  r.write32(kFifo, 1);
  *report = out;
  return true;
}

bool Nv30Graph::poll_idle(driver::ITimeSource& time) {
  // Section 6: idle when STATUS reads 0; on the Curie chips bit 14 (SYNC_STALL) is ignored (status file: the document says "NV40").
  const uint32_t mask = chip_.curie ? ~(1u << 14) : 0xffffffffu;
  return bar0_->poll32(kStatus, mask, 0, time, kNv30WaitUs, kPollUs);
}

Nv30Status Nv30Graph::wait_idle(driver::ITimeSource& time) {
  if (!ready()) [[unlikely]] return Nv30Status::Unsupported;
  if (bar0_->read32(kStatus) == 0xffffffffu) [[unlikely]] return Nv30Status::NoDevice;
  return poll_idle(time) ? Nv30Status::Ok : Nv30Status::Timeout;
}

// ---- Tile regions ----

void Nv30Graph::write_region(uint32_t i, const Nv30TileWords& w) {
  driver::IRegisterSpace& r = *bar0_;
  const Nv30TileMirrors& m = chip_.mirrors;
  // PFB: limit, pitch, address, the address read back to flush, then ZCOMP.
  const uint32_t pfb = chip_.tile_base + 16 * i;
  r.write32(pfb + 4, w.limit);
  r.write32(pfb + 8, w.pitch);
  r.write32(pfb + 0, w.tile);
  (void)r.read32(pfb + 0);
  if (chip_.zcomp_base != 0) r.write32(chip_.zcomp_base + 4 * i, w.zcomp);
  // PGRAPH sets: limit and pitch before the address.
  const uint32_t sets[2] = {m.first_set, m.second_set};
  const uint32_t zcomps[2] = {m.zcomp_first, m.zcomp_second};
  for (uint32_t set : sets) {
    if (set == 0) continue;
    r.write32(set + 16 * i + 4, w.limit);
    r.write32(set + 16 * i + 8, w.pitch);
    r.write32(set + 16 * i + 0, w.tile);
  }
  for (uint32_t zcomp : zcomps) {
    if (zcomp != 0) r.write32(zcomp + 4 * i, w.zcomp);
  }
  if (m.rdi) {
    rdi_write(kRdiLimit + 4 * i, w.limit);
    rdi_write(kRdiPitch + 4 * i, w.pitch);
    rdi_write(kRdiTile + 4 * i, w.tile);
    if (m.zcomp_first != 0) rdi_write(kRdiZcomp + 4 * i, w.zcomp);   // not NV34, which has no compression
  }
  if (chip_.pmpeg_tile_mirror && i < kPmpegTileRegions) {
    r.write32(kPmpegTile + 16 * i + 4, w.limit);
    r.write32(kPmpegTile + 16 * i + 8, w.pitch);
    r.write32(kPmpegTile + 16 * i + 0, w.tile);
  }
  regions_[i] = w;
}

Nv30Status Nv30Graph::set_tile_region(uint32_t index, const Nv30TileRequest& request, bool big_endian, Nv30Fifo& fifo, driver::ITimeSource& time) {
  if (!ready()) [[unlikely]] return Nv30Status::Unsupported;
  if (index >= chip_.tile_regions) [[unlikely]] return Nv30Status::BadArgument;
  Nv30TileWords words;
  if (request.bytes != 0) {
    const Optional<Nv30TileWords> computed = nv30_tile_words(chip_, request);
    if (!computed.has_value()) [[unlikely]] return Nv30Status::BadArgument;
    words = computed.value();
  }
  // Tags: only for a compressed depth region, and only when the pool has room (no compression otherwise, as in section 9).
  uint32_t first_tag = 0;
  bool new_tags = false;
  const uint32_t count = request.compress && request.zeta && request.bytes != 0 ? nv30_zcomp_tags(chip_, request.bytes, config_.partitions) : 0;
  if (count != 0 && nv30_zcomp_word(chip_, 0, count, request.bpp32, big_endian) != 0) {
    const Optional<uint64_t> tags = tags_.allocate(count, chip_.zcomp_form == Nv30ZcompForm::Curie ? 256 : 64);
    if (tags.has_value()) {
      first_tag = static_cast<uint32_t>(tags.value());
      new_tags = true;
      words.zcomp = nv30_zcomp_word(chip_, first_tag, count, request.bpp32, big_endian);
    }
  }
  const Nv30Status paused = fifo.pause(time);
  if (paused != Nv30Status::Ok) [[unlikely]] {
    (void)fifo.resume();
    if (new_tags) (void)tags_.release(first_tag);
    return paused;
  }
  if (!poll_idle(time)) [[unlikely]] {
    (void)fifo.resume();
    if (new_tags) (void)tags_.release(first_tag);
    return Nv30Status::Timeout;
  }
  write_region(index, words);
  (void)fifo.resume();
  if (region_tags_[index] != 0) (void)tags_.release(region_tags_[index] - 1);
  region_tags_[index] = new_tags ? first_tag + 1 : 0;
  return Nv30Status::Ok;
}

}  // namespace hardware::nv_nv30
