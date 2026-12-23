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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7L3.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

namespace sq7 = layout::gen7::l3sqcreg1;
namespace sq75 = layout::gen75::l3sqcreg1;
namespace c2_7 = layout::gen7::l3cntlreg2;
namespace c2_75 = layout::gen75::l3cntlreg2;
namespace c3 = layout::gen7::l3cntlreg3;
static_assert(sq7::kMmio == reg::kGen7L3sqcreg1 && c2_7::kMmio == reg::kGen7L3cntlreg2 && c3::kMmio == reg::kGen7L3cntlreg3);
static_assert(layout::gen75::scratch1::kMmio == reg::kHswScratch1 && layout::gen75::chicken3::kMmio == reg::kHswRowChicken3);
static_assert(layout::gen75::scratch1::kL3AtomicDisable.mask() == (1u << 27));
static_assert(sq7::kConvertDcUc.mask() == sq75::kConvertDcUc.mask() && sq7::kConvertTUc.mask() == sq75::kConvertTUc.mask() &&
              sq7::kConvertIsUc.mask() == sq75::kConvertIsUc.mask() && sq7::kConvertCUc.mask() == sq75::kConvertCUc.mask());
static_assert(c2_7::kUrbAllocation.mask() == c2_75::kUrbAllocation.mask() && c2_7::kDcAllocation.mask() == c2_75::kDcAllocation.mask() &&
              c2_7::kRoAllocation.mask() == c2_75::kRoAllocation.mask() && c2_7::kSlmEnable.mask() == c2_75::kSlmEnable.mask());
static_assert(layout::gen75::chicken3::kL3AtomicDisable.mask() == (1u << 6) &&
              layout::gen75::chicken3::kL3AtomicDisableMask.mask() == (1u << 22));

uint32_t total_ways(const doc::L3Config& c) {
  uint32_t sum = 0;
  for (uint8_t w : c.ways) sum += w;
  return sum;
}

uint32_t abs_difference(uint64_t a, uint64_t b) { return static_cast<uint32_t>(a > b ? a - b : b - a); }

// A configuration lacks a partition the weights need.
bool lacks_needed(const L3Weights& w, const doc::L3Config& c) {
  if (w.w[doc::kSlm] != 0 && c.ways[doc::kSlm] == 0) return true;
  if (w.w[doc::kUrb] != 0 && c.ways[doc::kUrb] == 0) return true;
  if (w.w[doc::kDc] != 0 && !l3_has_dc(c)) return true;
  return false;
}

// One MI_LOAD_REGISTER_IMM of one register.
[[nodiscard]] bool load_register(intel_mem::IntelMemCommandWriter& w, uint32_t offset, uint32_t value) {
  return w.emit(mi::kLoadRegisterImm | 1) && w.emit(offset) && w.emit(value);
}

}  // namespace

L3Weights default_l3_weights(const Gen7Variant& variant, const L3Needs& needs) {
  L3Weights w;
  w.w[doc::kUrb] = needs.urb ? 10 : 0;
  w.w[doc::kRo] = variant.byt() ? 5 : 10;
  w.w[doc::kDc] = needs.data_cluster ? 1 : 0;
  w.w[doc::kSlm] = needs.shared_local_memory ? 10 : 0;
  return w;
}

bool l3_has_dc(const doc::L3Config& config) { return config.ways[doc::kDc] != 0 || config.ways[doc::kAll] != 0; }

MemStatus choose_l3_config(const Gen7Variant& variant, const L3Weights& weights, uint32_t* index) {
  uint64_t weight_sum = 0;
  for (uint16_t w : weights.w) weight_sum += w;
  if (weight_sum == 0) [[unlikely]] return MemStatus::BadArgument;

  // The distance of configuration k is D_k / (W x C_k) with D_k = sum |w_i x C_k - c_i x W| (W the weight sum, C_k the way sum):
  // the same value as the document's sum over normalized vectors, kept as a fraction. W is common, so D_a / C_a < D_b / C_b is
  // compared as D_a x C_b < D_b x C_a.
  const ArrayView<const doc::L3Config> configs = l3_configs(variant);
  bool found = false;
  uint64_t best_distance = 0, best_ways = 1;
  uint32_t best = 0;
  for (uint32_t k = 0; k < configs.size(); ++k) {
    const doc::L3Config& c = configs[k];
    if (lacks_needed(weights, c)) continue;
    const uint64_t ways = total_ways(c);
    if (ways == 0) [[unlikely]] continue;
    uint64_t distance = 0;
    for (uint32_t i = 0; i < doc::kL3PartitionCount; ++i)
      distance += abs_difference(uint64_t{weights.w[i]} * ways, uint64_t{c.ways[i]} * weight_sum);
    if (!found || distance * best_ways < best_distance * ways) {
      found = true;
      best_distance = distance;
      best_ways = ways;
      best = k;
    }
  }
  if (!found) return MemStatus::Unsupported;
  *index = best;
  return MemStatus::Ok;
}

uint32_t l3_partition_kib(const Gen7Variant& variant, uint32_t ways) { return ways * 2u * resources(variant).l3_banks; }

uint32_t l3_urb_kib(const Gen7Variant& variant, const doc::L3Config& config) {
  return l3_partition_kib(variant, config.ways[doc::kUrb]);
}

