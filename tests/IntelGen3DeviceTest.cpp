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

// The Gen3 unit as a whole (docs/Hardware/Intel/Gen3.md 1, 4.1, 7, 9.6, 14, 15.2, 15.4, 18.1 to 18.8): the registration and the PCI
// matches, the start through DriverHost on every chip class against the board of FakeIntelGen3Board.hpp (the initialization sequence, the
// firmware's framebuffer kept, the first request run by the command-streamer model through the GTT), blits through the ring, requests from
// several threads, suspend and resume with the GTT and fences rewritten, hang recovery, and start() failing at every allocation and at
// each step with nothing left behind.
//
// Built twice: with real threads (tests/HostThreads.cpp) and without (tests/KernelStubs.cpp, INTEL_GEN3_NO_THREADS), where everything
// runs from the wait loops.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#if !defined(INTEL_GEN3_NO_THREADS)
#include <thread>
#endif
#include "FakeIntelGen3Board.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Blit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Instance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"

using namespace hardware;
using namespace hardware::intel_gen3;
using drivertest::FakeIntelGen3Board;

#if defined(INTEL_GEN3_NO_THREADS)
static const char* const kName = "IntelGen3DevicePumpTest";
#else
static const char* const kName = "IntelGen3DeviceTest";
#endif
static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kAllChips[] = {0x3577, 0x2562, 0x3582, 0x358e, 0x2572, 0x2582, 0x258a, 0x2592,
                                  0x2772, 0x27a2, 0x27ae, 0x29c2, 0x29b2, 0x29d2, 0xa001, 0xa011};

struct Host {
  driver::DriverRegistry registry;
  driver::DriverHost host;
  explicit Host(FakeIntelGen3Board& board) : host(registry, board.services()) { register_intel_gen3(registry); }
};

IntelGen3Instance* as_gen3(driver::IDriverInstance* instance) { return static_cast<IntelGen3Instance*>(instance); }

void test_registration() {
  driver::DriverRegistry registry;
  register_intel_gen3(registry);
  CHECK(registry.count() == 1 && registry.by_name("intel-gen3") != nullptr);
  CHECK(intel_gen3_pci_matches().size() == 16);
  for (const uint16_t id : kAllChips) {
    PciDeviceInfo info{{0, 2, 0}, 0x8086, id, 0x03, 0x00, 0x00};
    CHECK(static_cast<bool>(registry.match_pci(info)));
    info.class_code = 0x04;
    CHECK(!registry.match_pci(info));
  }
  const PciDeviceInfo i965{{0, 2, 0}, 0x8086, 0x2a02, 0x03, 0, 0};
  const PciDeviceInfo other{{0, 2, 0}, 0x10de, 0x2582, 0x03, 0, 0};
  CHECK(!registry.match_pci(i965) && !registry.match_pci(other));
}

