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

// Hardware errors (Xe2Xe3.md 14.5.1 to 14.5.4) against a register model whose status registers are write-1-to-clear: the mode of each
// platform, the DEV_ERR_STAT sequence of every severity, the CSC path, the GT and SoC trees with their exact counts and register order,
// blank and dead reads, the scan at load, and counters read while errors are handled (threads).
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2HwError.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeIntelXe2Device;
using Access = drivertest::RegisterModel::Access;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr HwSeverity kCor = HwSeverity::Correctable, kNonFatal = HwSeverity::NonFatal, kFatal = HwSeverity::Fatal;
constexpr uint64_t kMaster = 0x190010;   // GFX_MSTR_IRQ

struct Sink final : IXe2HwErrorSink {
  std::vector<uint32_t> errors;
  void csc_firmware_error(uint32_t bits) override { errors.push_back(bits); }
};

// Every status register of 14.5 as write-1-to-clear storage.
void define_w1c(FakeIntelXe2Device& dev) {
  std::vector<uint64_t> regs = {kCscUncorrErrStatus};
  for (uint32_t s = 0; s < 3; ++s) {
    const HwSeverity sev = static_cast<HwSeverity>(s);
    regs.push_back(dev_err_stat(sev));
    regs.push_back(err_stat_gt(sev));
    for (uint32_t n = 0; n < gt_vector_count(sev); ++n) regs.push_back(gt_vector(sev, n));
    for (const uint64_t ieh : {kIehMaster, kIehSlave}) {
      regs.push_back(soc_global_status(ieh, sev));
      regs.push_back(soc_local_status(ieh, sev));
    }
  }
  for (const uint64_t r : regs) dev.regs.define(r).write_one_to_clear();
  dev.regs.define(kMaster).write_one_to_clear();
}

uint64_t reads_of(const std::vector<Access>& log, uint64_t offset) {
  uint64_t n = 0;
  for (const Access& a : log) n += !a.write && a.offset == offset;
  return n;
}
bool touched_range(const std::vector<Access>& log, uint64_t from, uint64_t to) {
  for (const Access& a : log) {
    if (a.offset >= from && a.offset < to) return true;
  }
  return false;
}

Xe2Identity identity_of(Xe2Platform platform, uint16_t graphics, uint16_t media) {
  Xe2Identity id;
  id.platform = platform;
  id.graphics = graphics_ip(graphics);
  id.media = media_ip(media);
  return id;
}

void test_modes() {
  CHECK(hw_error_mode(identity_of(Xe2Platform::Battlemage, 2001, 1301)) == HwErrorMode::ClearOnly);
  CHECK(hw_error_mode(identity_of(Xe2Platform::CrescentIsland, 3511, 3503)) == HwErrorMode::RoutingFault);
  for (const Xe2Platform p : {Xe2Platform::LunarLake, Xe2Platform::PantherLake, Xe2Platform::WildcatLake, Xe2Platform::NovaLakeS,
                              Xe2Platform::NovaLakeP}) {
    CHECK(hw_error_mode(identity_of(p, 3000, 3000)) == HwErrorMode::Ignore);
  }
  CHECK(hw_error_mode(Xe2Identity{}) == HwErrorMode::Ignore);
  CHECK(dev_err_stat(kCor) == 0x10017C && dev_err_stat(kNonFatal) == 0x100178 && dev_err_stat(kFatal) == 0x100174);
  CHECK(ras_node(kCor) == RasNode::Correctable && ras_node(kNonFatal) == RasNode::Uncorrectable && ras_node(kFatal) == RasNode::Uncorrectable);

  // Integrated parts: nothing is read. Crescent Island: a routing fault is counted, nothing is read.
  for (const HwErrorMode mode : {HwErrorMode::Ignore, HwErrorMode::RoutingFault}) {
    FakeIntelXe2Device dev;
    IntelXe2Mmio mmio(dev.regs, false);
    Sink sink;
    IntelXe2HwError errors(mmio, mode, sink);
    dev.regs.poke(dev_err_stat(kFatal), 1);
    errors.handle(7);
    errors.handle(0);
    errors.scan_at_load();
    CHECK(dev.regs.accesses().empty());
    CHECK(errors.routing_faults() == (mode == HwErrorMode::RoutingFault ? 1u : 0u));
  }
}

