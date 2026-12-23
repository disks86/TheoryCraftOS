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

// NvTuringInterrupt against a model of the interrupt trees of docs/Hardware/Nvidia/TuringAndLater.md 5.1, 5.2 and 14.1: the vector tree
// (eight write-one-to-clear leaves, enable set/clear registers, a top register computed from the pending and enabled bits, the tree's
// arm/disarm), the handler outline in its exact order, unknown vectors disabled, a dead GPU; the Turing PMC tree; and the discovered
// vectors of 5.5, 7.3 and 14.1 with their register fields.
#include <vector>
#include "FakeNvTuringCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringInterrupt.hpp"

using namespace hardware::nv_turing;

namespace {

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

// The vector tree as 14.1 describes it.
struct TreeModel {
  drivertest::RegisterModel bar0{"bar0", 0x1000000};
  uint32_t enabled[8] = {};
  bool armed = true;
  std::vector<uint32_t> armed_log;   // 1 re-arm, 0 disarm, in order

  TreeModel() {
    for (uint32_t l = 0; l < 8; ++l) {
      bar0.define(0xb81000 + 4 * l).write_one_to_clear(0xffffffffu);
      bar0.define(0xb81200 + 4 * l).on_write([this, l](uint64_t v) { enabled[l] |= uint32_t(v); });
      bar0.define(0xb81400 + 4 * l).on_write([this, l](uint64_t v) { enabled[l] &= ~uint32_t(v); });
    }
    bar0.define(0xb81600).read_only().on_read([this](uint64_t) {
      uint64_t top = 0;
      for (uint32_t n = 0; n < 4; ++n) {
        if ((bar0.peek(0xb81000 + 8 * n) & enabled[2 * n]) | (bar0.peek(0xb81004 + 8 * n) & enabled[2 * n + 1])) top |= 1u << n;
      }
      return top;
    });
    bar0.define(0xb81608).on_write([this](uint64_t v) {
      if (v == 0xf) armed = true;
      armed_log.push_back(1);
    });
    bar0.define(0xb81610).on_write([this](uint64_t v) {
      if (v == 0xf) armed = false;
      armed_log.push_back(0);
    });
  }
  void raise(uint32_t vector) { bar0.poke_bits(0xb81000 + 4 * (vector / 32), 1u << (vector % 32)); }
};

struct Handler final : INvTuringVectorHandler {
  TreeModel* model = nullptr;
  std::vector<uint32_t> known;
  std::vector<uint32_t> seen;
  std::vector<bool> pending_when_called;
  bool handle(uint32_t vector) override {
    seen.push_back(vector);
    pending_when_called.push_back((model->bar0.peek(0xb81000 + 4 * (vector / 32)) >> (vector % 32)) & 1);
    for (uint32_t k : known) {
      if (k == vector) return true;
    }
    return false;
  }
};

void vector_tree() {
  TreeModel m;
  // Enabling and disabling single vectors writes their bit to the leaf's set / clear register.
  for (uint32_t v : {0u, 31u, 32u, 149u, 154u, 158u, 255u}) CHECK(nv_turing_vector_enable(m.bar0, v, true));
  CHECK(!nv_turing_vector_enable(m.bar0, 256, true));
  CHECK(m.bar0.writes_to(0xb81200) == (std::vector<uint64_t>{1u, 0x80000000u}));
  CHECK(m.bar0.writes_to(0xb81204) == (std::vector<uint64_t>{1u}));
  CHECK(m.bar0.writes_to(0xb81210) == (std::vector<uint64_t>{1u << 21, 1u << 26, 1u << 30}));
  CHECK(m.bar0.writes_to(0xb8121c) == (std::vector<uint64_t>{0x80000000u}));
  CHECK(nv_turing_vector_enable(m.bar0, 31, false) && m.bar0.writes_to(0xb81400).back() == 0x80000000u);
  CHECK(!nv_turing_vector_clear(m.bar0, 300) && !nv_turing_vector_pending(m.bar0, 256));

  // Pending vectors in leaves 0, 1, 4 and 7, one of them (149) unknown to the handler.
  m.raise(0);
  m.raise(32);
  m.raise(154);
  m.raise(149);
  m.raise(255);
  CHECK(nv_turing_vector_pending(m.bar0, 154) && !nv_turing_vector_pending(m.bar0, 153));
  Handler h;
  h.model = &m;
  h.known = {0, 32, 154, 255};
  const auto before = m.bar0.writes().size();
  NvTuringVectorReport report;
  CHECK(nv_turing_service_vectors(m.bar0, h, &report));
  CHECK((h.seen == std::vector<uint32_t>{0, 32, 149, 154, 255}));                 // leaf order, lowest bit first
  for (bool p : h.pending_when_called) CHECK(p);                                   // the leaf bit is cleared after the handler
  CHECK(report.handled == 4 && report.unknown == 1 && report.first_unknown == 149);
  for (uint32_t l = 0; l < 8; ++l) CHECK(m.bar0.peek(0xb81000 + 4 * l) == 0);
  CHECK((m.enabled[4] & (1u << 21)) == 0 && (m.enabled[4] & (1u << 26)) != 0);   // the unknown vector is disabled
  CHECK(m.armed && (m.armed_log == std::vector<uint32_t>{0, 1}));                 // disarmed first, re-armed last
  // The exact write sequence after the enables: disarm, leaf 0 bit 0, leaf 1 bit 0, leaf 4: disable 149 then clear it, clear 154,
  // leaf 7 bit 31, re-arm.
  CHECK(m.bar0.wrote_exactly({{0xb81610, 0xf},
                              {0xb81000, 1u},
                              {0xb81004, 1u},
                              {0xb81410, 1u << 21},
                              {0xb81010, 1u << 21},
                              {0xb81010, 1u << 26},
                              {0xb8101c, 0x80000000u},
                              {0xb81608, 0xf}},
                             before));
  // Nothing pending: disarm and re-arm only, false.
  NvTuringVectorReport idle;
  CHECK(!nv_turing_service_vectors(m.bar0, h, &idle));
  CHECK(!idle.any() && !idle.device_gone);
  CHECK(nv_turing_vector_clear(m.bar0, 3));

  // A dead GPU: the top register reads all-ones; no leaf is touched, the tree is not re-armed.
  drivertest::RegisterModel dead("bar0", 0x1000000);
  dead.set_dead(true);
  Handler h2;
  NvTuringVectorReport gone;
  CHECK(!nv_turing_service_vectors(dead, h2, &gone));
  CHECK(gone.device_gone && h2.seen.empty());
  CHECK(!nv_turing_vector_pending(dead, 5));
  CHECK(nv_turing_service_vectors(dead, h2, nullptr) == false);
}

struct PmcHandler final : INvTuringPmcHandler {
  uint32_t known = 0;
  std::vector<uint32_t> seen;
  bool handle(NvTuringPmcTree, uint32_t bit) override {
    seen.push_back(bit);
    return (known & bit) != 0;
  }
};

void pmc_tree() {
  const NvTuringChip& tu = chip(0x166);
  drivertest::RegisterModel bar0("bar0", 0x1000000);
  bar0.define(0x000100).reset_value(kNvTuringPmcFifo | kNvTuringPmcDisplay | kNvTuringPmcTimer);
  bar0.define(0x000104).reset_value(0);
  CHECK(nv_turing_pmc_intr_enable(tu, bar0, NvTuringPmcTree::Stall, kNvTuringPmcFifo | kNvTuringPmcMmuFault, true));
  CHECK(nv_turing_pmc_intr_enable(tu, bar0, NvTuringPmcTree::NonStall, 0x10, false));
  CHECK(bar0.wrote_exactly({{0x000160, 0x300}, {0x000184, 0x10}}));
  CHECK(nv_turing_pmc_intr_pending(tu, bar0, NvTuringPmcTree::Stall).value() == 0x04100100u);
  PmcHandler h;
  h.known = kNvTuringPmcFifo | kNvTuringPmcDisplay;
  NvTuringPmcReport r;
  CHECK(nv_turing_service_pmc(tu, bar0, NvTuringPmcTree::Stall, h, &r));
  CHECK((h.seen == std::vector<uint32_t>{0x100, 0x100000, 0x4000000}));
  CHECK(r.handled == 0x04000100u && r.disabled == 0x100000u && r.pending == 0x04100100u);
  CHECK(bar0.writes_to(0x000180).back() == 0x100000u);   // the unknown timer bit is disabled
  CHECK(!nv_turing_service_pmc(tu, bar0, NvTuringPmcTree::NonStall, h, &r) && r.pending == 0);
  // The PMC tree is Turing's only (14.1): GA102 and later use the vector tree for everything.
  const NvTuringChip& ga = chip(0x172);
  CHECK(!nv_turing_pmc_intr_enable(ga, bar0, NvTuringPmcTree::Stall, 1, true));
  CHECK(!nv_turing_pmc_intr_pending(ga, bar0, NvTuringPmcTree::Stall).has_value());
  CHECK(!nv_turing_service_pmc(ga, bar0, NvTuringPmcTree::Stall, h, &r));
  drivertest::RegisterModel dead("bar0", 0x1000000);
  dead.set_dead(true);
  CHECK(!nv_turing_service_pmc(tu, dead, NvTuringPmcTree::Stall, h, &r) && r.device_gone);
  CHECK(!nv_turing_pmc_intr_pending(tu, dead, NvTuringPmcTree::Stall).has_value());
}

void discovered() {
  drivertest::RegisterModel bar0("bar0", 0x1000000);
  bar0.define(0x400154).reset_value(0xabc0000u | 0x0a0);   // bits 11:0 only
  bar0.define(0x400160).reset_value(0x0a1);
  bar0.define(0x100ee0).reset_value(0x12340090u);          // bits 15:0
  bar0.define(0x100ee4).reset_value(0x00910000u);          // bits 31:16
  bar0.define(0x100ee8).reset_value(0x0092abcdu);
  const NvTuringVectors tu = nv_turing_discover_vectors(chip(0x164), bar0);
  CHECK(tu.gr_stall.valid && tu.gr_stall.vector == 0xa0 && tu.gr_nonstall.valid && tu.gr_nonstall.vector == 0xa1);
  CHECK(tu.fault.valid && tu.fault.vector == 0x90);
  CHECK(tu.fault_buffer[0].valid && tu.fault_buffer[0].vector == 0x91 && tu.fault_buffer[1].vector == 0x92);
  CHECK(!tu.display.valid && !tu.gpio_i2c.valid && !tu.pri_ring.valid);   // PMC bits on Turing
  const NvTuringVectors ga = nv_turing_discover_vectors(chip(0x174), bar0);
  CHECK(ga.display.valid && ga.display.vector == 154 && ga.gpio_i2c.vector == 149 && ga.pri_ring.vector == 158);
  CHECK(ga.gr_stall.vector == 0xa0);
  // A vector beyond the 256 of the tree, and a GPU that does not answer.
  bar0.poke(0x400154, 0x100);
  bar0.poke(0x100ee4, 0x01000000u);
  const NvTuringVectors big = nv_turing_discover_vectors(chip(0x164), bar0);
  CHECK(!big.gr_stall.valid && !big.fault_buffer[0].valid && big.gr_nonstall.valid);
  drivertest::RegisterModel dead("bar0", 0x1000000);
  dead.set_dead(true);
  const NvTuringVectors none = nv_turing_discover_vectors(chip(0x164), dead);
  CHECK(!none.gr_stall.valid && !none.gr_nonstall.valid && !none.fault.valid && !none.fault_buffer[1].valid);
  // GSP-RM chips: the registers are the firmware's; nothing is read.
  drivertest::RegisterModel quiet("bar0", 0x1000000);
  const NvTuringVectors gsp = nv_turing_discover_vectors(chip(0x194), quiet);
  CHECK(!gsp.gr_stall.valid && !gsp.display.valid && quiet.accesses().empty());
}

}  // namespace

int main() {
  vector_tree();
  pmc_tree();
  discovered();
  return nvturingtest::report("NvTuringInterruptTest");
}
