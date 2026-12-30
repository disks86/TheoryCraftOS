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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGrCtx.hpp"

namespace hardware::nv_turing {

namespace {

using S = NvTuringGrStatus;
using Topo = NvTuringGrTopology;
using G = NvTuringGoldenStep;
using F = nv_falcon::NvFalconStatus;

constexpr uint32_t kAllOnes = 0xffffffffu;

// MaxwellPascal 11.1.
constexpr uint32_t kBundleAddress = 0x400200, kBundleData = 0x400204, kBundleControl = 0x400208, kBundleDataHigh = 0x40020c;
constexpr uint32_t kGrStatusRefresh = 0x400700;
constexpr uint32_t kMethodControl = 0x404488, kMethodData = 0x40448c;
// MaxwellPascal 7.10.
constexpr uint32_t kIdleTimeout = 0x404154;
constexpr uint32_t kPowerMode = 0x404170;
constexpr uint32_t kSccInit = 0x40802c;
constexpr uint32_t kCurrentContext = 0x409b00;
constexpr uint32_t kInstanceContextLo = 0x210, kInstanceContextHi = 0x214;
constexpr uint64_t kWaitUs = 2'000'000;

// Turing's 64-bit bundles (nouveau's ctxtu102.c, a resolved fact: the status file).
constexpr NvTuringBundle kBuiltinBundles64[] = {
    {0x00001000, 1, 1, 0x00000004},
    {0x00002020, 64, 1, 0x00000000},
    {0x0001e100, 1, 1, 0x00000001},
};

bool dead(uint32_t value) { return value == kAllOnes; }

uint32_t popcount8(uint32_t value) { return static_cast<uint32_t>(__builtin_popcount(value & 0xffu)); }

// The checks of NvTuringGr's topology_ok that the code below indexes by.
bool topology_fits(const NvTuringChip& chip, const Topo& topo) {
  if (topo.gpc_nr == 0 || topo.gpc_nr > Topo::kMaxGpcs || topo.gpc_nr > chip.max_gpcs || topo.ppc_nr > Topo::kMaxPpcs) [[unlikely]] return false;
  if (topo.tpc_total == 0 || topo.sm_nr != topo.tpc_total || topo.sm_nr > Topo::kMaxSms) [[unlikely]] return false;
  for (uint32_t g = 0; g < topo.gpc_nr; ++g) {
    if (topo.tpc_nr[g] > Topo::kMaxTpcsPerGpc) [[unlikely]] return false;
  }
  for (uint32_t s = 0; s < topo.sm_nr; ++s) {
    if (topo.sm_gpc[s] >= topo.gpc_nr || topo.sm_tpc[s] >= topo.tpc_nr[topo.sm_gpc[s]]) [[unlikely]] return false;
  }
  return true;
}

// The PES-aware TPC number of 7.3 init_fs step 3 (nouveau's "nonpes_aware_tpc" computes the same). False when no PPC holds the TPC.
bool pes_tpc(const Topo& topo, uint32_t g, uint32_t t, uint32_t* out) {
  uint32_t before = 0;
  for (uint32_t p = 0; p < topo.ppc_nr; ++p) {
    const uint32_t mask = topo.ppc_tpc_mask[g][p];
    if (mask & (1u << t)) {
      *out = before + popcount8(mask & ((1u << t) - 1u));
      return true;
    }
    before += topo.ppc_tpc_nr[g][p];
  }
  return false;
}

bool aligned_below(uint64_t va, uint64_t align, uint64_t bytes) {
  return (va & (align - 1)) == 0 && va < kNvTuringGrBufferVaLimit && bytes <= kNvTuringGrBufferVaLimit - va;
}

bool buffers_ok(const NvTuringGrCtxSizes& sizes, const NvTuringGrCtxBuffers& buffers) {
  return aligned_below(buffers.pagepool, kNvTuringGrPagepoolAlign, sizes.pagepool) && aligned_below(buffers.bundle, kNvTuringGrBundleAlign, sizes.bundle) &&
         aligned_below(buffers.attrib, kNvTuringGrAttribAlign, sizes.attrib) && aligned_below(buffers.unknown, kNvTuringGrUnknownAlign, sizes.unknown) &&
         sizes.pagepool != 0 && sizes.bundle != 0 && sizes.attrib != 0 && sizes.unknown != 0;
}

uint32_t get32(ConstByteView bytes, uint32_t at) {
  return uint32_t{bytes[at]} | (uint32_t{bytes[at + 1]} << 8) | (uint32_t{bytes[at + 2]} << 16) | (uint32_t{bytes[at + 3]} << 24);
}
void put32(ByteView bytes, uint32_t at, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

// After one bundle: 0x400700 bit 2 clear (2 s), and GR idle first after a GO_IDLE bundle.
S after_bundle(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t address, uint32_t engine_status) {
  if ((address & 0xffffu) == 0xe100u) {
    if (const S s = nv_turing_gr_wait_idle(bar0, time, engine_status); s != S::Ok) [[unlikely]] return s;
  }
  uint32_t last = 0;
  if (!bar0.poll32(kGrStatusRefresh, 0x4, 0, time, kWaitUs, 10, &last)) [[unlikely]] return dead(last) ? S::Dead : S::Timeout;
  return S::Ok;
}

// The screen tile mapping and TP broadcast words of the Volta-and-later floorsweep (nouveau's gv100 rop_mapping, a resolved fact).
void rop_mapping(const NvTuringChip& chip, driver::IRegisterSpace& bar0, const Topo& topo) {
  const uint32_t head = (uint32_t{topo.tpc_total} << 8) | topo.screen_tile_row_offset;
  const uint32_t tiles = uint32_t{chip.max_gpcs} * chip.max_tpcs_per_gpc;
  const uint32_t regs = (tiles + 5) / 6;
  bar0.write32(0x418bb8, head);
  for (uint32_t i = 0; i < regs; ++i) {
    uint32_t data = 0;
    for (uint32_t j = 0; j < 6; ++j) {
      const uint32_t index = i * 6 + j;
      const uint32_t tile = index < Topo::kMaxTiles ? topo.tile[index] : 0u;
      data |= (tile & 0x1fu) << (j * 5);
    }
    bar0.write32(0x418b08 + 4 * i, data);
    bar0.write32(0x41bf00 + 4 * i, data);
    bar0.write32(0x40780c + 4 * i, data);
  }
  bar0.write32(0x41bfd0, head);
  for (uint32_t i = 0, j = 1; i < 5; ++i, j += 4) {
    uint32_t word = 0;
    for (uint32_t k = 0; k < 4; ++k) word |= (((uint32_t{1} << (j + k)) % topo.tpc_total) & 0xffu) << (8 * k);
    bar0.write32(0x41bfb0 + 4 * i, word);
  }
  bar0.write32(0x4078bc, head);
}

}  // namespace

NvTuringGrStatus nv_turing_grctx_params(const NvTuringChip& chip, NvTuringGrCtxParams* out) {
  if (chip.gsp_only() || !chip.graphics || chip.max_gpcs == 0 || out == nullptr) [[unlikely]] return S::Unsupported;
  NvTuringGrCtxParams p;
  p.bundle_size = 0x3000;
  p.bundle_min_gpm_fifo_depth = 0x180;
  p.pagepool_size = 0x20000;
  p.attrib_nr_max = 0x800;
  p.alpha_nr_max = 0xc00;
  p.alpha_nr = 0x800;
  p.unknown_size = 0x80000;
  if (chip.turing()) {
    p.bundle_token_limit = 0xa80;
    p.attrib_nr = 0x700;
    p.gfxp_nr = 0xfa8;
    p.sm_id_tpc088 = true;
    p.all_unit_enables = true;
    p.r419c0c = true;
    p.builtin_bundle64 = true;
  } else if (chip.ga102_or_later() && chip.family == NvTuringFamily::Ga10x) {
    p.bundle_token_limit = 0x1140;
    p.attrib_nr = 0x4a1;
    p.gfxp_nr = 0xd28;
    p.r419ea8 = true;
  } else {
    return S::Unsupported;
  }
  *out = p;
  return S::Ok;
}

NvTuringGrStatus nv_turing_grctx_sizes(const NvTuringGrCtxParams& params, const NvTuringGrTopology& topo, NvTuringGrCtxSizes* out) {
  if (topo.gpc_nr == 0 || topo.tpc_total == 0 || topo.ppc_tpc_max == 0 || topo.ppc_nr == 0 || out == nullptr) [[unlikely]] return S::BadTopology;
  // Every factor is at most 16 bits (constants) or 8 bits (counts), so the 64-bit products cannot wrap; the result must fit 32 bits.
  const uint64_t s = uint64_t{params.alpha_nr_max} * topo.tpc_total +
                     uint64_t{topo.gpc_nr} * params.gfxp_nr * topo.ppc_nr * topo.ppc_tpc_max;
  const uint64_t bytes = (s * 0x20 + 127) & ~uint64_t{127};
  if (bytes > 0xffffffffu) [[unlikely]] return S::BadTopology;
  out->pagepool = params.pagepool_size;
  out->bundle = params.bundle_size;
  out->attrib = static_cast<uint32_t>(bytes);
  out->unknown = params.unknown_size;
  return S::Ok;
}

void NvTuringGrPatchList::write(uint32_t reg, uint32_t value) {
  const uint64_t at = uint64_t{pairs_} * 2;
  if (at + 2 > words_.size()) [[unlikely]] {
    overflowed_ = true;
    return;
  }
  words_[at] = reg;
  words_[at + 1] = value;
  ++pairs_;
}

NvTuringGrStatus nv_turing_grctx_globals(const NvTuringChip& chip, const NvTuringGrCtxParams& params, const NvTuringGrTopology& topo,
                                         const NvTuringGrCtxSizes& sizes, const NvTuringGrCtxBuffers& buffers, INvTuringGrPatch& out) {
  if (!topology_fits(chip, topo) || topo.ppc_nr > chip.max_ppcs_per_gpc) [[unlikely]] return S::BadTopology;
  if (!buffers_ok(sizes, buffers)) [[unlikely]] return S::BadArgument;
  // 1. Page pool (the Pascal value of 0x408010).
  const uint32_t pp = static_cast<uint32_t>(buffers.pagepool >> 8);
  out.write(0x40800c, pp);
  out.write(0x408010, 0x8007d800u);
  out.write(0x419004, pp);
  out.write(0x419008, 0);
  // 2. Bundle buffer.
  const uint32_t b = static_cast<uint32_t>(buffers.bundle >> 8);
  const uint32_t state_limit = params.bundle_min_gpm_fifo_depth < sizes.bundle / 0x20 ? params.bundle_min_gpm_fifo_depth : sizes.bundle / 0x20;
  out.write(0x408004, b);
  out.write(0x408008, 0x80000000u | (sizes.bundle >> 8));
  out.write(0x418e24, b);
  out.write(0x418e28, 0x80000000u | (sizes.bundle >> 8));
  out.write(0x4064c8, (state_limit << 16) | params.bundle_token_limit);
  // 3. Attribute buffer: the three of 11.2 and, from Volta on, 0x419e00 / 0x419e04 (in place of Pascal's 0x419b00 / 0x419b04).
  const uint32_t a = static_cast<uint32_t>(buffers.attrib >> 12);
  out.write(0x418810, 0x80000000u | a);
  out.write(0x419848, 0x10000000u | a);
  out.write(0x419c2c, 0x10000000u | a);
  out.write(0x419e00, a);
  out.write(0x419e04, 0x80000000u | (sizes.attrib >> 7));
  // 4. Attribute setup, GP102-and-later form: beta areas after the alpha areas.
  out.write(0x405830, params.attrib_nr);
  out.write(0x40585c, params.alpha_nr);
  out.write(0x4064c4, ((params.alpha_nr / 4) << 16) | 0xffffu);
  uint32_t ao = 0;
  uint32_t bo = params.alpha_nr_max * topo.tpc_total;
  uint32_t n = 0;
  for (uint32_t g = 0; g < topo.gpc_nr; ++g) {
    for (uint32_t p = 0; p < chip.max_ppcs_per_gpc; ++p, ++n) {
      if (p >= topo.ppc_nr || topo.ppc_tpc_mask[g][p] == 0) continue;
      const uint32_t as = params.alpha_nr * topo.ppc_tpc_nr[g][p];
      const uint32_t bs = params.attrib_nr * topo.ppc_tpc_max;
      const uint32_t gs = params.gfxp_nr * topo.ppc_tpc_max;
      out.write(nv_turing_ppc_unit(g, p, 0xc0), gs);
      out.write(nv_turing_ppc_unit(g, p, 0xf4), bo);
      out.write(nv_turing_ppc_unit(g, p, 0xf0), bs);
      bo += gs;
      out.write(nv_turing_ppc_unit(g, p, 0xe4), as);
      out.write(nv_turing_ppc_unit(g, p, 0xf8), ao);
      ao += params.alpha_nr_max * topo.ppc_tpc_nr[g][p];
      out.write(0x418ea0 + 4 * n, bs);
    }
  }
  out.write(0x4181e4, 0x100);
  out.write(0x41befc, 0x100);
  // The fourth buffer.
  const uint32_t u = static_cast<uint32_t>(buffers.unknown >> 8);
  out.write(0x408070, u);
  out.write(0x408074, sizes.unknown >> 8);
  out.write(0x419034, u);
  out.write(0x408078, 0);
  return S::Ok;
}

ArrayView<const NvTuringBundle> nv_turing_builtin_bundles64() {
  return ArrayView<const NvTuringBundle>(kBuiltinBundles64, sizeof(kBuiltinBundles64) / sizeof(kBuiltinBundles64[0]));
}

NvTuringGrStatus nv_turing_gr_send_bundle_rows(driver::IRegisterSpace& bar0, driver::ITimeSource& time, ArrayView<const NvTuringBundle> rows,
                                               bool wide, uint32_t engine_status) {
  bar0.write32(kBundleControl, 0x80000000u);
  S result = S::Ok;
  bool first = true;
  uint64_t data = 0;
  for (const NvTuringBundle& row : rows) {
    if (first || row.value != data) {
      bar0.write32(kBundleData, static_cast<uint32_t>(row.value));
      if (wide) bar0.write32(kBundleDataHigh, static_cast<uint32_t>(row.value >> 32));
      data = row.value;
      first = false;
    }
    uint32_t address = row.address;
    for (uint32_t i = 0; i < row.count && result == S::Ok; ++i, address += row.pitch) {
      bar0.write32(kBundleAddress, address);
      result = after_bundle(bar0, time, address, engine_status);
    }
    if (result != S::Ok) [[unlikely]] break;
  }
  bar0.write32(kBundleControl, 0);
  return result;
}

NvTuringGrStatus nv_turing_gr_send_bundles(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvTuringRegisterList& list, bool wide,
                                           uint32_t engine_status) {
  bar0.write32(kBundleControl, 0x80000000u);
  S result = S::Ok;
  uint64_t data = 0;
  for (uint32_t i = 0; i < list.count(); ++i) {
    const NvTuringListEntry entry = list.at(i);
    if (i == 0 || entry.value != data) {
      bar0.write32(kBundleData, static_cast<uint32_t>(entry.value));
      if (wide) bar0.write32(kBundleDataHigh, static_cast<uint32_t>(entry.value >> 32));
      data = entry.value;
    }
    bar0.write32(kBundleAddress, entry.address);
    result = after_bundle(bar0, time, entry.address, engine_status);
    if (result != S::Ok) [[unlikely]] break;
  }
  bar0.write32(kBundleControl, 0);
  return result;
}

void nv_turing_gr_send_methods(driver::IRegisterSpace& bar0, const NvTuringRegisterList& list) {
  uint32_t data = 0;
  for (uint32_t i = 0; i < list.count(); ++i) {
    const NvTuringListEntry entry = list.at(i);
    const uint32_t value = static_cast<uint32_t>(entry.value);
    if (i == 0 || value != data) {
      bar0.write32(kMethodData, value);
      data = value;
    }
    // Bits 15:0 the class, 31:16 the method index (NvTuringFirmware checked that it fits 12 bits): the port's (M << 14) | C.
    bar0.write32(kMethodControl, 0x80000000u | entry.address);
  }
}

NvTuringGrStatus nv_turing_grctx_main(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvTuringGrCtxMain& main) {
  if (chip.gsp_only() || !chip.graphics) [[unlikely]] return S::Unsupported;
  if (main.firmware == nullptr || !main.firmware->loaded() || main.topology == nullptr || main.params == nullptr) [[unlikely]] return S::BadArgument;
  const Topo& topo = *main.topology;
  const NvTuringGrCtxParams& params = *main.params;
  if (!topology_fits(chip, topo) || topo.ppc_nr > chip.max_ppcs_per_gpc) [[unlikely]] return S::BadTopology;
  // Every SM's TPC must sit in a PPC before anything is written.
  for (uint32_t s = 0; s < topo.sm_nr; ++s) {
    uint32_t t = 0;
    if (!pes_tpc(topo, topo.sm_gpc[s], topo.sm_tpc[s], &t)) [[unlikely]] return S::BadTopology;
  }
  // The buffer checks of 11.2 before the first write.
  if (!buffers_ok(main.sizes, main.buffers)) [[unlikely]] return S::BadArgument;
  // 4.1: sw_ctx.
  const NvTuringRegisterList& ctx = main.firmware->ctx();
  for (uint32_t i = 0; i < ctx.count(); ++i) {
    const NvTuringListEntry entry = ctx.at(i);
    bar0.write32(entry.address, static_cast<uint32_t>(entry.value));
  }
  // 7.3 "golden context generation"; GA10x's warp error report mask from SM0's.
  if (const S s = nv_turing_gr_golden_prepare(chip, bar0); s != S::Ok) [[unlikely]] return s;
  if (params.r419ea8) bar0.write32(0x419ea8, bar0.read32(0x504728) | 0x08000000u);
  // 4.2.
  if (const S s = nv_turing_gr_wait_idle(bar0, time, main.engine_status); s != S::Ok) [[unlikely]] return s;
  const uint32_t idle_timeout = bar0.update32(kIdleTimeout, kAllOnes, 0);
  // 4.3: the buffers, written to the registers (they become part of the golden context).
  NvTuringGrDirectPatch direct(bar0);
  if (const S s = nv_turing_grctx_globals(chip, params, topo, main.sizes, main.buffers, direct); s != S::Ok) [[unlikely]] {
    bar0.write32(kIdleTimeout, idle_timeout);
    return s;
  }
  // 4.4: unit enables (0x418c6c bit 0 is no longer among them from Volta on).
  bar0.update32(0x41980c, 0x00000010u, 0x00000010u);
  bar0.update32(0x41be08, 0x00000004u, 0x00000004u);
  if (params.all_unit_enables) {
    bar0.update32(0x4064c0, 0x80000000u, 0x80000000u);
    bar0.update32(0x405800, 0x08000000u, 0x08000000u);
    bar0.update32(0x419c00, 0x00000008u, 0x00000008u);
  }
  // 4.5: floorsweeping of the context (the rest of 7.8 is in 7.3's init_fs, which ran with the GR init).
  for (uint32_t s = 0; s < topo.sm_nr; ++s) {
    const uint32_t g = topo.sm_gpc[s];
    uint32_t t = 0;
    (void)pes_tpc(topo, g, topo.sm_tpc[s], &t);   // checked above
    bar0.write32(nv_turing_tpc_unit(g, t, 0x608), s);
    if (params.sm_id_tpc088) bar0.write32(nv_turing_tpc_unit(g, t, 0x088), s);
  }
  uint32_t counts[4] = {};
  for (uint32_t g = 0; g < topo.gpc_nr; ++g) counts[g / 8] |= (uint32_t{topo.tpc_nr[g]} & 0xfu) << ((g % 8) * 4);
  for (uint32_t i = 0; i < 4; ++i) bar0.write32(0x405870 + 4 * i, counts[i]);
  rop_mapping(chip, bar0, topo);
  bar0.write32(0x406500, 0);
  // 4.6: idle, then the bundles with 0x400088 bits 18:17 cleared around them.
  if (const S s = nv_turing_gr_wait_idle(bar0, time, main.engine_status); s != S::Ok) [[unlikely]] {
    bar0.write32(kIdleTimeout, idle_timeout);
    return s;
  }
  bar0.update32(0x400088, 0x00060000u, 0);
  S bundles = nv_turing_gr_send_bundles(bar0, time, main.firmware->bundles(), false, main.engine_status);
  if (bundles == S::Ok) bundles = nv_turing_gr_send_bundles(bar0, time, main.firmware->veid_bundles(), false, main.engine_status);
  if (bundles == S::Ok) {
    bundles = params.builtin_bundle64 ? nv_turing_gr_send_bundle_rows(bar0, time, nv_turing_builtin_bundles64(), true, main.engine_status)
                                      : nv_turing_gr_send_bundles(bar0, time, main.firmware->bundles64(), true, main.engine_status);
  }
  bar0.update32(0x400088, 0x00060000u, 0x00060000u);
  // 4.7: the idle timeout back.
  bar0.write32(kIdleTimeout, idle_timeout);
  if (bundles != S::Ok) [[unlikely]] return bundles;
  // 4.8: method defaults.
  nv_turing_gr_send_methods(bar0, main.firmware->methods());
  // 4.9: chip fix-ups.
  if (params.r419c0c) {
    bar0.update32(0x419c0c, 0x80000000u, 0x80000000u);
    bar0.update32(0x40584c, 0x00000008u, 0);
    bar0.update32(0x400080, 0, 0);
  }
  // 4.10.
  return nv_turing_gr_wait_idle(bar0, time, main.engine_status);
}

const char* nv_turing_golden_step_name(NvTuringGoldenStep step) {
  switch (step) {
    case G::None: return "not started";
    case G::PowerOn: return "power mode on";
    case G::FecsReset: return "FECS reset";
    case G::PowerAuto: return "power mode auto";
    case G::Pointer: return "context pointer";
    case G::Bind: return "FECS bind";
    case G::Main: return "context generation";
    case G::Save: return "FECS golden save";
    case G::ReadBack: return "image read-back";
    case G::Done: return "done";
  }
  return "?";
}

NvTuringGoldenResult nv_turing_golden_generate(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                               const NvTuringGoldenSetup& setup) {
  NvTuringGoldenResult r;
  auto fail = [&r](G step, S status) {
    r.step = step;
    r.status = status;
    return r;
  };
  if (chip.gsp_only() || !chip.graphics) [[unlikely]] return fail(G::None, S::Unsupported);
  const uint64_t image = setup.golden.size();
  if (setup.main == nullptr || setup.fecs == nullptr || setup.memory == nullptr || (setup.instance & 0xfffu) != 0 || (setup.context_va & 0xfffu) != 0 ||
      image < kNvTuringGrImageHeaderBytes || (image & 3u) != 0 || image > 0xffffffffu - kNvTuringGrCtxReserved ||
      !aligned_below(setup.context_va, 0x1000, kNvTuringGrCtxReserved + image) || (setup.instance >> 12) > 0x0fffffffu) [[unlikely]] {
    return fail(G::None, S::BadArgument);
  }
  // 1. Power mode on, the FECS reset of 7.3, power mode auto, SCC RAM init.
  uint32_t last = 0;
  bar0.write32(kPowerMode, 0x12);
  if (!bar0.poll32(kPowerMode, 0x10, 0, time, kWaitUs, 10, &last)) [[unlikely]] return fail(G::PowerOn, dead(last) ? S::Dead : S::Timeout);
  if (chip.ga102_or_later()) {
    bar0.write32(0x409614, 0x00000010u);
    bar0.write32(0x41a614, 0x00000020u);
    time.delay_us(10);
    bar0.write32(0x409614, 0x00000110u);
    bar0.write32(0x41a614, 0x00000a20u);
    time.delay_us(10);
    const uint32_t fecs = bar0.read32(0x409614), gpccs = bar0.read32(0x41a614);
    if (dead(fecs) && dead(gpccs)) [[unlikely]] return fail(G::FecsReset, S::Dead);
  } else {
    bar0.write32(0x409614, 0x00000070u);
    time.delay_us(10);
    bar0.update32(0x409614, 0x00000700u, 0x00000700u);
    time.delay_us(10);
    if (dead(bar0.read32(0x409614))) [[unlikely]] return fail(G::FecsReset, S::Dead);
  }
  bar0.write32(kPowerMode, 0x10);
  if (!bar0.poll32(kPowerMode, 0x10, 0, time, kWaitUs, 10, &last)) [[unlikely]] return fail(G::PowerAuto, dead(last) ? S::Dead : S::Timeout);
  bar0.write32(kSccInit, 1);
  // 2. The context pointer: WFI mode, virtual (bit 2), past the reserved area.
  const uint64_t pointer = setup.context_va + kNvTuringGrCtxReserved;
  INvTuringGrCtxMemory& memory = *setup.memory;
  auto clear_pointer = [&memory] {
    const bool lo = memory.write_instance(kInstanceContextLo, 0);
    const bool hi = memory.write_instance(kInstanceContextHi, 0);
    return lo && hi;
  };
  if (!memory.write_instance(kInstanceContextLo, static_cast<uint32_t>(pointer) | 4u) ||
      !memory.write_instance(kInstanceContextHi, static_cast<uint32_t>(pointer >> 32))) [[unlikely]] {
    (void)clear_pointer();
    return fail(G::Pointer, S::Dead);
  }
  // 3. Bind, then the image header's ZCULL and PM words.
  const uint32_t word = 0x80000000u | static_cast<uint32_t>(setup.instance >> 12);
  r.fecs = setup.fecs->bind_pointer(word);
  if (r.fecs != F::Ok) [[unlikely]] {
    (void)clear_pointer();
    return fail(G::Bind, r.fecs == F::DeviceLost ? S::Dead : S::Firmware);
  }
  const uint32_t base = kNvTuringGrCtxReserved;
  if (!memory.write_context(base + 0x1c, 1) || !memory.write_context(base + 0x20, 0) || !memory.write_context(base + 0x28, 0) ||
      !memory.write_context(base + 0x2c, 0)) [[unlikely]] {
    (void)clear_pointer();
    return fail(G::Bind, S::Dead);
  }
  // 4. Main.
  if (const S s = nv_turing_grctx_main(chip, bar0, time, *setup.main); s != S::Ok) [[unlikely]] {
    (void)clear_pointer();
    return fail(G::Main, s);
  }
  // 5. Save, then the current context's valid bit cleared.
  r.fecs = setup.fecs->wfi_golden_save(word);
  if (r.fecs != F::Ok) [[unlikely]] {
    (void)clear_pointer();
    return fail(G::Save, r.fecs == F::DeviceLost ? S::Dead : S::Firmware);
  }
  bar0.update32(kCurrentContext, 0x80000000u, 0);
  // 6. The image, and the pointer cleared.
  const bool read = memory.read_context(base, setup.golden);
  const bool cleared = clear_pointer();
  if (!read || !cleared) [[unlikely]] return fail(G::ReadBack, S::Dead);
  if (get32(setup.golden, kNvTuringGrImageMagicOffset) != kNvTuringGrImageMagic) [[unlikely]] return fail(G::ReadBack, S::BadImage);
  r.step = G::Done;
  r.status = S::Ok;
  return r;
}

NvTuringGrStatus nv_turing_grctx_channel_image(ConstByteView golden, ByteView out, uint64_t patch_va, uint32_t patch_pairs) {
  if (golden.size() != out.size() || golden.size() < kNvTuringGrImageHeaderBytes || patch_pairs > kNvTuringGrPatchListPairs ||
      !aligned_below(patch_va, 0x1000, kNvTuringGrPatchListBytes)) [[unlikely]] {
    return S::BadArgument;
  }
  if (!out.copy_from(golden)) [[unlikely]] return S::BadArgument;
  put32(out, 0x10, patch_pairs);
  put32(out, 0x14, static_cast<uint32_t>(patch_va));
  put32(out, 0x18, static_cast<uint32_t>(patch_va >> 32));
  put32(out, 0x1c, 1);
  put32(out, 0x20, 0);
  put32(out, 0x28, 0);
  put32(out, 0x2c, 0);
  put32(out, 0xf4, 0);
  put32(out, 0xf8, 0);
  return S::Ok;
}

}  // namespace hardware::nv_turing