// One start on `id`, checked step by step.
void check_start(uint16_t id) {
  FakeIntelGen3Board board(id);
  const uint64_t heap = board.arena.live_heap_allocations(), device = board.arena.live_device_allocations();
  const uint16_t command = board.command();
  {
    Host host(board);
    IntelGen3Instance* gen3 = as_gen3(host.host.bind_pci(board.graphics()));
    CHECK(gen3 != nullptr);
    if (!gen3) {
      printf("  chip %04x did not start\n", id);
      return;
    }
    CHECK(std::string(gen3->status()) == "running (polled: no INTx line)");
    IntelGen3Device& dev = *gen3->device();
    const Chip& chip = dev.chip();
    // 7 step 17: the first request ran: one batch, privileged (bit 0 clear), at the kernel batch's GGTT address, completed.
    CHECK(board.streamer.batches.size() == 1);
    if (!board.streamer.batches.empty()) CHECK(board.streamer.batches[0].address == dev.kernel_batch_ggtt());
    CHECK(dev.engine().completed() == 1 && dev.passed(1));
    // 16: the i830/845G TLB eviction blit precedes the batch.
    CHECK(chip.tlb_workaround() == (board.streamer.blits.size() == 1));
    if (chip.tlb_workaround() && !board.streamer.blits.empty()) CHECK(board.streamer.blits[0].header == 0x50300003);
    // 7 steps 4 and 5: the firmware's framebuffer entries are kept, every other unused entry points at the scratch page.
    CHECK(dev.firmware_first() == 0 && dev.firmware_count() == FakeIntelGen3Board::kFirmwarePages);
    for (uint32_t i = 0; i < FakeIntelGen3Board::kFirmwarePages; i += 37) CHECK(board.gtt_entry(i) == ((board.stolen_base + i * 4096ull) | 1u));
    const uint64_t last = dev.memory().total_entries - 1;
    CHECK(board.gtt_entry(last) == dev.gtt().scratch_entry());
    CHECK(dev.gtt().shadow_entry(last) == dev.gtt().scratch_entry() && dev.gtt().shadow_entry(5) == board.gtt_entry(5));
    // The kernel batch is bound outside the framebuffer, in the mappable part, cacheable.
    CHECK(dev.kernel_batch_ggtt() >= FakeIntelGen3Board::kFirmwarePages * 4096ull && dev.kernel_batch_ggtt() < dev.memory().mappable_bytes());
    CHECK((board.gtt_entry(dev.kernel_batch_ggtt() / 4096) & 7u) == 7u);
    // 7 step 2: DMA limit (36 bits only on G33/Pineview) and the PCI command: memory, bus master, INTx off.
    CHECK((board.command() & 0x0406) == 0x0406);
    // 7 steps 6 to 16 in order (the parts every chip has).
    namespace r = reg;
    std::vector<drivertest::RegisterModel::Write> order;
    if (chip.gen3()) order.push_back({r::kGfxFlushControl, 0});
    order.push_back({r::kPgtblCtl, chip.g33_class() ? (board.pgtbl_ctl & ~1u) : (board.pgtbl_ctl | 1u)});
    if (chip.gen3()) order.push_back({r::kGfxFlushControl, 0});
    order.push_back({r::fence(0), 0});
    order.push_back({r::fence(chip.fence_count() - 1), 0});
    order.push_back({r::kEmr, 0xffffffff});
    order.push_back({r::kImr, 0xffffffff});
    order.push_back({r::kIer, 0});
    order.push_back({r::kHwstam, r::kHwstamRender});
    order.push_back({r::kRingCtl, 0x3001});
    CHECK(board.mmio.wrote_in_order(order));
    // 9.5: the swizzle (G33: equal ranks give bits 9/10; 915/945/Pineview single channel: none; Gen2: none).
    const SwizzleModes swizzle = dev.swizzle();
    if (chip.g33_class() && !chip.is(ChipClass::Pineview)) {
      CHECK(swizzle.x == Swizzle::Bit9_10 && swizzle.y == Swizzle::Bit9);
    } else {
      CHECK(swizzle.x == Swizzle::None && swizzle.y == Swizzle::None);
    }
    CHECK(board.mmio.violations().empty() && board.gtt_table.violations().empty() && board.flush_page.violations().empty());
    // The fragment program compiler is offered while the device runs (DriverArchitecture.md 4.4).
    gpu::IShaderBackend* backend = gen3->shader_backend();
    CHECK(backend != nullptr);
    if (backend) {
      gpu::ShaderBinary bin(board.arena);
      gpu::ShaderSource src;
      src.stage = gpu::ShaderBackendStage::Fragment;
      src.text = StringView("FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 {1.0, 0.0, 0.0, 1.0}\nMOV OUT[0], IMM[0]\nEND\n");
      CHECK(backend->compile(src, {}, bin) == gpu::ShaderError::None && bin.code.size() == 12);
    }
    host.host.stop_all();   // (destroys the instance, and with it the backend)
    CHECK(board.mmio.peek(r::kRingCtl) == 0);
  }
  // Everything given back; the command register as the firmware left it.
  CHECK(board.arena.live_heap_allocations() == heap && board.arena.live_device_allocations() == device);
  CHECK(board.command() == command);
}

void test_start_every_chip() {
  for (const uint16_t id : kAllChips) check_start(id);
}

