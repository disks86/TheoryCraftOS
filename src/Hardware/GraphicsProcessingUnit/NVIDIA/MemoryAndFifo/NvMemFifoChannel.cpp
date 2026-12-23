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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoObjects.hpp"

namespace hardware::nv_memfifo {

namespace {

using A = NvMemFifoAperture;
using G = NvMemFifoGeneration;
using W = NvMemFifoWait;

constexpr uint64_t kTimeoutUs = 2'000'000;
constexpr uint64_t kIntervalUs = 10;
constexpr uint64_t kBit40 = uint64_t{1} << 40;

// PFIFO (5.4-5.7).
constexpr uint32_t kTimeslice = 0x002044;
constexpr uint32_t kNv40Unk2058 = 0x002058;
constexpr uint32_t kCaches = 0x002500;
constexpr uint32_t kMode = 0x002504;
constexpr uint32_t kChannelTable = 0x002600;     // NV50/G84, + 4c
constexpr uint32_t kPreempt = 0x002634;
constexpr uint32_t kPreemptPending = 1u << 20;
constexpr uint32_t kPreemptTsg = 0x01000000u;
constexpr uint32_t kCache1Push0 = 0x003200;
constexpr uint32_t kCache1Push1 = 0x003204;
constexpr uint32_t kCache1DmaPush = 0x003220;
constexpr uint32_t kCache1DmaPut = 0x003240;
constexpr uint32_t kCache1DmaGet = 0x003244;
constexpr uint32_t kCache1Pull0 = 0x003250;
constexpr uint32_t kGf100Channel = 0x003000;     // + 8c: table, +4 control
constexpr uint32_t kGk104Channel = 0x800000;     // + 8c: instance, +4 control
constexpr uint32_t kGk104EnableSet = 1u << 10;
constexpr uint32_t kGk104EnableClear = 1u << 11;
// Runlist block (5.9).
constexpr uint32_t kRbInternalDoorbell = 0x090;
constexpr uint32_t kRbPreempt = 0x098;

uint32_t target_code(A a) { return a == A::SystemCoherent ? 2u : a == A::SystemNonCoherent ? 3u : 0u; }

bool log2_of(uint32_t value, uint32_t* out) {
  if (value == 0 || (value & (value - 1)) != 0) return false;
  *out = static_cast<uint32_t>(__builtin_ctz(value));
  return true;
}

bool zero_range(ByteView view, uint64_t from, uint64_t to) {
  for (uint64_t at = from; at < to; at += 4) {
    if (!nvmf_store32(view, at, 0)) [[unlikely]] return false;
  }
  return true;
}

// One word of an NV04-NV4x RAMFC: register bits [shift + width - 1 : shift] go to RAMFC bits [at + width - 1 : at] of word `offset`.
struct SaveField {
  uint8_t offset;
  uint32_t reg;
  uint8_t width;   // 32: the whole register
  uint8_t shift;   // register bit position of the field
  uint8_t at;      // RAMFC bit position
};

constexpr SaveField kNv04Save[] = {
    {0x00, 0x003240, 32, 0, 0},  {0x04, 0x003244, 32, 0, 0},  {0x08, 0x00322c, 16, 0, 0}, {0x08, 0x0032a0, 16, 0, 16},
    {0x0c, 0x003228, 32, 0, 0},  {0x10, 0x003224, 32, 0, 0},  {0x14, 0x003280, 32, 0, 0}, {0x18, 0x003254, 32, 0, 0},
};
constexpr SaveField kNv10Save[] = {
    {0x00, 0x003240, 32, 0, 0}, {0x04, 0x003244, 32, 0, 0}, {0x08, 0x003248, 32, 0, 0}, {0x0c, 0x00322c, 16, 0, 0},
    {0x0c, 0x0032a0, 16, 0, 16}, {0x10, 0x003228, 32, 0, 0}, {0x14, 0x003224, 32, 0, 0}, {0x18, 0x003280, 32, 0, 0},
    {0x1c, 0x003254, 32, 0, 0},
};
constexpr SaveField kNv17Save[] = {
    {0x00, 0x003240, 32, 0, 0}, {0x04, 0x003244, 32, 0, 0}, {0x08, 0x003248, 32, 0, 0},  {0x0c, 0x00322c, 16, 0, 0},
    {0x0c, 0x0032a0, 16, 0, 16}, {0x10, 0x003228, 32, 0, 0}, {0x14, 0x003224, 32, 0, 0}, {0x18, 0x003280, 32, 0, 0},
    {0x1c, 0x003254, 32, 0, 0}, {0x20, 0x003268, 32, 0, 0}, {0x24, 0x003264, 32, 0, 0}, {0x28, 0x003260, 32, 0, 0},
    {0x2c, 0x00326c, 32, 0, 0}, {0x30, 0x00324c, 32, 0, 0},
};
constexpr SaveField kNv40Save[] = {
    {0x00, 0x003240, 32, 0, 0},  {0x04, 0x003244, 32, 0, 0},  {0x08, 0x003248, 32, 0, 0},  {0x0c, 0x00322c, 32, 0, 0},
    {0x10, 0x0032a0, 32, 0, 0},  {0x14, 0x003228, 32, 0, 0},  {0x18, 0x003224, 28, 0, 0},  {0x18, 0x002058, 2, 28, 28},
    {0x1c, 0x003280, 32, 0, 0},  {0x20, 0x003254, 32, 0, 0},  {0x24, 0x003268, 32, 0, 0},  {0x28, 0x003264, 32, 0, 0},
    {0x2c, 0x003260, 32, 0, 0},  {0x30, 0x00326c, 32, 0, 0},  {0x34, 0x00324c, 32, 0, 0},  {0x38, 0x0032e0, 32, 0, 0},
    {0x3c, 0x002044, 17, 0, 0},  {0x40, 0x0032e4, 32, 0, 0},  {0x44, 0x0032e8, 32, 0, 0},  {0x4c, 0x002088, 32, 0, 0},
    {0x50, 0x003300, 32, 0, 0},  {0x54, 0x00330c, 32, 0, 0},
};

ArrayView<const SaveField> save_table(G g) {
  switch (g) {
    case G::Nv04: return ArrayView<const SaveField>(kNv04Save);
    case G::Nv10: return ArrayView<const SaveField>(kNv10Save);
    case G::Nv17: return ArrayView<const SaveField>(kNv17Save);
    case G::Nv40: return ArrayView<const SaveField>(kNv40Save);
    default: return {};
  }
}

// 0x002044 (DMA_TIMESLICE) and 0x002058 are PFIFO-wide registers with other state beside the saved field: only the field is zeroed.
// Every other saved register is channel state and is zeroed whole (status file, open gaps).
constexpr bool shared_register(uint32_t reg) { return reg == kTimeslice || reg == kNv40Unk2058; }

constexpr uint32_t field_mask(uint8_t width) { return width >= 32 ? 0xffffffffu : (1u << width) - 1; }

bool gk104_style(const NvMemFifoChip& chip) { return chip.at_least(G::Kepler) && !chip.at_least(G::Ampere); }
bool ga100_style(const NvMemFifoChip& chip) { return chip.per_runlist_blocks && !chip.gsp_only; }
bool channel_id_ok(const NvMemFifoChip& chip, const NvMemFifoChannelRef& c) {
  if (ga100_style(chip)) return c.block_channels != 0 && c.id < c.block_channels && c.channel_ram != 0;
  if (chip.channels != 0) return c.id < chip.channels;
  return c.id <= 0xfff;
}
// The channel-descriptor form shared by GF100 0x003000 and GK104 0x800000: [27:0] instance >> 12, [29:28] target.
Optional<uint32_t> descriptor(const NvMemFifoChannelRef& c) {
  if ((c.instance & 0xfff) != 0 || c.instance >= kBit40 || c.aperture == A::Peer) [[unlikely]] return {};
  return (target_code(c.aperture) << 28) | static_cast<uint32_t>(c.instance >> 12);
}

struct ContextSlots {
  uint32_t offsets[2] = {};
  uint32_t count = 0;
};

ContextSlots context_slots(const NvMemFifoChip& chip, NvMemFifoContextEngine engine, uint32_t instance) {
  using E = NvMemFifoContextEngine;
  ContextSlots s;
  auto one = [&](uint32_t a) { s.offsets[0] = a, s.count = 1; };
  auto two = [&](uint32_t a, uint32_t b) { s.offsets[0] = a, s.offsets[1] = b, s.count = 2; };
  if (chip.generation == G::Fermi) {
    switch (engine) {
      case E::Gr: if (instance == 0) one(0x210); break;
      case E::Ce: if (instance < 2) one(0x230 + 0x10 * instance); break;
      case E::Mspdec: if (instance == 0) one(0x250); break;
      case E::Msppp: if (instance == 0) one(0x260); break;
      case E::Msvld: if (instance == 0) one(0x270); break;
      default: break;
    }
    return s;
  }
  switch (engine) {
    case E::Gr: if (instance == 0) one(0x210); break;
    case E::Sec: if (instance == 0 && chip.generation == G::Kepler) one(0x220); break;
    case E::Mspdec: if (instance == 0) one(0x250); break;
    case E::Msppp: if (instance == 0) one(0x260); break;
    case E::Msvld: if (instance == 0) one(0x270); break;
    case E::Vic: if (instance == 0) one(0x280); break;
    case E::Msenc: if (instance == 0) one(0x290); break;
    case E::Nvdec: if (instance == 0) two(0x210, 0x270); break;
    case E::Nvenc:
      if (instance == 0) two(0x210, 0x290);
      else if (instance < 16) one(0x210);
      break;
    case E::Ce: break;   // GV100+: the method buffer (handled by the caller); Kepler-Pascal: no context pointer
  }
  return s;
}

constexpr uint32_t kTarget = 0xac;
constexpr uint32_t kEngCtxValid = 1u << 16;
constexpr uint32_t kCeCtxValid = 1u << 17;
constexpr uint32_t kCeMethodBuffer = 0x220;

bool set_word_bits(ByteView block, uint32_t offset, uint32_t bits, bool set) {
  uint32_t v = 0;
  if (!nvmf_load32(ConstByteView(block.data(), block.size()), offset, &v)) [[unlikely]] return false;
  return nvmf_store32(block, offset, set ? (v | bits) : (v & ~bits));
}

bool gf100_contexts(const NvMemFifoChip& chip) { return chip.known() && chip.at_least(G::Fermi) && !chip.gsp_only; }

}  // namespace

// ---- RAMFC ----

bool nvmf_nv04_ramfc(const NvMemFifoChip& chip, ByteView ramfc, uint32_t channel, const NvMemFifoDmaChannel& dma) {
  if (!chip.known() || chip.at_least(G::Nv50) || channel >= chip.channels) [[unlikely]] return false;
  if ((dma.pushbuf_object & 0xf) != 0 || (dma.pushbuf_offset & 3) != 0) [[unlikely]] return false;
  const uint32_t object = dma.pushbuf_object >> 4;
  const bool nv40 = chip.generation == G::Nv40;
  if (!nv40 && object > 0xffff) [[unlikely]] return false;   // [15:0] DMA_INSTANCE
  const uint64_t base = uint64_t{chip.ramfc_bytes} * channel;
  if (!zero_range(ramfc, base, base + chip.ramfc_bytes)) [[unlikely]] return false;
  const uint32_t fetch = nvmf_nv04_dma_fetch(dma.big_endian);
  bool ok = nvmf_store32(ramfc, base + 0x00, dma.pushbuf_offset) && nvmf_store32(ramfc, base + 0x04, dma.pushbuf_offset);
  switch (chip.generation) {
    case G::Nv04:
      ok = ok && nvmf_store32(ramfc, base + 0x08, object) && nvmf_store32(ramfc, base + 0x10, fetch);
      break;
    case G::Nv10:
    case G::Nv17:
      ok = ok && nvmf_store32(ramfc, base + 0x0c, object) && nvmf_store32(ramfc, base + 0x14, fetch);
      break;
    default:   // NV40
      ok = ok && nvmf_store32(ramfc, base + 0x0c, object) && nvmf_store32(ramfc, base + 0x18, 0x30000000u | fetch) &&
           nvmf_store32(ramfc, base + 0x3c, 0x0001ffff);
      break;
  }
  return ok;
}

bool nvmf_nv50_ramfc(const NvMemFifoChip& chip, ByteView block, const NvMemFifoNv50Ramfc& r) {
  NvMemFifoNv50Channel layout;
  if (!nvmf_nv50_channel_layout(chip, &layout)) [[unlikely]] return false;
  uint32_t order = 0, ramht_log2 = 0;
  if (!log2_of(r.gpfifo.entries, &order) || order > 31 || (r.gpfifo.address & 7) != 0 || r.gpfifo.address >= kBit40) [[unlikely]] return false;
  if (!log2_of(r.ramht_entries, &ramht_log2) || ramht_log2 < 9 || uint64_t{r.ramht_entries} * 8 > layout.ramht_bytes) [[unlikely]] return false;
  if ((r.instance & 0xfff) != 0 || r.instance >= kBit40 || (r.pushbuf_object & 0xf) != 0 || r.pushbuf_object >= chip.instance_block_bytes)
      [[unlikely]]
    return false;
  const bool g84 = chip.generation == G::G84;
  if (g84 && r.instance + layout.ramfc >= (uint64_t{1} << 32)) [[unlikely]] return false;   // the table entry holds RAMFC >> 8 in [23:0]
  const uint64_t f = layout.ramfc;
  bool ok = zero_range(block, f, f + layout.ramfc_bytes) && nvmf_store32(block, f + 0x3c, 0x403f6078) &&
            nvmf_store32(block, f + 0x44, 0x01003fff) && nvmf_store32(block, f + 0x48, r.pushbuf_object >> 4) &&
            nvmf_store32(block, f + 0x50, static_cast<uint32_t>(r.gpfifo.address)) &&
            nvmf_store32(block, f + 0x54, (static_cast<uint32_t>(r.gpfifo.address >> 32) & 0xff) | (order << 16)) &&
            nvmf_store32(block, f + 0x60, 0x7fffffff) && nvmf_store32(block, f + 0x78, 0) && nvmf_store32(block, f + 0x7c, 0x30000fff) &&
            nvmf_store32(block, f + 0x80, ((ramht_log2 - 9) << 27) | (4u << 24) | (layout.ramht >> 4));
  if (g84) {
    ok = ok && nvmf_store32(block, f + 0x88, static_cast<uint32_t>((r.instance + layout.cache) >> 10)) &&
         nvmf_store32(block, f + 0x98, static_cast<uint32_t>(r.instance >> 12));
  }
  return ok;
}

bool nvmf_ramfc(const NvMemFifoChip& chip, ByteView block, const NvMemFifoRamfc& r) {
  if (!chip.known() || !chip.at_least(G::Fermi) || chip.gsp_only || block.size() < 0x1000) [[unlikely]] return false;
  uint32_t limit2 = 0;
  if (!log2_of(r.gpfifo.entries, &limit2) || limit2 > 31 || (r.gpfifo.address & 7) != 0 || r.gpfifo.address >= kBit40) [[unlikely]] return false;
  const bool gk104 = chip.at_least(G::Kepler);
  const bool gv100 = chip.at_least(G::Volta);
  const bool ga100 = chip.at_least(G::Ampere);
  if (r.privileged && !gk104) [[unlikely]] return false;      // GF100 has no HCE_PRIV_MODE in its RAMFC
  if (gk104 && r.channel > 0xfff) [[unlikely]] return false;
  if (ga100 && r.nonstall_vector > 0xfff) [[unlikely]] return false;
  if (!ga100 && ((r.userd & 0x1ff) != 0 || r.userd >= kBit40 || r.userd_aperture == A::Peer)) [[unlikely]] return false;

  bool ok = zero_range(block, 0, 0x200);
  if (!ga100) {
    ok = ok && nvmf_store32(block, 0x08, static_cast<uint32_t>(r.userd) | target_code(r.userd_aperture)) &&
         nvmf_store32(block, 0x0c, static_cast<uint32_t>(r.userd >> 32));
  }
  ok = ok && nvmf_store32(block, 0x10, 0x0000face) && nvmf_store32(block, 0x30, gv100 ? 0x7ffff902u : 0xfffff902u) &&
       nvmf_store32(block, 0x48, static_cast<uint32_t>(r.gpfifo.address)) &&
       nvmf_store32(block, 0x4c, (static_cast<uint32_t>(r.gpfifo.address >> 32) & 0xff) | (limit2 << 16)) &&
       nvmf_store32(block, 0x84, 0x20400000) && nvmf_store32(block, 0x94, 0x30000fff);
  if (!gv100) {
    ok = ok && nvmf_store32(block, 0x9c, 0x00000100) && nvmf_store32(block, 0xac, 0x0000001f) && nvmf_store32(block, 0xb8, 0xf8000000) &&
         nvmf_store32(block, 0xf8, 0x10003080) && nvmf_store32(block, 0xfc, 0x10000010);
  }
  if (!gk104) {
    ok = ok && nvmf_store32(block, 0x54, 0x00000002) && nvmf_store32(block, 0xa4, 0x1f1f1f1f) && nvmf_store32(block, 0xa8, 0x1f1f1f1f);
  } else {
    ok = ok && nvmf_store32(block, 0xe4, r.privileged ? 0x20u : 0u) && nvmf_store32(block, 0xe8, r.channel);
  }
  if (gv100) {
    ok = ok && nvmf_store32(block, 0xf4, 0x00001000u | (r.privileged ? 0x100u : 0u)) &&
         nvmf_store32(block, 0xf8, ga100 ? (0x80000000u | r.nonstall_vector) : 0x10003080u);
    // 0x218 (ENGINE_WFI_VEID) is outside RAMFC and keeps the block's value: subcontext 0 in a cleared block.
  }
  return ok;
}

// ---- Channel control ----

NvMemFifoWait nvmf_channel_bind(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoChannelRef& c) {
  if (!chip.known() || chip.gsp_only) [[unlikely]] return W::Unsupported;
  if (!chip.at_least(G::Nv50)) return c.id < chip.channels ? W::Ok : W::BadArgument;   // RAMFC is indexed by the channel id
  if (chip.generation == G::Nv50 || chip.generation == G::G84) {
    if (!chip.channel_usable(c.id) || (c.instance & 0xfff) != 0) [[unlikely]] return W::BadArgument;
    NvMemFifoNv50Channel layout;
    if (!nvmf_nv50_channel_layout(chip, &layout)) [[unlikely]] return W::Unsupported;
    const uint64_t ramfc = c.instance + layout.ramfc;
    uint32_t value = 0;
    if (chip.generation == G::Nv50) {
      if (ramfc >= kBit40) [[unlikely]] return W::BadArgument;
      value = static_cast<uint32_t>(ramfc >> 12);
    } else {
      if (ramfc >= (uint64_t{1} << 32)) [[unlikely]] return W::BadArgument;
      value = static_cast<uint32_t>(ramfc >> 8);
    }
    bar0.write32(kChannelTable + 4 * c.id, 0x80000000u | value);
    return W::Ok;
  }
  if (ga100_style(chip)) return channel_id_ok(chip, c) ? W::Ok : W::BadArgument;
  const Optional<uint32_t> desc = descriptor(c);
  if (!desc.has_value() || !channel_id_ok(chip, c)) [[unlikely]] return W::BadArgument;
  if (chip.generation == G::Fermi) {
    bar0.write32(kGf100Channel + 8 * c.id, 0xc0000000u | desc.value());
    return W::Ok;
  }
  if (c.runlist > 0xf) [[unlikely]] return W::BadArgument;
  bar0.write32(kGk104Channel + 8 * c.id, 0x80000000u | desc.value());
  bar0.update32(kGk104Channel + 8 * c.id + 4, 0x000f0000u, c.runlist << 16);
  return W::Ok;
}

NvMemFifoWait nvmf_channel_enable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoChannelRef& c) {
  if (!chip.known() || chip.gsp_only) [[unlikely]] return W::Unsupported;
  if (!chip.at_least(G::Nv50)) {
    if (c.id >= chip.channels) [[unlikely]] return W::BadArgument;
    bar0.set_bits32(kMode, 1u << c.id);
    return W::Ok;
  }
  if (chip.generation == G::Nv50 || chip.generation == G::G84) return W::Unsupported;   // scheduled by the runlist alone
  if (!channel_id_ok(chip, c)) [[unlikely]] return W::BadArgument;
  if (chip.generation == G::Fermi) {
    bar0.write32(kGf100Channel + 8 * c.id + 4, 0x001f0001);
    return W::Ok;
  }
  if (gk104_style(chip)) {
    bar0.set_bits32(kGk104Channel + 8 * c.id + 4, kGk104EnableSet);
    return W::Ok;
  }
  bar0.write32(c.channel_ram + 4 * c.id, static_cast<uint32_t>(NvMemFifoChannelRamCommand::Enable));
  bar0.write32(c.block + kRbInternalDoorbell, c.id);   // GFID 0: no virtualization
  return W::Ok;
}