void test_clear_only() {
  FakeIntelXe2Device dev;
  define_w1c(dev);
  IntelXe2Mmio mmio(dev.regs, false);
  Sink sink;
  IntelXe2HwError errors(mmio, HwErrorMode::ClearOnly, sink);
  // Battlemage: GT, SoC and an unnamed bit are only cleared.
  dev.regs.poke(dev_err_stat(kFatal), kDevErrGt | kDevErrSoc | (1u << 5));
  dev.regs.poke(err_stat_gt(kFatal), 0xFF);
  errors.handle(1u << 2);
  const auto log = dev.regs.accesses();
  CHECK(log.size() == 2 && !log[0].write && log[0].offset == 0x100174 && log[1].write && log[1].value == (kDevErrGt | kDevErrSoc | (1u << 5)));
  CHECK(dev.regs.peek(dev_err_stat(kFatal)) == 0 && dev.regs.peek(err_stat_gt(kFatal)) == 0xFF);
  for (uint32_t n = 0; n < 2; ++n) {
    for (uint32_t c = 0; c < 2; ++c) CHECK(errors.counter(static_cast<RasNode>(n), static_cast<RasComponent>(c)) == 0);
  }
  // A blank register: counted, nothing written.
  dev.regs.clear_log();
  errors.handle(1u << 0);
  CHECK(errors.blank_reads(kCor) == 1 && dev.regs.write_count() == 0);
  // Several severities in one call: each register in order correctable, non-fatal, fatal.
  dev.regs.clear_log();
  dev.regs.poke(dev_err_stat(kCor), 1u << 3);
  dev.regs.poke(dev_err_stat(kNonFatal), 1u << 4);
  dev.regs.poke(dev_err_stat(kFatal), 1u << 5);
  errors.handle(7);
  CHECK(dev.regs.wrote_exactly({{0x10017C, 1u << 3}, {0x100178, 1u << 4}, {0x100174, 1u << 5}}));
}

void test_csc() {
  for (const HwErrorMode mode : {HwErrorMode::ClearOnly, HwErrorMode::Trees}) {
    FakeIntelXe2Device dev;
    define_w1c(dev);
    IntelXe2Mmio mmio(dev.regs, false);
    Sink sink;
    IntelXe2HwError errors(mmio, mode, sink);
    // The CSC bit ends the examination: the GT bit next to it is not walked, even with the trees.
    dev.regs.poke(dev_err_stat(kNonFatal), kDevErrCsc | kDevErrGt | kDevErrSoc);
    dev.regs.poke(kCscUncorrErrStatus, kCscFwReported | 1u);
    dev.regs.poke(kCscUncorrFwErrDw0, 0xA | 0x30);   // CSE disabled, data corruption, and unnamed bits
    errors.handle(1u << 1);
    CHECK(sink.errors.size() == 1 && sink.errors[0] == 0xA && errors.csc_firmware_errors() == 2);
    CHECK(dev.regs.wrote_exactly({{kCscUncorrErrStatus, kCscFwReported | 1u}, {0x100178, kDevErrCsc | kDevErrGt | kDevErrSoc}}));
    const auto log = dev.regs.accesses();
    CHECK(reads_of(log, err_stat_gt(kNonFatal)) == 0 && !touched_range(log, 0x280000, 0x290000));
    CHECK(dev.regs.peek(kCscUncorrErrStatus) == 0 && dev.regs.peek(dev_err_stat(kNonFatal)) == 0);

    // No firmware-reported bit: the error word is not read. Firmware bits all clear: no survivability.
    dev.regs.clear_log();
    dev.regs.poke(dev_err_stat(kFatal), kDevErrCsc);
    dev.regs.poke(kCscUncorrErrStatus, 1u << 2);
    errors.handle(1u << 2);
    CHECK(reads_of(dev.regs.accesses(), kCscUncorrFwErrDw0) == 0 && sink.errors.size() == 1);
    dev.regs.poke(dev_err_stat(kFatal), kDevErrCsc);
    dev.regs.poke(kCscUncorrErrStatus, kCscFwReported);
    dev.regs.poke(kCscUncorrFwErrDw0, 0xF0);
    errors.handle(1u << 2);
    CHECK(sink.errors.size() == 1 && errors.csc_firmware_errors() == 2);
    // A blank CSC status: counted, not written; DEV_ERR_STAT is still cleared.
    dev.regs.clear_log();
    dev.regs.poke(dev_err_stat(kFatal), kDevErrCsc);
    errors.handle(1u << 2);
    CHECK(errors.csc_blank_reads() == 1 && dev.regs.wrote_exactly({{0x100174, kDevErrCsc}}));
  }
}