void test_blit_through_ring() {
  FakeIntelGen3Board board(0x27a2);
  Host host(board);
  IntelGen3Instance* gen3 = as_gen3(host.host.bind_pci(board.graphics()));
  CHECK(gen3 != nullptr);
  if (!gen3) return;
  IntelGen3Device& dev = *gen3->device();
  intel_mem::IntelMemCommandWriter w(dev.kernel_batch().cast<uint32_t>());
  BlitSurface fb;
  fb.address = 0;   // the firmware's framebuffer at GGTT 0: 1024 x 300 at 32 bpp
  fb.pitch = 4096;
  fb.bytes = FakeIntelGen3Board::kFirmwarePages * 4096ull;
  CHECK(emit_xy_color_blt(dev.chip(), w, fb, {0, 0, 1024, 300}, 0x00336699) == Status::Ok);
  CHECK(emit_batch_end(w) == Status::Ok);
  BatchSubmit batch;
  batch.address = dev.kernel_batch_ggtt();
  batch.bytes = static_cast<uint32_t>(w.count() * 4);
  batch.privilege = BatchPrivilege::Kernel;
  uint32_t seqno = 0;
  CHECK(dev.submit(batch, &seqno) == Status::Ok && seqno == 2);
  CHECK(dev.wait(seqno, 1'000'000) == Status::Ok);
  CHECK(board.streamer.batches.size() == 2);
  // The batch the streamer was pointed at holds the blit, dword for dword.
  const ArrayView<uint32_t> written = dev.kernel_batch().cast<uint32_t>();
  CHECK(written[0] == 0x54300004 && written[1] == 0x03f01000 && written[3] == ((300u << 16) | 1024u) && written[6] == 0x05000000);
  // A user batch carries bit 0 (non-privileged).
  batch.privilege = BatchPrivilege::User;
  CHECK(dev.submit(batch, &seqno) == Status::Ok && dev.wait(seqno, 1'000'000) == Status::Ok);
  CHECK(board.streamer.batches.back().address == (dev.kernel_batch_ggtt() | 1u));
  // GGTT allocation: page 0 and the framebuffer are never handed out; non-mappable space is used first on G33-class chips only.
  const Optional<uint64_t> a = dev.allocate_ggtt(8192, 4096, true);
  CHECK(a.has_value() && a.value() >= FakeIntelGen3Board::kFirmwarePages * 4096ull);
  if (a.has_value()) dev.release_ggtt(a.value());
  CHECK(!dev.allocate_ggtt(100, 4096, true).has_value());
}

void test_g33_upper_space() {
  FakeIntelGen3Board board(0x29c2);
  Host host(board);
  IntelGen3Instance* gen3 = as_gen3(host.host.bind_pci(board.graphics()));
  CHECK(gen3 != nullptr);
  if (!gen3) return;
  IntelGen3Device& dev = *gen3->device();
  CHECK(dev.memory().mappable_bytes() == FakeIntelGen3Board::kApertureBytes && dev.memory().address_space() == 512ull * 1024 * 1024);
  const Optional<uint64_t> high = dev.allocate_ggtt(1 << 20, 4096, false), low = dev.allocate_ggtt(1 << 20, 4096, true);
  CHECK(high.has_value() && high.value() >= dev.memory().mappable_bytes());
  CHECK(low.has_value() && low.value() < dev.memory().mappable_bytes());
  driver::DmaBuffer buffer;
  CHECK(buffer.allocate(board.arena, 8192));
  if (high.has_value()) {
    CHECK(dev.bind_buffer(buffer, high.value()) == Status::Ok);
    CHECK(gtt_decode(dev.chip(), board.gtt_entry(high.value() / 4096 + 1)) == buffer.bus() + 4096);
    CHECK(dev.bind_buffer(buffer, dev.memory().address_space() - 4096) == Status::BadArgument);
    CHECK(dev.bind_buffer(buffer, high.value() + 1) == Status::BadArgument);
    dev.release_ggtt(high.value());
  }
  if (low.has_value()) dev.release_ggtt(low.value());
  // The ring and (G33: GGTT) status page are bound: HWS_PGA holds a GGTT address.
  CHECK(board.mmio.peek(reg::kHwsPga) != 0 && board.mmio.peek(reg::kHwsPga) < dev.memory().address_space());
}

