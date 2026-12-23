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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringInterrupt.hpp"

namespace hardware::nv_turing {

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;

constexpr uint32_t leaf_of(uint32_t vector) { return vector >> 5; }
constexpr uint32_t bit_of(uint32_t vector) { return 1u << (vector & 31); }

NvTuringVector vector_from(uint32_t raw, uint32_t value) {
  NvTuringVector v;
  // An all-ones read is a GPU that does not answer; a value past the tree's 256 vectors names nothing the host can enable.
  if (raw != kAllOnes && value < kNvTuringIntrVectors) {
    v.valid = true;
    v.vector = static_cast<uint16_t>(value);
  }
  return v;
}

NvTuringVector fixed(uint32_t vector) {
  NvTuringVector v;
  v.valid = true;
  v.vector = static_cast<uint16_t>(vector);
  return v;
}

}  // namespace

bool nv_turing_vector_enable(driver::IRegisterSpace& bar0, uint32_t vector, bool enable) {
  if (vector >= kNvTuringIntrVectors) [[unlikely]] return false;
  bar0.write32((enable ? kNvTuringIntrLeafEnSet : kNvTuringIntrLeafEnClr) + 4 * leaf_of(vector), bit_of(vector));
  return true;
}

bool nv_turing_vector_clear(driver::IRegisterSpace& bar0, uint32_t vector) {
  if (vector >= kNvTuringIntrVectors) [[unlikely]] return false;
  bar0.write32(kNvTuringIntrLeaf + 4 * leaf_of(vector), bit_of(vector));
  return true;
}

bool nv_turing_vector_pending(driver::IRegisterSpace& bar0, uint32_t vector) {
  if (vector >= kNvTuringIntrVectors) [[unlikely]] return false;
  const uint32_t leaf = bar0.read32(kNvTuringIntrLeaf + 4 * leaf_of(vector));
  return leaf != kAllOnes && (leaf & bit_of(vector)) != 0;
}

void nv_turing_vector_tree_arm(driver::IRegisterSpace& bar0, bool arm) {
  bar0.write32(arm ? kNvTuringIntrTopEnSet : kNvTuringIntrTopEnClr, kNvTuringIntrTopAll);
}

bool nv_turing_service_vectors(driver::IRegisterSpace& bar0, INvTuringVectorHandler& handler, NvTuringVectorReport* report) {
  NvTuringVectorReport r;
  // 1. Disarm, so that a source raised while the leaves are walked asserts the line again after the re-arm instead of being lost.
  nv_turing_vector_tree_arm(bar0, false);
  // 2. Walk the top register and its leaves.
  const uint32_t top = bar0.read32(kNvTuringIntrTop);
  if (top == kAllOnes) [[unlikely]] {
    r.device_gone = true;
    if (report) *report = r;
    return false;
  }
  bool any = false;
  uint32_t groups = top & kNvTuringIntrTopAll;
  while (groups != 0) {
    const uint32_t n = static_cast<uint32_t>(__builtin_ctz(groups));
    groups &= groups - 1;
    for (uint32_t leaf = 2 * n; leaf < 2 * n + 2; ++leaf) {
      uint32_t pending = bar0.read32(kNvTuringIntrLeaf + 4 * leaf);
      if (pending == kAllOnes) [[unlikely]] {
        r.device_gone = true;
        break;
      }
      while (pending != 0) {
        const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(pending));
        pending &= pending - 1;
        const uint32_t vector = leaf * 32 + bit;
        any = true;
        // 3. The handler clears the source, then the leaf bit is cleared.
        if (handler.handle(vector)) {
          ++r.handled;
        } else {
          if (r.unknown == 0) r.first_unknown = vector;
          ++r.unknown;
          bar0.write32(kNvTuringIntrLeafEnClr + 4 * leaf, 1u << bit);
        }
        bar0.write32(kNvTuringIntrLeaf + 4 * leaf, 1u << bit);
      }
    }
  }
  // 4. Re-arm.
  if (!r.device_gone) nv_turing_vector_tree_arm(bar0, true);
  if (report) *report = r;
  return any;
}

// ---- PMC ----

bool nv_turing_pmc_intr_enable(const NvTuringChip& chip, driver::IRegisterSpace& bar0, NvTuringPmcTree tree, uint32_t mask, bool enable) {
  if (!chip.turing() || !chip.non_gsp_path) [[unlikely]] return false;
  const uint32_t leaf = static_cast<uint32_t>(tree);
  bar0.write32((enable ? kNvTuringPmcIntrEnSet : kNvTuringPmcIntrEnClr) + 4 * leaf, mask);
  return true;
}

Optional<uint32_t> nv_turing_pmc_intr_pending(const NvTuringChip& chip, driver::IRegisterSpace& bar0, NvTuringPmcTree tree) {
  if (!chip.turing()) [[unlikely]] return {};
  const uint32_t value = bar0.read32(tree == NvTuringPmcTree::Stall ? kNvTuringPmcIntrStall : kNvTuringPmcIntrNonStall);
  if (value == kAllOnes) [[unlikely]] return {};
  return value;
}

bool nv_turing_service_pmc(const NvTuringChip& chip, driver::IRegisterSpace& bar0, NvTuringPmcTree tree, INvTuringPmcHandler& handler,
                           NvTuringPmcReport* report) {
  NvTuringPmcReport r;
  if (!chip.turing()) [[unlikely]] {
    if (report) *report = r;
    return false;
  }
  const uint32_t value = bar0.read32(tree == NvTuringPmcTree::Stall ? kNvTuringPmcIntrStall : kNvTuringPmcIntrNonStall);
  if (value == kAllOnes) [[unlikely]] {
    r.device_gone = true;
    if (report) *report = r;
    return false;
  }
  r.pending = value;
  uint32_t pending = value;
  while (pending != 0) {
    const uint32_t bit = 1u << __builtin_ctz(pending);
    pending &= pending - 1;
    if (handler.handle(tree, bit)) {
      r.handled |= bit;
    } else {
      r.disabled |= bit;
    }
  }
  if (r.disabled != 0) bar0.write32(kNvTuringPmcIntrEnClr + 4 * static_cast<uint32_t>(tree), r.disabled);
  if (report) *report = r;
  return value != 0;
}

// ---- discovered vectors ----

NvTuringVectors nv_turing_discover_vectors(const NvTuringChip& chip, driver::IRegisterSpace& bar0) {
  NvTuringVectors v;
  if (!chip.non_gsp_path) return v;
  if (chip.graphics) {
    const uint32_t stall = bar0.read32(kNvTuringGrIntrCtrl);
    const uint32_t nonstall = bar0.read32(kNvTuringGrIntrNotifyCtrl);
    v.gr_stall = vector_from(stall, stall & 0xfff);
    v.gr_nonstall = vector_from(nonstall, nonstall & 0xfff);
  }
  const uint32_t fault = bar0.read32(kNvTuringFaultIntrVector);
  v.fault = vector_from(fault, fault & 0xffff);
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t buffer = bar0.read32(kNvTuringFaultBufIntrVector + 4 * i);
    v.fault_buffer[i] = vector_from(buffer, buffer >> 16);
  }
  if (chip.ampere_or_later()) {
    v.display = fixed(kNvTuringVectorDisplay);
    v.gpio_i2c = fixed(kNvTuringVectorGpioI2c);
    v.pri_ring = fixed(kNvTuringVectorPriRing);
  }
  return v;
}

}  // namespace hardware::nv_turing