NvMemFifoWait nvmf_channel_disable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoChannelRef& c) {
  if (!chip.known() || chip.gsp_only || !chip.at_least(G::Fermi)) [[unlikely]] return W::Unsupported;
  if (!channel_id_ok(chip, c)) [[unlikely]] return W::BadArgument;
  if (chip.generation == G::Fermi) {
    bar0.clear_bits32(kGf100Channel + 8 * c.id + 4, 1);
    return W::Ok;
  }
  if (gk104_style(chip)) {
    bar0.set_bits32(kGk104Channel + 8 * c.id + 4, kGk104EnableClear);
    return W::Ok;
  }
  bar0.write32(c.channel_ram + 4 * c.id, static_cast<uint32_t>(NvMemFifoChannelRamCommand::Disable));
  return W::Ok;
}

NvMemFifoWait nvmf_channel_preempt(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                   const NvMemFifoChannelRef& c, bool tsg, uint32_t tsg_id) {
  if (!chip.known() || chip.gsp_only || !chip.at_least(G::Fermi)) [[unlikely]] return W::Unsupported;
  if (tsg && (!chip.tsg || tsg_id > 0xfff)) [[unlikely]] return W::BadArgument;
  if (ga100_style(chip)) {
    if (!tsg || c.block == 0) [[unlikely]] return W::BadArgument;   // GA100+ preempt TSGs or the whole runlist only
    bar0.write32(c.block + kRbPreempt, kPreemptTsg | tsg_id);
    return bar0.poll32(c.block + kRbPreempt, kPreemptPending, 0, time, kTimeoutUs, kIntervalUs) ? W::Ok : W::Timeout;
  }
  if (!tsg && !channel_id_ok(chip, c)) [[unlikely]] return W::BadArgument;
  bar0.write32(kPreempt, tsg ? (kPreemptTsg | tsg_id) : c.id);
  return bar0.poll32(kPreempt, kPreemptPending, 0, time, kTimeoutUs, kIntervalUs) ? W::Ok : W::Timeout;
}

