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

// docs/Hardware/Intel/Gen8Broadwell.md 10.2 and 10.3 for the Gen8 unit: the execlist enable of every engine on the GT model (the
// documented write values and order, the ESR check, the engine IMR of 14.3 step 5, a dead engine, a well that never wakes), the
// 63-tag context ID pool (lowest free, (tag + 1) << 5, exhaustion, double release, eight threads at once), the descriptors of both
// platforms bit by bit with their argument checks, and the force-restore rules.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeIntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Contexts.hpp"

using namespace hardware::intel_gen8;
using namespace hardware::intel_mem;
using drivertest::IntelGen8Rig;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_enable() {
  for (uint16_t id : {uint16_t{0x1626}, uint16_t{0x22b0}}) {
    IntelGen8Rig rig(id);
    for (uint32_t e = 0; e < kGen8EngineCount; ++e) {
      const Gen8Engine engine = static_cast<Gen8Engine>(e);
      if (!gen8_has_engine(rig.info, engine)) continue;
      const Gen8EngineInfo& info = gen8_engine_info(engine);
      const uint32_t b = info.base;
      std::vector<uint32_t> page(1024, 0);
      const uint64_t ggtt = 0x10000 + e * 0x1000;
      IntelMemExeclistEngine execlists(rig.uncore, gen8_execlist_config(engine, ArrayView<uint32_t>(page.data(), page.size()), ggtt));
      Gen8EngineEnable result;
      CHECK(gen8_enable_execlists(execlists, rig.uncore, engine, &result) == MemStatus::Ok);
      CHECK(!result.needs_reset && result.esr == 0);
      CHECK(rig.gt.regs.wrote_in_order({
          {b + 0x98, 0xffffffffu},                        // 1 HWSTAM
          {b + 0x29c, 0x80008000u},                       // 2 GFX_MODE: masked set of run-list enable
          {b + 0x9c, 0x01000000u},                        // 3 MI_MODE: masked clear of STOP_RING
          {b + 0x80, static_cast<uint32_t>(ggtt)},        // 4 HWS_PGA
          {b + 0xb4, 0xffffffffu},                        // 6 EMR
          {b + 0xb0, 0xffffffffu},                        //   EIR cleared
          {b + 0xb4, 0xfffffffeu},                        //   only the instruction error unmasked
          {b + 0xa8, gen8_engine_imr(info, false)},       // 7 IMR
      }));
      CHECK(rig.gt.regs.read_count(b + 0x80) >= 1);    // the posting read of step 4
      CHECK(rig.gt.regs.read_count(b + 0xb8) >= 1);    // ESR read
      CHECK(rig.gt.regs.read_count(b + 0xa8) >= 1);    // the IMR posting read
      CHECK(!rig.gt.regs.writes_to(b + 0x3a0).empty());   // the CSB pointers reset (10.4)
      CHECK(execlists.csb_entries() == 6);
    }
    CHECK(rig.fw.users(Domain::Render) == 0 && rig.fw.users(Domain::Media) == 0);
  }
  // The IMR values of 14.3 step 5.
  CHECK(gen8_engine_imr(gen8_engine_info(Gen8Engine::Rcs), true) == 0xfffff6f6u);
  CHECK(gen8_engine_imr(gen8_engine_info(Gen8Engine::Rcs), false) == 0xfffff6f7u);
  CHECK(gen8_engine_imr(gen8_engine_info(Gen8Engine::Bcs), true) == 0xf6f6ffffu);
  CHECK(gen8_engine_imr(gen8_engine_info(Gen8Engine::Vcs1), false) == 0xf6f7ffffu);
  // An error left from before: the engine must be reset.
  {
    IntelGen8Rig rig(0x1616);
    rig.gt.regs.poke(0x20b8, 0x1);
    std::vector<uint32_t> page(1024, 0);
    IntelMemExeclistEngine execlists(rig.uncore, gen8_execlist_config(Gen8Engine::Rcs, ArrayView<uint32_t>(page.data(), page.size()), 0x10000));
    Gen8EngineEnable result;
    CHECK(gen8_enable_execlists(execlists, rig.uncore, Gen8Engine::Rcs, &result) == MemStatus::Ok);
    CHECK(result.needs_reset && result.esr == 1);
  }
  // A dead GT, a well that never wakes, a bad status page: no IMR written.
  {
    IntelGen8Rig rig(0x1616);
    rig.gt.regs.set_dead(true);
    std::vector<uint32_t> page(1024, 0);
    IntelMemExeclistEngine execlists(rig.uncore, gen8_execlist_config(Gen8Engine::Rcs, ArrayView<uint32_t>(page.data(), page.size()), 0x10000));
    Gen8EngineEnable result;
    CHECK(gen8_enable_execlists(execlists, rig.uncore, Gen8Engine::Rcs, &result) != MemStatus::Ok);
  }
  {
    IntelGen8Rig rig(0x1616);
    rig.gt.wells_answer = false;
    std::vector<uint32_t> page(1024, 0);
    IntelMemExeclistEngine execlists(rig.uncore, gen8_execlist_config(Gen8Engine::Rcs, ArrayView<uint32_t>(page.data(), page.size()), 0x10000));
    Gen8EngineEnable result;
    CHECK(gen8_enable_execlists(execlists, rig.uncore, Gen8Engine::Rcs, &result) == MemStatus::NoWake);
    CHECK(rig.gt.regs.writes_to(0x20a8).empty());
  }
  {
    IntelGen8Rig rig(0x1616);
    std::vector<uint32_t> page(1024, 0);
    IntelMemExeclistEngine execlists(rig.uncore, gen8_execlist_config(Gen8Engine::Rcs, ArrayView<uint32_t>(page.data(), page.size()), 0x10800));
    Gen8EngineEnable result;
    CHECK(gen8_enable_execlists(execlists, rig.uncore, Gen8Engine::Rcs, &result) == MemStatus::BadArgument);
    CHECK(rig.gt.regs.writes().empty());
  }
}