#if !defined(INTEL_GEN3_NO_THREADS)
void test_threads() {
  FakeIntelGen3Board board(0x2772);
  Host host(board);
  IntelGen3Instance* gen3 = as_gen3(host.host.bind_pci(board.graphics()));
  CHECK(gen3 != nullptr);
  if (!gen3) return;
  IntelGen3Device& dev = *gen3->device();
  intel_mem::IntelMemCommandWriter w(dev.kernel_batch().cast<uint32_t>());
  CHECK(emit_batch_end(w) == Status::Ok);
  constexpr int kThreads = 4, kEach = 40;
  int failures[kThreads] = {};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kEach; ++i) {
        BatchSubmit batch;
        batch.address = dev.kernel_batch_ggtt();
        batch.bytes = 8;
        batch.privilege = BatchPrivilege::Kernel;
        uint32_t seqno = 0;
        if (dev.submit(batch, &seqno) != Status::Ok || dev.wait(seqno, 2'000'000) != Status::Ok) ++failures[t];
      }
    });
  }
  for (std::thread& t : threads) t.join();
  for (int t = 0; t < kThreads; ++t) CHECK(failures[t] == 0);
  CHECK(dev.engine().completed() == 1 + kThreads * kEach && board.streamer.batches.size() == 1u + kThreads * kEach);
  // The user interrupt is masked again once nobody waits (14.1 step 4).
  CHECK((dev.interrupts().imr() & reg::kIrqUser) != 0);
}
#endif

void test_suspend_resume(uint16_t id) {
  FakeIntelGen3Board board(id);
  Host host(board);
  IntelGen3Instance* gen3 = as_gen3(host.host.bind_pci(board.graphics()));
  CHECK(gen3 != nullptr);
  if (!gen3) return;
  IntelGen3Device& dev = *gen3->device();
  // A fence in use (9.4) and a copy of the table as it is.
  uint32_t value = 0, index = 0;
  CHECK(fence_encode(dev.chip(), 0x01000000, 1 << 20, Tiling::X, dev.chip().gen2() ? 1024 : 2048, &value));
  CHECK(dev.fences().acquire(9, value, &index) == Status::Ok);
  std::vector<uint32_t> before;
  for (uint64_t i = 0; i < dev.memory().total_entries; ++i) before.push_back(board.gtt_entry(i));
  CHECK(host.host.suspend_all() == 1 && std::string(gen3->status()) == "suspended");
  CHECK((board.mmio.peek(reg::kImr)) == 0xffffffff && board.mmio.peek(reg::kIer) == 0);
  BatchSubmit batch;
  batch.address = dev.kernel_batch_ggtt();
  batch.bytes = 8;
  batch.privilege = BatchPrivilege::Kernel;
  uint32_t seqno = 0;
  CHECK(dev.submit(batch, &seqno) == Status::NotReady);
  // The machine slept: the table, the fences, the ring registers and PGTBL_CTL are gone.
  for (uint64_t i = 0; i < dev.memory().total_entries; ++i) board.gtt().poke(board.gtt_offset() + i * 4, 0);
  board.reset_effects();
  board.mmio.poke(reg::kPgtblCtl, board.pgtbl_ctl & ~1u);
  CHECK(host.host.resume_all() == 1 && std::string(gen3->status()) == "running (polled: no INTx line)");
  bool same = true;
  for (uint64_t i = 0; i < dev.memory().total_entries; ++i) same &= board.gtt_entry(i) == before[i];
  CHECK(same);
  CHECK(board.mmio.peek(reg::fence(index)) == value);
  CHECK(dev.submit(batch, &seqno) == Status::Ok && dev.wait(seqno, 1'000'000) == Status::Ok && seqno == 2);
  // A ring that never drains: suspend fails and the device keeps running.
  board.streamer.execute = false;
  CHECK(dev.submit(batch, &seqno) == Status::Ok);
  CHECK(!gen3->suspend() && std::string(gen3->status()) == "suspend failed: ring did not drain");
  board.streamer.execute = true;
}

void test_hang_recovery(uint16_t id) {
  FakeIntelGen3Board board(id);
  Host host(board);
  IntelGen3Instance* gen3 = as_gen3(host.host.bind_pci(board.graphics()));
  CHECK(gen3 != nullptr);
  if (!gen3) return;
  IntelGen3Device& dev = *gen3->device();
  BatchSubmit batch;
  batch.address = dev.kernel_batch_ggtt();
  batch.bytes = 8;
  batch.privilege = BatchPrivilege::Kernel;
  uint32_t hung = 0, next = 0;
  board.streamer.execute = false;   // the streamer stops in this request (the reset restarts it)
  CHECK(dev.submit(batch, &hung) == Status::Ok);
  CHECK(dev.wait(hung, 1'000'000) == Status::Timeout && dev.recoveries() == 0);   // shorter than the hang timeout
  CHECK(dev.wait(hung, 10'000'000) == Status::Invalid);                         // abandoned by the recovery
  CHECK(dev.recoveries() == 1 && board.resets == 1 && !dev.lost());
  CHECK(dev.submit(batch, &next) == Status::Ok && dev.wait(next, 1'000'000) == Status::Ok);
  CHECK(dev.wait(hung, 1000) == Status::Invalid);
  // The fences and PGTBL_CTL were rewritten after the pulse.
  CHECK((board.mmio.peek(reg::kPgtblCtl) & 1u) == (dev.chip().g33_class() ? 0u : 1u));
}