NvMemFifoWait nvmf_runlist_preempt(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t block) {
  if (!chip.known() || !ga100_style(chip)) [[unlikely]] return W::Unsupported;
  if (block == 0 || (block & 0x3ff) != 0) [[unlikely]] return W::BadArgument;
  bar0.write32(block + kRbPreempt, 0);
  return bar0.poll32(block + kRbPreempt, 1u << 21, 0, time, kTimeoutUs, kIntervalUs) ? W::Ok : W::Timeout;
}

NvMemFifoWait nvmf_channel_unbind(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoChannelRef& c) {
  if (!chip.known() || chip.gsp_only || !chip.at_least(G::Nv50)) [[unlikely]] return W::Unsupported;
  if (chip.generation == G::Nv50 || chip.generation == G::G84) {
    if (!chip.channel_usable(c.id)) [[unlikely]] return W::BadArgument;
    bar0.write32(kChannelTable + 4 * c.id, 0);
    return W::Ok;
  }
  if (!channel_id_ok(chip, c)) [[unlikely]] return W::BadArgument;
  if (chip.generation == G::Fermi) {
    bar0.write32(kGf100Channel + 8 * c.id, 0);
    return W::Ok;
  }
  if (gk104_style(chip)) {
    bar0.write32(kGk104Channel + 8 * c.id, 0);
    return W::Ok;
  }
  bar0.write32(c.channel_ram + 4 * c.id, static_cast<uint32_t>(NvMemFifoChannelRamCommand::ClearAll));
  return W::Ok;
}