void test_gt_tree() {
  FakeIntelXe2Device dev;
  define_w1c(dev);
  IntelXe2Mmio mmio(dev.regs, false);
  Sink sink;
  IntelXe2HwError errors(mmio, HwErrorMode::Trees, sink);
  // Correctable: vectors 0 (2 bits) and 2 (1 bit); ERR_STAT_GT with two named bits and an unnamed one.
  dev.regs.poke(dev_err_stat(kCor), kDevErrGt);
  dev.regs.poke(gt_vector(kCor, 0), 0x3);
  dev.regs.poke(gt_vector(kCor, 2), 0x100);
  dev.regs.poke(err_stat_gt(kCor), (1u << 15) | (1u << 1) | (1u << 7));
  errors.handle(1u << 0);
  CHECK(errors.counter(RasNode::Correctable, RasComponent::CoreCompute) == 2 + 2 + 1);
  CHECK(dev.regs.wrote_exactly({{err_stat_gt(kCor), (1u << 15) | (1u << 1) | (1u << 7)},
                                {gt_vector(kCor, 0), 0x3},
                                {gt_vector(kCor, 2), 0x100},
                                {0x10017C, kDevErrGt}}));
  CHECK(reads_of(dev.regs.accesses(), gt_vector(kCor, 3)) == 1 && reads_of(dev.regs.accesses(), gt_vector(kCor, 4)) == 0);

  // Fatal: eight vectors; vectors 0 and 1 non-zero: ERR_STAT_GT is read once (the first read found it non-zero).
  dev.regs.clear_log();
  dev.regs.poke(dev_err_stat(kFatal), kDevErrGt);
  dev.regs.poke(gt_vector(kFatal, 0), 0x1);
  dev.regs.poke(gt_vector(kFatal, 1), 0x1);
  dev.regs.poke(gt_vector(kFatal, 7), 0xF0);
  dev.regs.poke(err_stat_gt(kFatal), (1u << 6) | (1u << 3) | (1u << 1));   // GuC, FPU; bit 1 is not a fatal name
  errors.handle(1u << 2);
  CHECK(errors.counter(RasNode::Uncorrectable, RasComponent::CoreCompute) == 1 + 1 + 4 + 2);
  CHECK(reads_of(dev.regs.accesses(), err_stat_gt(kFatal)) == 1);
  for (uint32_t n = 0; n < 8; ++n) CHECK(reads_of(dev.regs.accesses(), gt_vector(kFatal, n)) == 1);
  CHECK(dev.regs.peek(gt_vector(kFatal, 7)) == 0 && dev.regs.peek(err_stat_gt(kFatal)) == 0);
  // ERR_STAT_GT read 0 for vector 0: it is read again for vector 1, and not written.
  dev.regs.clear_log();
  dev.regs.poke(dev_err_stat(kFatal), kDevErrGt);
  dev.regs.poke(gt_vector(kFatal, 0), 0x1);
  dev.regs.poke(gt_vector(kFatal, 1), 0x1);
  errors.handle(1u << 2);
  CHECK(reads_of(dev.regs.accesses(), err_stat_gt(kFatal)) == 2 && dev.regs.writes_to(err_stat_gt(kFatal)).empty());
  // Vector 2 alone: ERR_STAT_GT is not read.
  dev.regs.clear_log();
  dev.regs.poke(dev_err_stat(kFatal), kDevErrGt);
  dev.regs.poke(gt_vector(kFatal, 2), 0x1);
  errors.handle(1u << 2);
  CHECK(reads_of(dev.regs.accesses(), err_stat_gt(kFatal)) == 0);

  // Non-fatal: 1 is counted and no register of the tree is read.
  dev.regs.clear_log();
  const uint64_t before = errors.counter(RasNode::Uncorrectable, RasComponent::CoreCompute);
  dev.regs.poke(dev_err_stat(kNonFatal), kDevErrGt);
  errors.handle(1u << 1);
  CHECK(errors.counter(RasNode::Uncorrectable, RasComponent::CoreCompute) == before + 1);
  const auto log = dev.regs.accesses();
  CHECK(log.size() == 2 && log[0].offset == 0x100178 && log[1].offset == 0x100178 && log[1].write);
}