void test_pool() {
  IntelGen8ContextIdPool pool;
  CHECK(pool.in_use() == 0);
  for (uint32_t i = 0; i < IntelGen8ContextIdPool::kTags; ++i) {
    const Optional<uint32_t> tag = pool.acquire();
    CHECK(tag.has_value() && tag.value() == i);
  }
  CHECK(!pool.acquire().has_value());   // 63 in use
  CHECK(pool.in_use() == 63);
  CHECK(pool.release(5));
  CHECK(!pool.release(5));              // twice: refused
  CHECK(!pool.release(63) && !pool.release(1000));
  CHECK(pool.release(40));
  Optional<uint32_t> t = pool.acquire();
  CHECK(t.has_value() && t.value() == 5);   // the lowest free first
  t = pool.acquire();
  CHECK(t.has_value() && t.value() == 40);
  CHECK(IntelGen8ContextIdPool::context_id(0) == 0x20 && IntelGen8ContextIdPool::context_id(1) == 0x40 && IntelGen8ContextIdPool::context_id(62) == 0x7e0);
  uint32_t tag = 0;
  CHECK(IntelGen8ContextIdPool::tag_of(0x60, &tag) && tag == 2);
  CHECK(!IntelGen8ContextIdPool::tag_of(0, &tag) && !IntelGen8ContextIdPool::tag_of(0x61, &tag) && !IntelGen8ContextIdPool::tag_of(64u << 5, &tag));
  CHECK(IntelGen8ContextIdPool::tag_of(63u << 5, &tag) && tag == 62);
}