NvMemFifoWait nvmf_channel_ram_command(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoChannelRef& c,
                                       NvMemFifoChannelRamCommand command) {
  if (!chip.known() || !ga100_style(chip)) [[unlikely]] return W::Unsupported;
  if (!channel_id_ok(chip, c)) [[unlikely]] return W::BadArgument;
  bar0.write32(c.channel_ram + 4 * c.id, static_cast<uint32_t>(command));
  return W::Ok;
}

NvMemFifoWait nvmf_nv04_channel_stop(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, ByteView ramfc, uint32_t channel) {
  if (!chip.known() || chip.at_least(G::Nv50)) [[unlikely]] return W::Unsupported;
  const uint64_t base = uint64_t{chip.ramfc_bytes} * channel;
  if (channel >= chip.channels || base > ramfc.size() || ramfc.size() - base < chip.ramfc_bytes) [[unlikely]] return W::BadArgument;
  const uint32_t channel_mask = chip.generation == G::Nv04 ? 0xfu : 0x1fu;
  bar0.write32(kCaches, 0);
  if ((bar0.read32(kCache1Push1) & channel_mask) == channel) {
    bar0.clear_bits32(kCache1DmaPush, 1);
    bar0.write32(kCache1Push0, 0);
    bar0.clear_bits32(kCache1Pull0, 1);
    // Save every field, then zero the saved bits of each register (a field that shares a register keeps the register's other bits).
    const ArrayView<const SaveField> table = save_table(chip.generation);
    uint32_t words[0x80 / 4] = {};
    for (const SaveField& f : table) {
      const uint32_t value = (bar0.read32(f.reg) >> f.shift) & field_mask(f.width);
      words[f.offset / 4] |= value << f.at;
    }
    if (!zero_range(ramfc, base, base + chip.ramfc_bytes)) [[unlikely]] return W::BadArgument;
    for (uint32_t i = 0; i < chip.ramfc_bytes / 4; ++i) {
      if (!nvmf_store32(ramfc, base + 4 * i, words[i])) [[unlikely]] return W::BadArgument;
    }
    for (const SaveField& f : table) {
      if (shared_register(f.reg)) bar0.clear_bits32(f.reg, field_mask(f.width) << f.shift);
      else bar0.write32(f.reg, 0);
    }
    bar0.write32(kCache1DmaGet, 0);
    bar0.write32(kCache1DmaPut, 0);
    bar0.write32(kCache1Push1, chip.channels - 1);
    bar0.write32(kCache1Push0, 1);
    bar0.write32(kCache1Pull0, 1);
  }
  bar0.clear_bits32(kMode, 1u << channel);
  bar0.write32(kCaches, 1);
  return W::Ok;
}