uint32_t l3_sqcreg1_credits(const Gen7Variant& variant) {
  const Gen7Facts f = facts(variant);
  if (variant.hsw())
    return sq75::kL3sqHighPriorityCreditInitialization.place(f.l3_high_priority_credits) |
           sq75::kL3sqGeneralPriorityCreditInitialization.place(f.l3_general_priority_credits);
  return sq7::kL3sqHighPriorityCreditInitialization.place(f.l3_high_priority_credits) |
         sq7::kL3sqGeneralPriorityCreditInitialization.place(f.l3_general_priority_credits);
}

MemStatus l3_registers(const Gen7Variant& variant, const doc::L3Config& config, L3Registers* out) {
  const uint8_t* n = config.ways;
  const bool has_dc = l3_has_dc(config);
  // IS, C and T live in their own partitions or in RO (all read-only data) or ALL (everything).
  const bool shared_ro = n[doc::kRo] != 0 || n[doc::kAll] != 0;
  const bool has_is = n[doc::kIs] != 0 || shared_ro, has_c = n[doc::kC] != 0 || shared_ro, has_t = n[doc::kT] != 0 || shared_ro;
  const bool slm = n[doc::kSlm] != 0;

  L3Registers r;
  r.sqcreg1 = l3_sqcreg1_credits(variant) | (has_dc ? 0u : sq7::kConvertDcUc.mask()) | (has_is ? 0u : sq7::kConvertIsUc.mask()) |
              (has_c ? 0u : sq7::kConvertCUc.mask()) | (has_t ? 0u : sq7::kConvertTUc.mask());

  // URB allocation: the URB ways, less the 32 Bay Trail keeps for itself.
  uint32_t urb = n[doc::kUrb];
  if (variant.byt()) {
    if (urb < 32) [[unlikely]] return MemStatus::Invalid;
    urb -= 32;
  }
  if (!c2_7::kUrbAllocation.fits(urb) || !c2_7::kRoAllocation.fits(n[doc::kRo]) || !c2_7::kDcAllocation.fits(n[doc::kDc]) ||
      !c3::kIsAllocation.fits(n[doc::kIs]) || !c3::kCAllocation.fits(n[doc::kC]) || !c3::kTAllocation.fits(n[doc::kT])) [[unlikely]]
    return MemStatus::Invalid;
  r.cntlreg2 = c2_7::kSlmEnable.place(slm ? 1 : 0) | c2_7::kUrbAllocation.place(urb) |
               c2_7::kUrbLowBandwidth.place(slm && !variant.byt() ? 1 : 0) | c2_7::kRoAllocation.place(n[doc::kRo]) |
               c2_7::kDcAllocation.place(n[doc::kDc]);
  if (variant.hsw()) {
    // Haswell has no ALL field (bits 13:8 unused).
    if (n[doc::kAll] != 0) [[unlikely]] return MemStatus::Invalid;
  } else {
    if (!c2_7::kAllAllocation.fits(n[doc::kAll])) [[unlikely]] return MemStatus::Invalid;
    r.cntlreg2 |= c2_7::kAllAllocation.place(n[doc::kAll]);
  }
  r.cntlreg3 = c3::kIsAllocation.place(n[doc::kIs]) | c3::kCAllocation.place(n[doc::kC]) | c3::kTAllocation.place(n[doc::kT]);

  if (variant.hsw()) {
    r.haswell = true;
    const uint32_t atomics_off = has_dc ? 0u : 1u;
    r.scratch1 = layout::gen75::scratch1::kL3AtomicDisable.place(atomics_off);
    r.row_chicken3 = layout::gen75::chicken3::kL3AtomicDisableMask.mask() | layout::gen75::chicken3::kL3AtomicDisable.place(atomics_off);
  }
  *out = r;
  return MemStatus::Ok;
}

MemStatus emit_l3_config(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control, const Gen7Variant& variant,
                         const doc::L3Config& config) {
  L3Registers r;
  const MemStatus status = l3_registers(variant, config, &r);
  if (status != MemStatus::Ok) [[unlikely]] return status;

  uint32_t staging[kL3SequenceMaxDwords];
  intel_mem::IntelMemCommandWriter local(ArrayView<uint32_t>(staging, kL3SequenceMaxDwords));
  IntelGen7PipeControl counter = pipe_control;
  // Step 1: the L3 must be idle while its partitioning changes.
  const PipeControlRequest flush{pc::kDcFlush | pc::kCsStall};
  const PipeControlRequest invalidate{pc::kTextureCacheInvalidate | pc::kConstantCacheInvalidate | pc::kInstructionCacheInvalidate |
                                      pc::kStateCacheInvalidate | pc::kCsStall};
  const PipeControlRequest* const requests[] = {&flush, &invalidate, &flush};
  for (const PipeControlRequest* request : requests) {
    const MemStatus s = counter.emit(local, *request);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  bool ok = load_register(local, reg::kGen7L3sqcreg1, r.sqcreg1) && load_register(local, reg::kGen7L3cntlreg2, r.cntlreg2) &&
            load_register(local, reg::kGen7L3cntlreg3, r.cntlreg3);
  if (r.haswell) ok = ok && load_register(local, reg::kHswScratch1, r.scratch1) && load_register(local, reg::kHswRowChicken3, r.row_chicken3);
  if (!ok) [[unlikely]] return MemStatus::NoSpace;
  if (!writer.room(local.count())) [[unlikely]] return MemStatus::NoSpace;
  if (!writer.emit(ArrayView<const uint32_t>(local.written()))) [[unlikely]] return MemStatus::NoSpace;
  pipe_control = counter;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