void test_soc_tree() {
  const uint32_t master_global = (1u << 0) | (1u << 1) | (1u << 5) | (1u << 30);
  const uint32_t slave_global = (1u << 0) | (1u << 18) | (1u << 17);
  const uint32_t slave_local = (1u << 0) | (1u << 20) | (1u << 7);
  const uint32_t master_local = (1u << 4) | (1u << 5) | (1u << 20);
  for (const HwSeverity s : {kNonFatal, kFatal}) {
    FakeIntelXe2Device dev;
    define_w1c(dev);
    IntelXe2Mmio mmio(dev.regs, false);
    Sink sink;
    IntelXe2HwError errors(mmio, HwErrorMode::Trees, sink);
    dev.regs.poke(dev_err_stat(s), kDevErrSoc);
    dev.regs.poke(soc_global_status(kIehMaster, s), master_global);
    dev.regs.poke(soc_global_status(kIehSlave, s), slave_global);
    dev.regs.poke(soc_local_status(kIehSlave, s), slave_local);
    dev.regs.poke(soc_local_status(kIehMaster, s), master_local);
    errors.handle(1u << static_cast<uint32_t>(s));
    const bool fatal = s == kFatal;
    // slave local (fatal only) 2, slave global 2, master local 2 (fatal: 4, 20) or 1 (non-fatal: 4), master global 3.
    const uint64_t want = (fatal ? 2 : 0) + 2 + (fatal ? 2 : 1) + 3;
    CHECK(errors.counter(RasNode::Uncorrectable, RasComponent::SocInternal) == want);
    CHECK(errors.counter(RasNode::Uncorrectable, RasComponent::CoreCompute) == 0);
    const uint32_t mask = ~(1u << static_cast<uint32_t>(s));
    CHECK(dev.regs.wrote_exactly({{soc_event_control(kIehMaster), mask},
                                  {soc_event_control(kIehSlave), mask},
                                  {soc_local_status(kIehSlave, s), slave_local},
                                  {soc_global_status(kIehSlave, s), slave_global},
                                  {soc_local_status(kIehMaster, s), master_local},
                                  {soc_global_status(kIehMaster, s), master_global},
                                  {soc_event_control(kIehMaster), 7},
                                  {soc_event_control(kIehSlave), 7},
                                  {dev_err_stat(s), kDevErrSoc}}));
    for (const uint64_t ieh : {kIehMaster, kIehSlave}) {
      CHECK(dev.regs.peek(soc_global_status(ieh, s)) == 0 && dev.regs.peek(soc_local_status(ieh, s)) == 0);
    }
    // Without the slave bit the slave is not read; without the local bit the local status is not read.
    dev.regs.clear_log();
    dev.regs.poke(dev_err_stat(s), kDevErrSoc);
    dev.regs.poke(soc_global_status(kIehMaster, s), 1u << 9);
    dev.regs.poke(soc_global_status(kIehSlave, s), 0xFFFF);
    errors.handle(1u << static_cast<uint32_t>(s));
    const auto log = dev.regs.accesses();
    CHECK(reads_of(log, soc_global_status(kIehSlave, s)) == 0 && reads_of(log, soc_local_status(kIehMaster, s)) == 0);
    CHECK(errors.counter(RasNode::Uncorrectable, RasComponent::SocInternal) == want + 1);
  }
  {
    // Correctable: everything cleared with all-ones, nothing read or counted.
    FakeIntelXe2Device dev;
    define_w1c(dev);
    IntelXe2Mmio mmio(dev.regs, false);
    Sink sink;
    IntelXe2HwError errors(mmio, HwErrorMode::Trees, sink);
    dev.regs.poke(dev_err_stat(kCor), kDevErrSoc | kDevErrGt);
    dev.regs.poke(soc_global_status(kIehMaster, kCor), 0x3);
    errors.handle(1u << 0);
    CHECK(dev.regs.wrote_exactly({{soc_event_control(kIehMaster), ~1u},
                                  {soc_event_control(kIehSlave), ~1u},
                                  {soc_global_status(kIehMaster, kCor), 0xFFFFFFFFu},
                                  {soc_local_status(kIehMaster, kCor), 0xFFFFFFFFu},
                                  {soc_global_status(kIehSlave, kCor), 0xFFFFFFFFu},
                                  {soc_local_status(kIehSlave, kCor), 0xFFFFFFFFu},
                                  {soc_event_control(kIehMaster), 7},
                                  {soc_event_control(kIehSlave), 7},
                                  {0x10017C, kDevErrSoc | kDevErrGt}}));
    CHECK(reads_of(dev.regs.accesses(), soc_global_status(kIehMaster, kCor)) == 0);
    CHECK(errors.counter(RasNode::Correctable, RasComponent::SocInternal) == 0 && dev.regs.peek(soc_global_status(kIehMaster, kCor)) == 0);
  }
}

