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

// GPU reset of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md 15.1) on the register model and a model of the graphics device's PCI
// configuration byte 0xC0: the rings stopped and interrupts masked first, the 965 display saved before and restored after the reset
// (and never touched on G4X and Ironlake), the three handshakes through the library, up to three attempts, the G4X VCP gate cleared and
// read back, the error clearing with a stuck error masked in EMR and its identity acknowledged, a display that cannot be saved, and a
// dead device.
#include <stdio.h>
#include <vector>
#include "FakeIntelGen4Rig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Registers.hpp"

using namespace hardware::intel_gen4;
using drivertest::IntelGen4Rig;
using drivertest::RegisterModel;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kG965 = 0x29A2, kGm965 = 0x2A02, kG45 = 0x2E22, kIlkM = 0x0046;

struct Display final : IIntelGen4DisplayReset {
  RegisterModel* cfg = nullptr;
  bool save_ok = true, restore_ok = true;
  int saves = 0, restores = 0;
  size_t config_writes_at_save = 0, config_writes_at_restore = 0;
  bool save() override {
    ++saves;
    config_writes_at_save = cfg->writes().size();
    return save_ok;
  }
  bool restore() override {
    ++restores;
    config_writes_at_restore = cfg->writes().size();
    return restore_ok;
  }
};

struct Bench {
  explicit Bench(uint16_t id)
      : rig(id),
        cfg("cfg", 256),
        reset(rig.uncore, config()),
        irq(rig.mmio, rig.row.group, rig.row.mobile),
        render(rig.mmio, rig.row.group, Engine::Render),
        video(rig.mmio, rig.row.group, Engine::Video),
        gen4(rig.mmio, rig.row.group, reset, irq) {
    rig.regs.define(0x20B0).write_one_to_clear();
    engines[0] = &render;
    engines[1] = &video;
  }
  hardware::intel_mem::ResetConfig config() {
    hardware::intel_mem::ResetConfig c;
    c.engines.render = 1;
    c.device_config = &cfg;
    return c;
  }
  // 965: bit 1 follows bit 0 (the reset asserts and deasserts). `assert_after` writes of 1 before it asserts (0: always).
  void model_965(int never = 0) {
    cfg.define(0xC0).on_write([this, never](uint64_t v) {
      ++writes;
      const bool asserts = never == 0 || writes > never * 2;
      cfg.poke(0xC0, (v & 1) ? (asserts ? 0x3 : 0x1) : 0);
      if ((v & 1) == 0 && error_after_reset != 0) rig.regs.poke(0x20B0, error_after_reset);   // left by the reset
    });
  }
  // G4X: bit 0 drops as soon as the domain reset is done.
  void model_g4x() {
    cfg.define(0xC0).on_write([this](uint64_t v) { cfg.poke(0xC0, v & ~uint64_t{1}); });
  }
  ArrayView<IntelGen4Engine* const> engine_view() { return ArrayView<IntelGen4Engine* const>(engines, 2); }

  IntelGen4Rig rig;
  RegisterModel cfg;
  hardware::intel_mem::IntelMemReset reset;
  IntelGen4Interrupts irq;
  IntelGen4Engine render, video;
  IntelGen4Reset gen4;
  IntelGen4Engine* engines[2] = {};
  int writes = 0;
  uint32_t error_after_reset = 0;
};

void test_965() {
  Bench b(kG965);
  b.model_965();
  Display d;
  d.cfg = &b.cfg;
  b.rig.regs.poke(0x2024, 0x55);   // PGTBL_ER
  b.rig.regs.poke(0x2064, 0x66);   // IPEIR_I965
  b.error_after_reset = 0x10;      // EIR: a page-table error, cleared by the write-back
  ResetResult r;
  CHECK(b.gen4.reset(b.engine_view(), &d, &r) == MemStatus::Ok);
  CHECK(r.attempts == 1 && r.stuck_errors == 0 && r.display_saved && r.display_restored);
  CHECK(d.saves == 1 && d.restores == 1);
  CHECK(d.config_writes_at_save == 0 && d.config_writes_at_restore == 2);
  CHECK(b.cfg.wrote_exactly({{0xC0, 1}, {0xC0, 0}}));
  // The ring was stopped (STOP_RING) and interrupts masked before the reset; the errors cleared after.
  CHECK(b.rig.regs.wrote_in_order({{0x209C, 0x01000100}, {0x20A8, 0xFFFFFFFFu}, {0x2024, 0}, {0x2064, 0}, {0x20B0, 0x10}}));
  CHECK(b.rig.regs.peek(0x2024) == 0 && b.rig.regs.peek(0x2064) == 0 && b.rig.regs.peek(0x20B0) == 0);
  CHECK(b.rig.time.total_delay_us() >= 100);   // the two 50 us settles
}