void test_gen2_hang_restarts_ring() {
  // 15.2: Gen2 has no reset; the ring is restarted past the guilty request.
  FakeIntelGen3Board board(0x3582);
  Host host(board);
  IntelGen3Instance* gen3 = as_gen3(host.host.bind_pci(board.graphics()));
  CHECK(gen3 != nullptr);
  if (!gen3) return;
  IntelGen3Device& dev = *gen3->device();
  BatchSubmit batch;
  batch.address = dev.kernel_batch_ggtt();
  batch.bytes = 8;
  batch.privilege = BatchPrivilege::Kernel;
  uint32_t hung = 0, next = 0;
  board.streamer.execute = false;
  CHECK(dev.submit(batch, &hung) == Status::Ok);
  CHECK(dev.wait(hung, 10'000'000) == Status::Invalid && dev.recoveries() == 1 && board.resets == 0);
  board.streamer.execute = true;   // the streamer resumes (the hope of 15.2)
  CHECK(dev.submit(batch, &next) == Status::Ok && dev.wait(next, 1'000'000) == Status::Ok);
}

void test_instruction_error_recovers_at_once() {
  FakeIntelGen3Board board(0x29c2);
  Host host(board);
  IntelGen3Instance* gen3 = as_gen3(host.host.bind_pci(board.graphics()));
  CHECK(gen3 != nullptr);
  if (!gen3) return;
  IntelGen3Device& dev = *gen3->device();
  board.streamer.execute = false;
  BatchSubmit batch;
  batch.address = dev.kernel_batch_ggtt();
  batch.bytes = 8;
  batch.privilege = BatchPrivilege::Kernel;
  uint32_t hung = 0;
  CHECK(dev.submit(batch, &hung) == Status::Ok);
  // 14.2: the streamer reports an instruction error (EIR bit 0 under IIR master error): the device recovers without the hang timeout.
  board.mmio.poke_bits(reg::kEir, reg::kErrInstruction);
  board.mmio.poke_bits(reg::kIir, reg::kIrqMasterError);
  const uint64_t t0 = board.time.now_us();
  CHECK(dev.wait(hung, 10'000'000) == Status::Invalid);
  CHECK(board.time.now_us() - t0 < IntelGen3Device::kHangTimeoutUs && dev.recoveries() == 1);
}

// start() failing at every allocation, with nothing left behind.
void test_allocation_failures(uint16_t id) {
  bool started = false;
  for (uint32_t n = 0; n < 64 && !started; ++n) {
    FakeIntelGen3Board board(id);
    const uint64_t heap = board.arena.live_heap_allocations(), device = board.arena.live_device_allocations();
    const uint16_t command = board.command();
    {
      driver::DriverBindContext context;
      context.services = board.services();
      context.pci_device = board.graphics();
      IntelGen3Instance instance(context);
      board.arena.fail_after(n);
      started = instance.start();
      board.arena.fail_after(1000000);
      if (!started) {
        CHECK(instance.device() == nullptr);
        CHECK(board.arena.live_heap_allocations() == heap && board.arena.live_device_allocations() == device);
        CHECK(board.command() == command);
        CHECK(std::string(instance.status()).rfind("start failed", 0) == 0);
        // The firmware's framebuffer entries survived the failed start.
        CHECK(board.gtt_entry(7) == ((board.stolen_base + 7 * 4096ull) | 1u));
      } else {
        CHECK(n >= 5);   // instance-side device, GTT scratch and copy, status page, ring, batch at least
      }
    }
    CHECK(board.arena.live_heap_allocations() == heap && board.arena.live_device_allocations() == device);
  }
  CHECK(started);
}