void test_dead_and_scan() {
  {
    FakeIntelXe2Device dev;
    IntelXe2Mmio mmio(dev.regs, false);
    Sink sink;
    IntelXe2HwError errors(mmio, HwErrorMode::Trees, sink);
    dev.regs.set_dead(true);
    errors.handle(7);
    errors.scan_at_load();
    CHECK(errors.dead_reads() == 4 && dev.regs.write_count() == 0);
  }
  {
    // A dead CSC status after a live DEV_ERR_STAT.
    FakeIntelXe2Device dev;
    IntelXe2Mmio mmio(dev.regs, false);
    Sink sink;
    IntelXe2HwError errors(mmio, HwErrorMode::ClearOnly, sink);
    dev.regs.poke(dev_err_stat(kFatal), kDevErrCsc);
    dev.regs.poke(kCscUncorrErrStatus, 0xFFFFFFFFu);
    errors.handle(1u << 2);
    CHECK(errors.dead_reads() == 1 && sink.errors.empty());
  }
  for (const HwErrorMode mode : {HwErrorMode::ClearOnly, HwErrorMode::Trees}) {
    // Errors latched before the driver: handled, then the master value written back.
    FakeIntelXe2Device dev;
    define_w1c(dev);
    IntelXe2Mmio mmio(dev.regs, false);
    Sink sink;
    IntelXe2HwError errors(mmio, mode, sink);
    const uint32_t master = (1u << 27) | (1u << 0) | (1u << 10);
    dev.regs.poke(kMaster, master);
    dev.regs.poke(dev_err_stat(kNonFatal), 1u << 9);
    errors.scan_at_load();
    CHECK(dev.regs.wrote_exactly({{0x100178, 1u << 9}, {kMaster, master}}));
    CHECK(dev.regs.peek(kMaster) == 0);
    // Nothing latched: only the master is read and written back.
    dev.regs.clear_log();
    errors.scan_at_load();
    CHECK(dev.regs.wrote_exactly({{kMaster, 0}}) && dev.regs.accesses().size() == 2);
  }
  static_assert(kMaster == hardware::intel_xe2::reg::kGfxMstrIrq);
}

void test_threads() {
  // Counters read on other cores while the handler counts.
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  Sink sink;
  IntelXe2HwError errors(mmio, HwErrorMode::Trees, sink);
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> last{0};
  std::atomic<bool> monotonic{true};
  std::vector<std::thread> readers;
  for (int t = 0; t < 3; ++t) {
    readers.emplace_back([&] {
      uint64_t previous = 0;
      while (!stop.load()) {
        const uint64_t v = errors.counter(RasNode::Uncorrectable, RasComponent::CoreCompute);
        if (v < previous) monotonic = false;
        previous = v;
        last = v;
      }
    });
  }
  for (int i = 0; i < 2000; ++i) {
    dev.regs.poke(dev_err_stat(kNonFatal), kDevErrGt);
    errors.handle(1u << 1);
  }
  stop = true;
  for (std::thread& t : readers) t.join();
  CHECK(monotonic && errors.counter(RasNode::Uncorrectable, RasComponent::CoreCompute) == 2000);
}

}  // namespace

int main() {
  test_modes();
  test_clear_only();
  test_csc();
  test_gt_tree();
  test_soc_tree();
  test_dead_and_scan();
  test_threads();
  if (g_failed) {
    printf("IntelXe2HwErrorTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2HwErrorTest: all passed\n");
  return 0;
}