// ---- USERD ----

Optional<NvMemFifoUserdLocation> nvmf_userd_location(const NvMemFifoChip& chip, uint32_t channel, uint64_t array_bar1) {
  if (!chip.known() || (chip.channels != 0 && channel >= chip.channels) || channel > 0xfff) [[unlikely]] return {};
  NvMemFifoUserdLocation l;
  switch (chip.generation) {
    case G::Nv04:
    case G::Nv10:
    case G::Nv17:
      l = {NvMemFifoUserdKind::Bar0, 0x800000 + uint64_t{channel} * 0x10000, 0x10000};
      break;
    case G::Nv40:
      l = {NvMemFifoUserdKind::Bar0, 0xc00000 + uint64_t{channel} * 0x1000, 0x1000};
      break;
    case G::Nv50:
    case G::G84:
      l = {NvMemFifoUserdKind::Bar0, 0xc00000 + uint64_t{channel} * 0x2000, 0x2000};
      break;
    case G::Fermi:
      l = {NvMemFifoUserdKind::Bar1Array, array_bar1 + uint64_t{channel} * 0x1000, 0x1000};
      break;
    case G::Kepler:
    case G::Maxwell:
    case G::Pascal:
      l = {NvMemFifoUserdKind::Bar1Array, array_bar1 + uint64_t{channel} * 0x200, 0x200};
      break;
    default:
      l = {NvMemFifoUserdKind::Anywhere, 0, 0x200};
      break;
  }
  return l;
}