void test_pool_threads() {
  IntelGen8ContextIdPool pool;
  std::atomic<int> owners[IntelGen8ContextIdPool::kTags];
  for (auto& o : owners) o = 0;
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 20000; ++i) {
        const Optional<uint32_t> tag = pool.acquire();
        if (!tag.has_value()) continue;
        if (owners[tag.value()].fetch_add(1) != 0) ++errors;   // two holders of one tag
        owners[tag.value()].fetch_sub(1);
        if (!pool.release(tag.value())) ++errors;
      }
    });
  }
  for (auto& th : threads) th.join();
  CHECK(errors == 0);
  CHECK(pool.in_use() == 0);
}

void test_descriptor() {
  const IntelMemDevice bdw = gen8_mem_device(*gen8_find_device(0x1616), 0, false);
  const IntelMemDevice chv = gen8_mem_device(*gen8_find_device(0x22b0), 0, false);
  Gen8DescriptorRequest r;
  r.lrca = 0x10000;
  r.context_id = IntelGen8ContextIdPool::context_id(0);
  uint64_t d = 0;
  // valid | mode 3 << 3 | coherent bit 5 | privileged bit 8 | LRCA | ID << 32.
  CHECK(gen8_context_descriptor(bdw, r, &d) == MemStatus::Ok && d == 0x0000002000010139ull);
  r.legacy_32bit = true;   // Cherryview: mode 1
  CHECK(gen8_context_descriptor(chv, r, &d) == MemStatus::Ok && d == 0x0000002000010129ull);
  r.force_restore = true;
  CHECK(gen8_context_descriptor(chv, r, &d) == MemStatus::Ok && d == 0x000000200001012dull);
  r.force_pd_restore = true;
  CHECK(gen8_context_descriptor(chv, r, &d) == MemStatus::Ok && d == 0x000000200001012full);
  r = Gen8DescriptorRequest{};
  r.lrca = 0xfffff000u;
  r.context_id = (1u << 21) - 1;
  CHECK(gen8_context_descriptor(bdw, r, &d) == MemStatus::Ok && d == ((uint64_t{(1u << 21) - 1} << 32) | 0xfffff139u));
  // The checks.
  const uint64_t before = d;
  r.context_id = 0;
  CHECK(gen8_context_descriptor(bdw, r, &d) == MemStatus::BadArgument);
  r.context_id = 1u << 21;
  CHECK(gen8_context_descriptor(bdw, r, &d) == MemStatus::BadArgument);
  r.context_id = 0x20;
  r.lrca = 0;
  CHECK(gen8_context_descriptor(bdw, r, &d) == MemStatus::BadArgument);
  r.lrca = 0x10800;
  CHECK(gen8_context_descriptor(bdw, r, &d) == MemStatus::BadArgument);
  r.lrca = 1ull << 32;
  CHECK(gen8_context_descriptor(bdw, r, &d) == MemStatus::BadArgument);
  CHECK(d == before);
  r.lrca = 0x10000;
  CHECK(gen8_context_descriptor(make_device(Platform::Skylake), r, &d) == MemStatus::BadArgument);
}

void test_force_restore() {
  Gen8ContextSubmitState s;
  CHECK(gen8_force_restore(s, 0x40, false));    // first submission after creation
  CHECK(!gen8_force_restore(s, 0x80, true));    // a lite restore with a new tail
  CHECK(gen8_force_restore(s, 0x80, true));     // the same tail while on the hardware: must be forced
  CHECK(!gen8_force_restore(s, 0x80, false));   // switched out meanwhile: a normal restore
  s.image_dirty = true;                         // the CPU changed the image (a reset fix-up)
  CHECK(gen8_force_restore(s, 0xc0, true));
  CHECK(!s.image_dirty && s.tail_known && s.last_tail == 0xc0);
}

}  // namespace

int main() {
  test_enable();
  test_pool();
  test_pool_threads();
  test_descriptor();
  test_force_restore();
  if (g_failed) {
    printf("IntelGen8ContextsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8ContextsTest: all passed\n");
  return 0;
}