std::string start_status(FakeIntelGen3Board& board, driver::DriverServices services, PciDeviceInfo info) {
  driver::DriverBindContext context;
  context.services = services;
  context.pci_device = info;
  const uint64_t heap = board.arena.live_heap_allocations(), device = board.arena.live_device_allocations();
  std::string status;
  {
    IntelGen3Instance instance(context);
    CHECK(!instance.start());
    status = instance.status();
  }
  CHECK(board.arena.live_heap_allocations() == heap && board.arena.live_device_allocations() == device);
  return status;
}

void test_start_failures() {
  {
    FakeIntelGen3Board board(0x2772);
    PciDeviceInfo info = board.graphics();
    info.address = {0, 3, 0};
    CHECK(start_status(board, board.services(), info) == "start failed: not at 0:2.0");
    info = board.graphics();
    info.device_id = 0x2a02;
    CHECK(start_status(board, board.services(), info) == "start failed: not a Gen2/Gen3 device");
    driver::DriverServices none = board.services();
    none.pci = nullptr;
    CHECK(start_status(board, none, board.graphics()) == "start failed: a driver service is missing");
  }
  {
    FakeIntelGen3Board board(0x29c2);   // section 1 pairs G33 with bridge 0x29c0
    drivertest::FakeIntelGen3Pci::set32(*board.pci.find({0, 0, 0}), 0, 0x29b08086);
    CHECK(start_status(board, board.services(), board.graphics()) == "start failed: host bridge does not pair with the device");
  }
  {
    FakeIntelGen3Board board(0x2772);
    board.mmio.set_dead(true);
    CHECK(start_status(board, board.services(), board.graphics()) == "start failed: stolen memory or GTT size");
    CHECK(board.command() == 0x0003);
  }
  {
    FakeIntelGen3Board board(0x2772);   // the firmware left no flush page and there is no bus-space service
    drivertest::FakeIntelGen3Pci::set32(*board.pci.find({0, 0, 0}), reg::kBridgeIfpAddr915, 0);
    CHECK(start_status(board, board.services(), board.graphics()) ==
          "start failed: no chipset flush page (firmware left none, no bus space to make one)");
  }
  {
    FakeIntelGen3Board board(0x2772);
    board.lend_flush_page = false;      // the page exists but cannot be mapped
    CHECK(start_status(board, board.services(), board.graphics()) ==
          "start failed: no chipset flush page (firmware left none, no bus space to make one)");
  }
  {
    FakeIntelGen3Board board(0x2592);
    board.mmio.define(reg::kRingCtl).read_only();   // VALID never sets
    CHECK(start_status(board, board.services(), board.graphics()) == "start failed: ring did not start");
    CHECK(board.mmio.peek(reg::kIer) == 0 && board.mmio.peek(reg::kImr) == 0xffffffff);   // interrupts left off
  }
  {
    FakeIntelGen3Board board(0x2572);
    board.streamer.execute = false;     // the first request never completes
    CHECK(start_status(board, board.services(), board.graphics()) == "start failed: first request did not complete");
    CHECK(board.mmio.peek(reg::kRingCtl) == 0);
  }
  {
    FakeIntelGen3Board board(0x2562);   // Gen2: GMCH enable does not stick
    drivertest::FakeIntelGen3Pci& pci = board.pci;
    board.pci.after_write = [&pci](drivertest::FakeIntelGen3Pci::Function& f, uint16_t offset, uint32_t value) {
      if (f.info.address.device == 0 && offset == 0x50) drivertest::FakeIntelGen3Pci::set32(f, 0x50, value & ~(uint32_t{reg::kGmchEnable} << 16));
      (void)pci;
    };
    CHECK(start_status(board, board.services(), board.graphics()) == "start failed: GTT enable did not stick");
  }
}

}  // namespace

int main() {
  test_registration();
  test_start_every_chip();
  test_blit_through_ring();
  test_g33_upper_space();
#if !defined(INTEL_GEN3_NO_THREADS)
  test_threads();
#endif
  test_suspend_resume(0x2772);
  test_suspend_resume(0x3582);
  test_suspend_resume(0xa011);
  test_hang_recovery(0x2772);
  test_hang_recovery(0x29c2);
  test_gen2_hang_restarts_ring();
  test_instruction_error_recovers_at_once();
  test_allocation_failures(0x2772);
  test_allocation_failures(0x3577);
  test_allocation_failures(0x29c2);
  test_start_failures();
  if (g_failed) {
    printf("%s: %d checks failed\n", kName, g_failed);
    return 1;
  }
  printf("%s: all checks passed\n", kName);
  return 0;
}