bool nvmf_userd_clear(ByteView userd) {
  for (uint32_t at = 0x40; at <= 0x5c; at += 4) {
    if (!nvmf_store32(userd, at, 0)) [[unlikely]] return false;
  }
  return nvmf_store32(userd, kNvmfUserdGetHi, 0) && nvmf_store32(userd, kNvmfUserdGpGet, 0) && nvmf_store32(userd, kNvmfUserdGpPut, 0);
}

// ---- Engine contexts ----

NvMemFifoWait nvmf_engine_context_bind(const NvMemFifoChip& chip, ByteView block, NvMemFifoContextEngine engine, uint32_t instance, uint64_t va) {
  if (!gf100_contexts(chip)) [[unlikely]] return W::Unsupported;
  if (block.size() < 0x1000 || (va & 0xfff) != 0 || va >= (uint64_t{1} << chip.va_bits)) [[unlikely]] return W::BadArgument;
  const bool gv100 = chip.at_least(G::Volta);
  if (engine == NvMemFifoContextEngine::Ce && gv100) {
    if (instance > 0xf) [[unlikely]] return W::BadArgument;
    const bool ok = nvmf_store32(block, kCeMethodBuffer, static_cast<uint32_t>(va)) &&
                    nvmf_store32(block, kCeMethodBuffer + 4, static_cast<uint32_t>(va >> 32)) && set_word_bits(block, kTarget, kCeCtxValid, true);
    return ok ? W::Ok : W::BadArgument;
  }
  const ContextSlots slots = context_slots(chip, engine, instance);
  if (slots.count == 0) return W::Unsupported;
  for (uint32_t i = 0; i < slots.count; ++i) {
    if (!nvmf_store32(block, slots.offsets[i], static_cast<uint32_t>(va) | 4u) ||
        !nvmf_store32(block, slots.offsets[i] + 4, static_cast<uint32_t>(va >> 32))) [[unlikely]]
      return W::BadArgument;
  }
  if (gv100 && engine == NvMemFifoContextEngine::Gr && !set_word_bits(block, kTarget, kEngCtxValid, true)) [[unlikely]] return W::BadArgument;
  return W::Ok;
}