void test_965_retries() {
  // Two attempts that never assert, then one that does.
  Bench b(kGm965);
  b.model_965(2);
  ResetResult r;
  CHECK(b.gen4.reset(b.engine_view(), nullptr, &r) == MemStatus::Ok);
  CHECK(r.attempts == 3);
  // Never: three attempts, Timeout, the display given back.
  Bench c(kG965);
  c.model_965(100);
  Display d;
  d.cfg = &c.cfg;
  CHECK(c.gen4.reset(c.engine_view(), &d, &r) == MemStatus::Timeout);
  CHECK(r.attempts == 3 && r.reset_status == MemStatus::Timeout && d.restores == 1 && r.display_restored);
  CHECK(c.cfg.writes_to(0xC0).size() == 6);
  // A display that cannot be saved: nothing is reset.
  Bench e(kG965);
  e.model_965();
  Display bad;
  bad.cfg = &e.cfg;
  bad.save_ok = false;
  CHECK(e.gen4.reset(e.engine_view(), &bad, &r) == MemStatus::Invalid);
  CHECK(e.cfg.writes().empty() && bad.restores == 0);
  // One that cannot be restored: the reset is done, the failure reported.
  Bench f(kG965);
  f.model_965();
  Display lost;
  lost.cfg = &f.cfg;
  lost.restore_ok = false;
  CHECK(f.gen4.reset(f.engine_view(), &lost, &r) == MemStatus::Invalid);
  CHECK(r.attempts == 1 && !r.display_restored);
}

void test_g4x() {
  Bench b(kG45);
  b.model_g4x();
  b.rig.regs.poke(0x620C, 0x10);   // the VCP gate left set
  Display d;
  d.cfg = &b.cfg;
  // A stuck memory-refresh error.
  b.rig.regs.define(0x20B0).on_write([&](uint64_t) { b.rig.regs.poke_bits(0x20B0, 1u << 1); });
  b.cfg.define(0xC0).on_write([&](uint64_t v) {
    b.cfg.poke(0xC0, v & ~uint64_t{1});
    if (v == 0) b.rig.regs.poke(0x20B0, 1u << 1);
  });
  ResetResult r;
  CHECK(b.gen4.reset(b.engine_view(), &d, &r) == MemStatus::Ok);
  CHECK(d.saves == 0 && d.restores == 0);   // G4X keeps its display
  CHECK(b.cfg.wrote_exactly({{0xC0, 0x0D}, {0xC0, 0x05}, {0xC0, 0}}));
  CHECK((b.rig.regs.peek(0x620C) & 0x10) == 0);
  CHECK(b.rig.regs.writes_to(0x620C).back() == 0);
  CHECK(r.stuck_errors == (1u << 1));
  CHECK(b.irq.emr() == (0xFFFFFFFFu | (1u << 1)));
  CHECK(b.rig.regs.wrote_in_order({{0x20B0, 1u << 1}, {0x20B4, 0xFFFFFFFFu}, {0x20A4, 1u << 15}}));
  // Both rings were stopped.
  CHECK(!b.rig.regs.writes_to(0x409C).empty());
}

void test_ironlake() {
  Bench b(kIlkM);
  b.rig.regs.define(0x12CA4).on_write([&](uint64_t v) { b.rig.regs.poke(0x12CA4, v & ~uint64_t{1}); });
  ResetResult r;
  CHECK(b.gen4.reset(b.engine_view(), nullptr, &r) == MemStatus::Ok);
  const auto gdsr = b.rig.regs.writes_to(0x12CA4);
  CHECK(gdsr.size() == 3 && gdsr[0] == 0x3 && gdsr[1] == 0x7 && gdsr[2] == 0);
  CHECK(b.cfg.writes().empty());
  // Never done: three attempts of 5 ms.
  Bench c(kIlkM);
  c.rig.regs.define(0x12CA4).on_write([&](uint64_t v) { c.rig.regs.poke(0x12CA4, v); });
  CHECK(c.gen4.reset(c.engine_view(), nullptr, &r) == MemStatus::Timeout);
  CHECK(r.attempts == 3 && c.rig.time.total_delay_us() >= 15'000);
}

void test_dead() {
  Bench b(kG45);
  b.model_g4x();
  b.rig.regs.set_dead(true);
  ResetResult r;
  CHECK(b.gen4.reset(b.engine_view(), nullptr, &r) == MemStatus::Dead);
  CHECK(b.cfg.writes().empty());
  uint32_t stuck = 0;
  CHECK(b.gen4.clear_errors(&stuck) == MemStatus::Dead);
}

}  // namespace

int main() {
  test_965();
  test_965_retries();
  test_g4x();
  test_ironlake();
  test_dead();
  if (g_failed) {
    printf("IntelGen4ResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4ResetTest: all passed\n");
  return 0;
}