NvMemFifoWait nvmf_engine_context_unbind(const NvMemFifoChip& chip, ByteView block, NvMemFifoContextEngine engine, uint32_t instance) {
  if (!gf100_contexts(chip)) [[unlikely]] return W::Unsupported;
  if (block.size() < 0x1000) [[unlikely]] return W::BadArgument;
  const bool gv100 = chip.at_least(G::Volta);
  if (engine == NvMemFifoContextEngine::Ce && gv100) {
    if (instance > 0xf) [[unlikely]] return W::BadArgument;
    const bool ok = set_word_bits(block, kTarget, kCeCtxValid, false) && nvmf_store32(block, kCeMethodBuffer, 0) &&
                    nvmf_store32(block, kCeMethodBuffer + 4, 0);
    return ok ? W::Ok : W::BadArgument;
  }
  const ContextSlots slots = context_slots(chip, engine, instance);
  if (slots.count == 0) return W::Unsupported;
  if (gv100 && engine == NvMemFifoContextEngine::Gr && !set_word_bits(block, kTarget, kEngCtxValid, false)) [[unlikely]] return W::BadArgument;
  for (uint32_t i = 0; i < slots.count; ++i) {
    if (!nvmf_store32(block, slots.offsets[i], 0) || !nvmf_store32(block, slots.offsets[i] + 4, 0)) [[unlikely]] return W::BadArgument;
  }
  return W::Ok;
}

}  // namespace hardware::nv_memfifo
