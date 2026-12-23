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

// Host test of the AMD video unit's VCE encode path (AmdVideoVceEncodeBridge, AmdVideoVceEncodeEngine, AmdVideoUvdCodecDevice's encoders)
// against docs/Hardware/AMD/VideoCodecs.md 1.3, 8.3, 9.1, 10.5, 10.6 and VideoCodecs.EncodeCommands.md part 3:
//
// - the 8.3 VM-mode chips and the 10.5 hw-config chips; the task-packet walk that strips AmdVce3Ring's padding (with truncation and bit flips);
// - the bridge under the existing AmdVce3Ring on the unit's VCE ring in physical mode (IB, the 10.5 checker relocating every buffer, the
//   4 GiB rule, hw config only where allowed, sessions) and in VM mode (IB_VM with VMID 0, VCE 3 and VCE 4), with a model of the engine
//   (FakeAmdVideoVceEngine): tasks word for word, the checker's refusals, a stalled engine (the 2 s job timeout, then AmdVce3Ring's own
//   wait ends at once), a detached ring, malformed ring words, AmdVce3Ring's ring test, the set-up refusals and every out-of-memory, wrap
//   of both rings, two threads;
// - the device: the refusals, a failing and a hanging self-test, and an engine that encodes (a stand-in firmware that codes the input
//   picture with the CPU's H.264 encoder) on Tonga, Bonaire and Kaveri (physical) and on Polaris 10 and Vega 10 (VM): sessions on the engine
//   whose packets decode close to their source, a second session, other codecs and pictures beyond the capability table on the CPU, a
//   checker refusal in the middle of a stream and the new ring after it, disable_encode and shutdown.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdVideoResolver.hpp"
#include "FakeAmdVideoVceEngine.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvdDevice.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVceBridge.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVceEncode.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/Software/H264Encoder.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::FakeAmdVideoVceEngine;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Mode = FakeAmdVideoVceEngine::Mode;

uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// --- 8.3, 10.5

void test_tables() {
  for (Chip c : {Chip::Stoney, Chip::Polaris10, Chip::Polaris11, Chip::Polaris12, Chip::VegaM, Chip::Vega10, Chip::Vega12, Chip::Vega20})
    CHECK(vce_vm_mode(c));
  for (Chip c : {Chip::Tahiti, Chip::Pitcairn, Chip::Bonaire, Chip::Kaveri, Chip::Mullins, Chip::Tonga, Chip::Fiji, Chip::Carrizo, Chip::Raven,
                 Chip::Navi10, Chip::Oland})
    CHECK(!vce_vm_mode(c));
  for (Chip c : {Chip::Kaveri, Chip::Mullins, Chip::Carrizo}) CHECK(vce_hw_config_allowed(c));
  for (Chip c : {Chip::Bonaire, Chip::Kabini, Chip::Tonga, Chip::Fiji, Chip::Stoney, Chip::Polaris10, Chip::Tahiti}) CHECK(!vce_hw_config_allowed(c));
  CHECK(std::string(encode_enable_name(EncodeEnable::Enabled)) == "enabled");
  CHECK(std::string(encode_enable_name(EncodeEnable::EngineFailed)) == "engine failed");
}

void test_packet_dwords() {
  using B = AmdVideoVceEncodeBridge;
  const std::vector<uint32_t> list = {12, 1, 7, 8, 0x02000001, 20, 0x05000005, 0, 0x1000, 1};
  std::vector<uint32_t> padded = list;
  padded.resize(32, 0);
  CHECK_EQ(B::packet_dwords(ArrayView<const uint32_t>(list.data(), list.size())), 10);
  CHECK_EQ(B::packet_dwords(ArrayView<const uint32_t>(padded.data(), padded.size())), 10);
  std::vector<uint32_t> v = padded;
  v[20] = 5;   // a word after the packets that is not padding
  CHECK_EQ(B::packet_dwords(ArrayView<const uint32_t>(v.data(), v.size())), 0);
  for (uint32_t bad : {4u, 6u, 10u, 7u, 0x1000u}) {
    v = padded;
    v[3] = bad;   // the second packet's size: too small, not a multiple of 4, or past the IB
    CHECK_EQ(B::packet_dwords(ArrayView<const uint32_t>(v.data(), v.size())), 0);
  }
  std::vector<uint32_t> zeros(16, 0);
  CHECK_EQ(B::packet_dwords(ArrayView<const uint32_t>(zeros.data(), zeros.size())), 0);
  CHECK_EQ(B::packet_dwords(ArrayView<const uint32_t>()), 0);
  // Truncation: a cut inside a packet is refused, a cut on a packet boundary keeps the packets before it.
  for (size_t n = 0; n <= list.size(); ++n) {
    const uint32_t got = B::packet_dwords(ArrayView<const uint32_t>(list.data(), n));
    CHECK(got == ((n == 3 || n == 5 || n == 10) ? n : 0));
  }
  // Bit flips: never past the IB, and either a refusal or a walk that ends on a packet boundary.
  for (size_t k = 0; k < padded.size(); ++k)
    for (uint32_t bit = 0; bit < 32; ++bit) {
      v = padded;
      v[k] ^= 1u << bit;
      const uint32_t got = B::packet_dwords(ArrayView<const uint32_t>(v.data(), v.size()));
      CHECK(got <= v.size());
      for (size_t z = got; z < v.size(); ++z) CHECK(got == 0 || v[z] == 0);
    }
}

// --- the bench: the unit's VCE ring and a model of the engine behind it

constexpr reg::Reg kRptr{0x100, 0, false}, kWptr{0x101, 0, false};
constexpr uint64_t kVa = 0x8000'0000ull;        // the sessions' buffers, as the IB names them
constexpr uint64_t kDevice = 0x9000'0000ull;    // and where the engine reaches them in physical mode (the relocation)
constexpr uint64_t kWindow = 8ull << 20;

struct Bench {
  drivertest::DmaArena arena{64ull << 20};
  RegisterModel mmio{"mmio", 0x1000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio};
  AmdVideoRing ring;
  AmdVideoRegisterPort port{regs, kRptr, kWptr};
  std::unique_ptr<FakeAmdVideoVceEngine> engine;

  explicit Bench(Mode mode, bool vce4 = false) {
    AmdVideoRingSetup s;
    s.flavor = mode == Mode::Vm ? RingFlavor::VceVm : RingFlavor::Vce;
    s.kind = RingKind::Encode;
    s.vce4 = vce4;
    s.ring_bytes = 4096;
    CHECK(ring.init(arena, s) == RingStatus::Ok);
    ring.attach(&port, nullptr);
    engine = std::make_unique<FakeAmdVideoVceEngine>(mmio, kRptr.dword * 4, mode, ring.contents().data(), ring.dwords());
    mmio.define(kWptr.dword * 4).on_write([this](uint64_t v) { engine->kick(static_cast<uint32_t>(v)); });
  }
};

// Hand-written tasks (EncodeCommands part 3): the buffers inside the window.
constexpr uint64_t kFeedback = kVa + 0x1000, kContext = kVa + 0x10000, kBitstream = kVa + 0x100000, kInput = kVa + 0x200000;

std::vector<uint32_t> session(uint32_t handle) { return {12, 0x00000001, handle}; }
std::vector<uint32_t> create_packet() {
  // enc_use_circular_buffer, profile, level, restriction, width, height, luma pitch, chroma pitch, rows / 8, addrmode, 4 x pre-encode
  return {76, 0x01000001, 0, 66, 40, 0, 64, 48, 256, 256, 6, 0, 0, 0, 0, 0, 0, 0, 0};
}
std::vector<uint32_t> feedback_packet(uint64_t a) { return {20, 0x05000005, hi(a), lo(a), 1}; }
std::vector<uint32_t> encode_packet(uint64_t luma, uint64_t chroma) {
  std::vector<uint32_t> p(84, 0);
  p[0] = 84 * 4;
  p[1] = 0x03000001;
  p[2] = 0x11;
  p[4] = 0x40000;
  p[9] = hi(luma), p[10] = lo(luma), p[11] = hi(chroma), p[12] = lo(chroma);
  p[13] = 48, p[14] = 256, p[15] = 256;
  p[25] = 3, p[26] = 1;   // IDR
  return p;
}
std::vector<uint32_t> cat(std::initializer_list<std::vector<uint32_t>> parts) {
  std::vector<uint32_t> out;
  for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}
std::vector<uint32_t> create_task(uint32_t h) { return cat({session(h), create_packet(), feedback_packet(kFeedback)}); }
std::vector<uint32_t> encode_task(uint32_t h, uint64_t input = kInput) {
  return cat({session(h), {32, 0x00000002, 0, 3, 0, 0, 0, 0}, {16, 0x05000001, hi(kContext), lo(kContext)},
              {20, 0x05000004, hi(kBitstream), lo(kBitstream), 0x40000}, encode_packet(input, input + 256 * 48), feedback_packet(kFeedback)});
}
std::vector<uint32_t> destroy_task(uint32_t h) { return cat({session(h), feedback_packet(kFeedback), {8, 0x02000001}}); }

// The task as the engine should read it: physical mode relocates every buffer from the window's addresses to the engine's.
std::vector<uint32_t> relocated(std::vector<uint32_t> task, bool physical) {
  if (!physical) return task;
  for (size_t i = 0; i < task.size();) {
    const uint32_t len = task[i] / 4, id = task[i + 1];
    auto move = [&](size_t h, size_t l) {
      const uint64_t a = ((uint64_t{task[i + h]} << 32) | task[i + l]) - kVa + kDevice;
      task[i + h] = hi(a), task[i + l] = lo(a);
    };
    if (id == 0x05000001 || id == 0x05000004 || id == 0x05000005) move(2, 3);
    if (id == 0x03000001) move(9, 10), move(11, 12);
    i += len;
  }
  return task;
}

struct Rig {
  Bench bench;
  amd_video_test::FakeAmdVideoResolver resolver;
  AmdVideoVceEncodeBridge bridge{bench.time};
  std::unique_ptr<AmdVce3Ring> vce;
  bool physical;
  uint32_t encoded = 0;

  Rig(Mode mode, bool vce4 = false, bool hw_config = false, uint64_t device = kDevice) : bench(mode, vce4), physical(mode == Mode::Physical) {
    resolver.map(kVa, kWindow, device);
    AmdVideoVceBridgeConfig c;
    c.model = vce4 ? VceModel::Vce40 : VceModel::Vce30;
    c.vm_mode = mode == Mode::Vm;
    c.hw_config_allowed = hw_config;
    c.ring = &bench.ring;
    c.resolver = &resolver;
    CHECK(bridge.init(bench.arena, c) == BridgeStatus::Ok);
    vce = std::make_unique<AmdVce3Ring>(bridge, bridge.clock(), bridge.ring_memory(), 0u, AmdVideoVceEncodeBridge::kRingHarvest);
    bench.engine->memory = [this](uint64_t a, uint64_t bytes) -> uint8_t* {
      const uint64_t base = physical ? kDevice : kVa;
      if (a < base || bytes > kWindow || a - base > kWindow - bytes) return nullptr;
      return resolver.mapping(0).cpu.data() + (a - base);
    };
    bench.engine->on_encode = [this](const FakeAmdVideoVceEngine::Encode& e) -> uint32_t {
      uint8_t* out = bench.engine->engine_view(e.bitstream, 4);
      if (!out) return 0;
      memcpy(out, "\0\0\0\1", 4);
      ++encoded;
      return 4;
    };
  }
  AmdVce3Ring::Result submit(const std::vector<uint32_t>& task) { return vce->submit(ArrayView<const uint32_t>(task.data(), task.size()), 2000); }
};

void test_bridge_jobs(Mode mode, bool vce4) {
  Rig rig(mode, vce4);
  const bool physical = mode == Mode::Physical;
  CHECK(rig.vce->test());   // AmdVce3Ring's ring test: the bridge's register file, nothing of the engine
  CHECK_EQ(rig.bench.engine->jobs, 0);
  const uint32_t h = 0x51;
  CHECK(rig.submit(create_task(h)) == AmdVce3Ring::Result::Ok);
  CHECK_EQ(rig.bridge.live_sessions(), 1);
  CHECK(rig.submit(encode_task(h)) == AmdVce3Ring::Result::Ok);
  CHECK(rig.submit(destroy_task(h)) == AmdVce3Ring::Result::Ok);
  CHECK_EQ(rig.bridge.live_sessions(), 0);
  CHECK_EQ(rig.bridge.jobs_done(), 3);
  CHECK_EQ(rig.bridge.jobs_failed(), 0);
  CHECK_EQ(rig.vce->jobs_completed(), 3);
  CHECK_EQ(rig.bench.engine->jobs, 3);
  CHECK_EQ(rig.bench.engine->fences, 3);
  CHECK_EQ(rig.bench.engine->traps, 3);
  CHECK_EQ(rig.bench.engine->ends, 3);   // VCE appends END to every fence
  CHECK_EQ(rig.bench.engine->unknown, 0);
  CHECK(rig.bench.engine->creates == 1 && rig.bench.engine->encodes == 1 && rig.bench.engine->destroys == 1);
  CHECK_EQ(rig.encoded, 1);
  // Word for word: AmdVce3Ring's NO_OP padding gone, the buffers relocated in physical mode, VMID 0.
  CHECK_EQ(rig.bench.engine->ibs.size(), 3);
  if (rig.bench.engine->ibs.size() == 3) {
    CHECK(rig.bench.engine->ibs[0] == relocated(create_task(h), physical));
    CHECK(rig.bench.engine->ibs[1] == relocated(encode_task(h), physical));
    CHECK(rig.bench.engine->ibs[2] == relocated(destroy_task(h), physical));
  }
  for (uint32_t vmid : rig.bench.engine->ib_vmids) CHECK_EQ(vmid, 0);
  // The firmware's feedback reached the window (where AmdVce3Encoder reads it).
  uint32_t fb[10];
  memcpy(fb, rig.resolver.mapping(0).cpu.data() + (kFeedback - kVa), sizeof(fb));
  CHECK(fb[1] == 1 && fb[4] == 4 && fb[9] == 0);
  // Many more jobs than either ring holds: both wrap.
  CHECK(rig.submit(create_task(h + 1)) == AmdVce3Ring::Result::Ok);
  for (int k = 0; k < 300; ++k) CHECK(rig.submit(encode_task(h + 1)) == AmdVce3Ring::Result::Ok);
  CHECK_EQ(rig.encoded, 301);
  CHECK_EQ(rig.bench.engine->unknown, 0);
  CHECK_EQ(rig.bridge.jobs_failed(), 0);
  CHECK_EQ(rig.bridge.live_sessions(), 1);
}

void test_bridge_refusals() {
  // A task without a session packet first (10.5), in either mode.
  for (Mode mode : {Mode::Physical, Mode::Vm}) {
    Rig rig(mode);
    CHECK(rig.submit(cat({create_packet(), feedback_packet(kFeedback)})) == AmdVce3Ring::Result::TimedOut);
    CHECK(rig.vce->wedged());
    CHECK(rig.bridge.last_failure() == AmdVideoVceEncodeBridge::Failure::CheckRefused && rig.bridge.last_failure_refused());
    CHECK(rig.bridge.last_check_status() == CheckStatus::NoSession);
    CHECK_EQ(rig.bench.engine->jobs, 0);
    CHECK_EQ(rig.bench.time.total_delay_us(), 0);
    CHECK(rig.submit(create_task(1)) == AmdVce3Ring::Result::Wedged);
  }
  // A session that was never created (the handle appears first without a create): its slot is released again.
  for (Mode mode : {Mode::Physical, Mode::Vm}) {
    Rig rig(mode);
    CHECK(rig.submit(encode_task(9)) == AmdVce3Ring::Result::TimedOut);
    CHECK(rig.bridge.last_check_status() == CheckStatus::NotCreated);
    CHECK_EQ(rig.bridge.live_sessions(), 0);
    CHECK_EQ(rig.bench.engine->jobs, 0);
  }
  // A second create of a live session.
  for (Mode mode : {Mode::Physical, Mode::Vm}) {
    Rig rig(mode);
    CHECK(rig.submit(create_task(4)) == AmdVce3Ring::Result::Ok);
    CHECK(rig.submit(create_task(4)) == AmdVce3Ring::Result::TimedOut);
    CHECK(rig.bridge.last_check_status() == CheckStatus::HandleInUse);
    CHECK_EQ(rig.bench.engine->jobs, 1);
  }
  // Physical mode: an input picture outside the work memory.
  {
    Rig rig(Mode::Physical);
    CHECK(rig.submit(create_task(2)) == AmdVce3Ring::Result::Ok);
    CHECK(rig.submit(encode_task(2, kVa + kWindow)) == AmdVce3Ring::Result::TimedOut);
    CHECK(rig.bridge.last_check_status() == CheckStatus::Unmapped);
    CHECK_EQ(rig.bench.engine->jobs, 1);
  }
  // VM mode does not relocate: the same task goes to the engine untouched (the engine's own VM decides).
  {
    Rig rig(Mode::Vm);
    CHECK(rig.submit(create_task(2)) == AmdVce3Ring::Result::Ok);
    rig.bench.engine->memory = [](uint64_t, uint64_t) -> uint8_t* { return nullptr; };
    rig.bench.engine->on_encode = nullptr;
    CHECK(rig.submit(encode_task(2, kVa + kWindow)) == AmdVce3Ring::Result::Ok);
    CHECK_EQ(rig.bench.engine->jobs, 2);
  }
  // Physical mode, VCE before 4.0: a buffer the engine would reach above 4 GiB (9.1).
  {
    Rig rig(Mode::Physical, false, false, 0x1'0000'0000ull);
    CHECK(rig.submit(create_task(3)) == AmdVce3Ring::Result::TimedOut);
    CHECK(rig.bridge.last_check_status() == CheckStatus::Segment);
    CHECK_EQ(rig.bench.engine->jobs, 0);
  }
  // Packet 0x0500000c: only on Kaveri, Mullins and Carrizo.
  for (bool allowed : {false, true}) {
    Rig rig(Mode::Physical, false, allowed);
    CHECK(rig.submit(cat({create_task(6), {12, 0x0500000c, 0}})) == (allowed ? AmdVce3Ring::Result::Ok : AmdVce3Ring::Result::TimedOut));
    if (!allowed) CHECK(rig.bridge.last_check_status() == CheckStatus::BadCommand);
    CHECK_EQ(rig.bench.engine->jobs, allowed ? 1 : 0);
  }
  // An unknown packet id.
  {
    Rig rig(Mode::Physical);
    CHECK(rig.submit(cat({create_task(6), {12, 0x07000001, 0}})) == AmdVce3Ring::Result::TimedOut);
    CHECK(rig.bridge.last_check_status() == CheckStatus::BadCommand);
  }
  // An IB that is not a packet list: a packet of 6 bytes; words after the packets that are not padding.
  for (int k = 0; k < 2; ++k) {
    Rig rig(Mode::Vm);
    std::vector<uint32_t> t = create_task(1);
    if (k == 0) t[3] = 6;
    else t.insert(t.end(), {0, 0, 7});
    CHECK(rig.submit(t) == AmdVce3Ring::Result::TimedOut);
    CHECK(rig.bridge.last_failure() == AmdVideoVceEncodeBridge::Failure::IbRefused);
    CHECK_EQ(rig.bench.engine->jobs, 0);
    CHECK_EQ(rig.bridge.live_sessions(), 0);
  }
}

void test_bridge_failures() {
  // A stalled engine: the bridge waits the job timeout through the ITimeSource, AmdVce3Ring's own wait then ends at once.
  {
    Rig rig(Mode::Vm);
    rig.bench.engine->stalled = true;
    std::vector<uint64_t> clock;
    clock.push_back(rig.bridge.clock().now_us());
    CHECK(rig.submit(create_task(1)) == AmdVce3Ring::Result::TimedOut);
    CHECK(rig.vce->wedged() && !rig.bridge.last_failure_refused());
    CHECK(rig.bridge.last_failure() == AmdVideoVceEncodeBridge::Failure::Timeout);
    const uint64_t waited = rig.bench.time.total_delay_us();
    CHECK(waited >= AmdVideoRing::kJobTimeoutUs && waited < AmdVideoRing::kJobTimeoutUs + 1000);
    CHECK_EQ(rig.bench.ring.outstanding(), 1);
    for (int k = 0; k < 5; ++k) {
      const uint64_t now = rig.bridge.clock().now_us();
      CHECK(now >= clock.back());
      clock.push_back(now);
    }
    rig.bench.engine->stalled = false;
    (void)rig.bench.ring.abandon_all();
    rig.bridge.release_sessions();
    AmdVce3Ring again(rig.bridge, rig.bridge.clock(), rig.bridge.ring_memory(), 0u, AmdVideoVceEncodeBridge::kRingHarvest);
    const std::vector<uint32_t> t = create_task(1);
    CHECK(again.submit(ArrayView<const uint32_t>(t.data(), t.size()), 2000) == AmdVce3Ring::Result::Ok);
    CHECK_EQ(rig.bridge.jobs_done(), 1);
  }
  // A detached ring: refused at once.
  {
    Rig rig(Mode::Physical);
    rig.bench.ring.detach();
    CHECK(rig.submit(create_task(1)) == AmdVce3Ring::Result::TimedOut);
    CHECK(rig.bridge.last_failure() == AmdVideoVceEncodeBridge::Failure::SubmitRefused);
    CHECK(rig.bridge.last_ring_status() == RingStatus::NotReady);
    CHECK_EQ(rig.bench.time.total_delay_us(), 0);
  }
  // Ring words that are not AmdVce3Ring's framing: refused, and consumed.
  {
    Rig rig(Mode::Vm);
    const AmdVce3Ring::Memory& m = rig.bridge.ring_memory();
    auto run = [&](std::vector<uint32_t> words) {
      const uint32_t at = rig.bridge.read(AmdVideoVceEncodeBridge::kRptrRegister);
      for (size_t k = 0; k < words.size(); ++k) m.ring.write32(((at + k) % AmdVideoVceEncodeBridge::kRingDwords) * 4, words[k]);
      rig.bridge.write(AmdVideoVceEncodeBridge::kWptrRegister, static_cast<uint32_t>((at + words.size()) % AmdVideoVceEncodeBridge::kRingDwords));
    };
    const uint64_t ib = m.ib_gpu_address, fa = m.fence_gpu_address;
    const std::vector<uint32_t> t = create_task(1);
    for (size_t k = 0; k < t.size(); ++k) m.ib.write32(k * 4, t[k]);
    run({0x1234});                                                                       // an unknown command
    CHECK(rig.bridge.last_failure() == AmdVideoVceEncodeBridge::Failure::RingMalformed);
    CHECK_EQ(rig.bridge.read(AmdVideoVceEncodeBridge::kRptrRegister), 1);
    run({3, lo(fa), hi(fa), 1, 4, 1});                                                   // a fence without an IB
    CHECK_EQ(rig.bridge.jobs_failed(), 2);
    run({0x102, 0, 0x1000, 0, 16, 3, lo(fa), hi(fa), 1, 4, 1});                          // an IB that is not the bridge's
    CHECK_EQ(rig.bridge.jobs_failed(), 3);
    run({0x102, 2, lo(ib), hi(ib), 16, 3, lo(fa), hi(fa), 1, 4, 1});                     // a VMID other than 0
    CHECK_EQ(rig.bridge.jobs_failed(), 4);
    run({0x102, 0, lo(ib), hi(ib), 16, 3, lo(fa) + 64, hi(fa), 1, 4, 1});                // a fence elsewhere
    CHECK_EQ(rig.bridge.jobs_failed(), 5);
    run({0x102, 0, lo(ib), hi(ib), 0, 3, lo(fa), hi(fa), 1, 4, 1});                      // an empty IB
    CHECK_EQ(rig.bridge.jobs_failed(), 6);
    run({0x102, 0, lo(ib), hi(ib), 16, 0x102, 0, lo(ib), hi(ib), 16, 3, lo(fa), hi(fa), 1, 4, 1});   // two IBs
    CHECK_EQ(rig.bridge.jobs_failed(), 7);
    run({0x102, 0, lo(ib), hi(ib), 16, 3, lo(fa), hi(fa), 1, 4});                        // no END
    CHECK_EQ(rig.bridge.jobs_failed(), 8);
    run({0, 0, 0});                                                                      // padding alone
    CHECK_EQ(rig.bridge.jobs_failed(), 9);
    run({3, lo(fa)});                                                                    // arguments past the write pointer
    CHECK_EQ(rig.bridge.jobs_failed(), 10);
    run({1});                                                                            // END alone: the ring test, nothing for the engine
    CHECK_EQ(rig.bridge.jobs_failed(), 10);
    rig.bridge.write(0x1234, 5);                                                         // other registers: nothing
    CHECK_EQ(rig.bridge.read(0x1234), 0);
    CHECK_EQ(rig.bridge.jobs_failed(), 10);
    CHECK_EQ(rig.bench.engine->jobs, 0);
    run({0x102, 0, lo(ib), hi(ib), static_cast<uint32_t>(t.size()), 3, lo(fa), hi(fa), 77, 4, 1, 0, 0});   // and a proper job runs
    CHECK_EQ(rig.bench.engine->jobs, 1);
    CHECK_EQ(m.fence.read32(0), 77);
    CHECK_EQ(rig.bridge.jobs_done(), 1);
  }
  // Set-up refusals and out of memory.
  {
    Bench b(Mode::Physical);
    amd_video_test::FakeAmdVideoResolver resolver;
    AmdVideoVceEncodeBridge bridge(b.time);
    AmdVideoVceBridgeConfig c;
    c.model = VceModel::Vce30;
    c.resolver = &resolver;
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);   // no ring
    c.ring = &b.ring;
    c.model = VceModel::None;
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);
    c.model = VceModel::Vce40;                                   // VCE 4 runs in VM mode only
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);
    c.model = VceModel::Vce30;
    c.vm_mode = true;                                            // a physical-mode ring for a VM-mode bridge
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);
    c.vm_mode = false;
    c.resolver = nullptr;                                        // physical mode needs the buffers
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);
    c.resolver = &resolver;
    c.job_timeout_us = 0;
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);
    c.job_timeout_us = AmdVideoRing::kJobTimeoutUs;
    const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
    for (uint32_t k = 0; k < 5; ++k) {
      b.arena.fail_after(k, false);
      CHECK(bridge.init(b.arena, c) == BridgeStatus::NoMemory);
      b.arena.clear_failures();
      CHECK_EQ(b.arena.live_device_allocations(), device_before);
      CHECK_EQ(b.arena.live_heap_allocations(), heap_before);
    }
    CHECK(bridge.init(b.arena, c) == BridgeStatus::Ok);
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);   // once
    // VM mode on VCE 1.0 / 2.0 (8.3: they have none).
    Bench vm(Mode::Vm);
    for (VceModel m : {VceModel::Vce10, VceModel::Vce20}) {
      AmdVideoVceEncodeBridge other(vm.time);
      AmdVideoVceBridgeConfig v;
      v.model = m;
      v.vm_mode = true;
      v.ring = &vm.ring;
      CHECK(other.init(vm.arena, v) == BridgeStatus::BadConfig);
    }
    // A ring of another kind or flavor.
    for (RingFlavor f : {RingFlavor::UvdEncode, RingFlavor::VcnEncode, RingFlavor::Vce}) {
      AmdVideoRing ring;
      AmdVideoRingSetup s;
      s.flavor = f;
      s.kind = f == RingFlavor::Vce ? RingKind::Unified : RingKind::Encode;
      CHECK(ring.init(b.arena, s) == RingStatus::Ok);
      AmdVideoVceEncodeBridge other(b.time);
      c.ring = &ring;
      CHECK(other.init(b.arena, c) == BridgeStatus::BadConfig);
    }
    // An uninitialised bridge ignores the write pointer.
    AmdVideoVceEncodeBridge idle(b.time);
    idle.write(AmdVideoVceEncodeBridge::kWptrRegister, 16);
    CHECK_EQ(idle.read(AmdVideoVceEncodeBridge::kRptrRegister), 0);
    CHECK_EQ(idle.live_sessions(), 0);
    idle.release_sessions();
  }
}

// Two threads with an AmdVce3Ring each on two bridges of the same unit ring: the ring's lock keeps the jobs apart.
void test_bridge_threads() {
  Bench b(Mode::Vm);
  AmdVideoVceEncodeBridge first(b.time), second(b.time);
  AmdVideoVceBridgeConfig c;
  c.model = VceModel::Vce30;
  c.vm_mode = true;
  c.ring = &b.ring;
  CHECK(first.init(b.arena, c) == BridgeStatus::Ok && second.init(b.arena, c) == BridgeStatus::Ok);
  AmdVce3Ring r1(first, first.clock(), first.ring_memory(), 0u, AmdVideoVceEncodeBridge::kRingHarvest);
  AmdVce3Ring r2(second, second.clock(), second.ring_memory(), 0u, AmdVideoVceEncodeBridge::kRingHarvest);
  std::atomic<int> bad{0};
  auto work = [&](AmdVce3Ring* r, uint32_t handle) {
    const std::vector<uint32_t> create = create_task(handle), task = destroy_task(handle);
    for (int k = 0; k < 200; ++k) {
      if (r->submit(ArrayView<const uint32_t>(create.data(), create.size()), 2000) != AmdVce3Ring::Result::Ok) ++bad;
      if (r->submit(ArrayView<const uint32_t>(task.data(), task.size()), 2000) != AmdVce3Ring::Result::Ok) ++bad;
    }
  };
  std::thread t1(work, &r1, 1u), t2(work, &r2, 2u);
  t1.join();
  t2.join();
  CHECK_EQ(bad.load(), 0);
  CHECK_EQ(first.jobs_done() + second.jobs_done(), 800);
  CHECK_EQ(b.engine->fences, 800);
  CHECK_EQ(b.engine->creates, 400);
  CHECK_EQ(b.engine->unknown, 0);
  CHECK(first.live_sessions() == 0 && second.live_sessions() == 0);
}

// --- the device

constexpr uint64_t kGpuBase = 0x8000'0000ull, kPhysicalBase = 0xE000'0000ull;

struct FakeMapper final : IRegisterMapper {
  uint8_t* host = nullptr;
  uint64_t physical_base = 0, size = 0;
  bool map_registers(uint64_t physical, uint64_t length, MmioRegion* region) override {
    if (physical < physical_base || length > size || physical - physical_base > size - length) return false;
    *region = MmioRegion(reinterpret_cast<uint64_t>(host + (physical - physical_base)), length);
    return true;
  }
};

// The engine around the device: the work memory and the unit's VCE ring of the chip, and a stand-in for the firmware that codes each input
// picture (limited-range NV12 at the encode packet's addresses and pitch) as an H.264 picture with the CPU's encoder, one encoder per
// session handle, and writes the access unit into the bitstream buffer.
struct DeviceRig {
  static constexpr uint64_t kArena = 32ull << 20;
  Bench bench;
  std::vector<uint8_t> arena;
  FakeMapper mapper;
  drivertest::DmaArena heap{8ull << 20};
  std::map<uint32_t, std::unique_ptr<H264Encoder>> encoders;
  bool write_bitstream = true;
  int problems = 0;

  DeviceRig(Mode mode, bool vce4 = false) : bench(mode, vce4), arena(kArena) {
    mapper.host = arena.data();
    mapper.physical_base = kPhysicalBase;
    mapper.size = arena.size();
    bench.engine->memory = [this](uint64_t a, uint64_t bytes) -> uint8_t* {
      if (a < kGpuBase || bytes > arena.size() || a - kGpuBase > arena.size() - bytes) return nullptr;
      return arena.data() + (a - kGpuBase);
    };
    bench.engine->on_encode = [this](const FakeAmdVideoVceEngine::Encode& e) { return encode(e); };
  }
  AmdVideoVceEncodeConfig config(Chip chip) {
    AmdVideoVceEncodeConfig c;
    c.chip = chip;
    c.ring = &bench.ring;
    c.mapper = &mapper;
    c.work_gpu = kGpuBase;
    c.work_physical = kPhysicalBase;
    c.work_bytes = arena.size();
    return c;
  }
  uint32_t encode(const FakeAmdVideoVceEngine::Encode& e) {
    if (!write_bitstream) return 0;
    const uint32_t w = e.width, h = e.height;
    const uint8_t* luma = bench.engine->engine_view(e.luma, uint64_t{e.luma_pitch} * h);
    const uint8_t* chroma = bench.engine->engine_view(e.chroma, uint64_t{e.chroma_pitch} * h / 2);
    if (!luma || !chroma || e.luma_pitch < w || e.rows < h) { ++problems; return 0; }
    auto& enc = encoders[e.handle];
    if (!enc) {
      enc = std::make_unique<H264Encoder>(heap);
      if (!enc->configure(w, h, 30, 1, 90, 1)) { ++problems; return 0; }
    }
    // Limited-range NV12 back to the full-range I420 the CPU encoder takes.
    VideoFrameBuffer frame(heap);
    if (!frame.allocate({w, h, PixelFormat::I420})) { ++problems; return 0; }
    ByteView y = frame.plane(0), u = frame.plane(1), v = frame.plane(2);
    auto full_y = [](int32_t s) { const int32_t f = ((s - 16) * 255 + 109) / 219; return static_cast<uint8_t>(f < 0 ? 0 : f > 255 ? 255 : f); };
    auto full_c = [](int32_t s) { const int32_t f = 128 + ((s - 128) * 255) / 224; return static_cast<uint8_t>(f < 0 ? 0 : f > 255 ? 255 : f); };
    for (uint32_t r = 0; r < h; ++r)
      for (uint32_t c = 0; c < w; ++c) y[uint64_t{r} * w + c] = full_y(luma[uint64_t{r} * e.luma_pitch + c]);
    for (uint32_t r = 0; r < h / 2; ++r)
      for (uint32_t c = 0; c < w / 2; ++c) {
        u[uint64_t{r} * (w / 2) + c] = full_c(chroma[uint64_t{r} * e.chroma_pitch + 2 * c]);
        v[uint64_t{r} * (w / 2) + c] = full_c(chroma[uint64_t{r} * e.chroma_pitch + 2 * c + 1]);
      }
    ByteBuffer out(heap);
    bool key = false;
    if (!enc->encode(frame.frame(0, true), true, &out, &key) || out.size() == 0 || out.size() > e.bitstream_bytes) { ++problems; return 0; }
    uint8_t* bs = bench.engine->engine_view(e.bitstream, out.size());
    if (!bs) { ++problems; return 0; }
    memcpy(bs, out.view().data(), out.size());
    return static_cast<uint32_t>(out.size());
  }
};

EncoderConfig h264(uint32_t w = 64, uint32_t h = 48) {
  EncoderConfig c;
  c.codec = VideoCodec::H264;
  c.width = w;
  c.height = h;
  c.input = PixelFormat::I420;
  c.quality = 80;
  c.keyframe_interval = 3;
  return c;
}

void paint(VideoFrameBuffer& f, uint32_t w, uint32_t h, uint32_t k) {
  ByteView y = f.plane(0), u = f.plane(1), v = f.plane(2);
  for (uint32_t r = 0; r < h; ++r)
    for (uint32_t c = 0; c < w; ++c) y[uint64_t{r} * w + c] = static_cast<uint8_t>(30 + ((c + k * 3) * 3 + r * 2) % 190);
  for (uint32_t r = 0; r < h / 2; ++r)
    for (uint32_t c = 0; c < w / 2; ++c) {
      u[uint64_t{r} * (w / 2) + c] = static_cast<uint8_t>(110 + c);
      v[uint64_t{r} * (w / 2) + c] = static_cast<uint8_t>(140 - r);
    }
}

uint64_t mse(const VideoFrame& a, const VideoFrame& b, uint32_t w, uint32_t h) {
  uint64_t sum = 0;
  for (uint32_t r = 0; r < h; ++r)
    for (uint32_t c = 0; c < w; ++c) {
      const int32_t s = a.plane[0][uint64_t{r} * a.stride[0] + c];
      const int32_t want = b.limited_range ? 16 + (s * 219 + 127) / 255 : s;
      const int32_t d = want - int32_t{b.plane[0][uint64_t{r} * b.stride[0] + c]};
      sum += static_cast<uint64_t>(d * d);
    }
  return sum / (uint64_t{w} * h);
}

// Encodes `count` pictures through `session` and decodes them on the CPU: the number of pictures that came back close to their source.
uint32_t round_trip(drivertest::DmaArena& heap, IVideoEncoder& session, uint32_t count, uint32_t w = 64, uint32_t h = 48) {
  VideoFrameBuffer source(heap);
  if (!source.allocate({w, h, PixelFormat::I420})) return 0;
  H264Decoder decoder(heap);
  uint32_t good = 0;
  for (uint32_t k = 0; k < count; ++k) {
    paint(source, w, h, k);
    if (session.submit(source.frame(int64_t{k} * 1000, true)) != SubmitResult::Accepted) continue;
    VideoPacket p;
    if (!session.receive(&p) || p.data.size() == 0 || !decoder.decode(p.data, p.pts_us)) continue;
    VideoFrame out;
    if (!decoder.receive(&out)) {
      decoder.flush();
      if (!decoder.receive(&out)) continue;
    }
    good += mse(source.frame(0, true), out, w, h) <= 40 ? 1 : 0;
  }
  return good;
}

void test_device_refusals() {
  DeviceRig rig(Mode::Physical);
  AmdVideoUvdCodecDevice device(rig.bench.arena, rig.bench.time);
  CHECK_EQ(device.info().accelerated_encode_codecs, 0);
  CHECK(static_cast<bool>(device.create_encoder(h264())));   // on the CPU
  CHECK_EQ(rig.bench.engine->jobs, 0);
  for (Chip chip : {Chip::Raven, Chip::Oland, Chip::Hainan, Chip::Navi10, Chip::Count}) CHECK(device.enable_encode(rig.config(chip)) == EncodeEnable::BadConfig);
  AmdVideoVceEncodeConfig c = rig.config(Chip::Tonga);
  c.ring = nullptr;
  CHECK(device.enable_encode(c) == EncodeEnable::BadConfig);
  c = rig.config(Chip::Tonga);
  c.mapper = nullptr;
  CHECK(device.enable_encode(c) == EncodeEnable::BadConfig);
  c = rig.config(Chip::Tonga);
  c.work_gpu += 1;
  CHECK(device.enable_encode(c) == EncodeEnable::BadConfig);
  c = rig.config(Chip::Tonga);                    // physical mode: the window must be mappable as a whole
  c.work_bytes = rig.arena.size() * 2;
  CHECK(device.enable_encode(c) == EncodeEnable::BadConfig);
  CHECK(device.enable_encode(rig.config(Chip::Polaris10)) == EncodeEnable::BadConfig);   // a VM-mode chip on a physical-mode ring
  for (uint32_t k = 0; k < 3; ++k) {
    rig.bench.arena.fail_after(k, false);
    const EncodeEnable r = device.enable_encode(rig.config(Chip::Tonga));
    rig.bench.arena.clear_failures();
    CHECK(r == EncodeEnable::NoMemory);
  }
  CHECK(!device.encode_engine().running() && device.encode_engine().bridge() == nullptr);
  CHECK_EQ(device.info().accelerated_encode_codecs, 0);
  CHECK(strstr(device.engine_summary(), "VCE 3.0") != nullptr);
  CHECK_EQ(rig.bench.engine->jobs, 0);
}

void test_device_failing_engine(Chip chip, Mode mode, bool hangs) {
  DeviceRig rig(mode);
  rig.write_bitstream = false;
  rig.bench.engine->stalled = hangs;
  AmdVideoUvdCodecDevice device(rig.bench.arena, rig.bench.time);
  const EncodeEnable result = device.enable_encode(rig.config(chip));
  CHECK(result == (hangs ? EncodeEnable::EngineFailed : EncodeEnable::TestFailed));
  CHECK_EQ(device.info().accelerated_encode_codecs, 0);
  CHECK(!device.encode_engine().ready() && !device.encode_engine().running());
  CHECK(strstr(device.engine_summary(), "CPU") != nullptr);
  if (hangs) {
    CHECK(rig.bench.time.total_delay_us() >= AmdVideoRing::kJobTimeoutUs);
    CHECK(rig.bench.time.total_delay_us() < 2 * AmdVideoRing::kJobTimeoutUs);
  } else {
    CHECK(rig.bench.engine->creates == 1 && rig.bench.engine->encodes == 1 && rig.bench.engine->destroys == 1);
  }
  CHECK_EQ(rig.problems, 0);
  const int jobs = static_cast<int>(rig.bench.engine->jobs);
  CHECK(static_cast<bool>(device.create_encoder(h264())));   // on the CPU
  CHECK_EQ(rig.bench.engine->jobs, static_cast<uint32_t>(jobs));
}

void test_device_encodes(Chip chip, Mode mode, bool vce4 = false) {
  DeviceRig rig(mode, vce4);
  const bool physical = mode == Mode::Physical;
  AmdVideoUvdCodecDevice device(rig.bench.arena, rig.bench.time);
  const AmdVideoVceEncodeConfig c = rig.config(chip);
  const EncodeEnable enabled = device.enable_encode(c);
  CHECK(enabled == EncodeEnable::Enabled);
  if (enabled != EncodeEnable::Enabled && device.encode_engine().bridge()) {
    printf("  bridge: failure %u, check %s\n", unsigned(device.encode_engine().bridge()->last_failure()),
           check_status_name(device.encode_engine().bridge()->last_check_status()));
  }
  CHECK_EQ(rig.problems, 0);
  CHECK_EQ(rig.bench.engine->unknown, 0);
  CHECK(device.encode_engine().ready() && device.encode_engine().running());
  CHECK_EQ(device.info().accelerated_encode_codecs, codec_mask(VideoCodec::H264));
  CHECK(strstr(device.engine_summary(), "H.264 encode on the engine") != nullptr);
  // The self-test: one session, three pictures, closed again.
  CHECK(rig.bench.engine->creates == 1 && rig.bench.engine->encodes == 3 && rig.bench.engine->destroys == 1);
  CHECK_EQ(device.encode_engine().bridge()->jobs_failed(), 0);
  CHECK_EQ(device.encode_engine().bridge()->live_sessions(), 0);
  for (uint32_t vmid : rig.bench.engine->ib_vmids) CHECK_EQ(vmid, 0);

  // A session on the engine: six pictures (two groups of three), each decoding close to its source.
  UniquePointer<IVideoEncoder> session = device.create_encoder(h264());
  CHECK(static_cast<bool>(session) && device.encode_engine().open_sessions() == 1);
  const int encodes = rig.bench.engine->encodes;
  UniquePointer<IVideoEncoder> second = device.create_encoder(h264());   // the engine is taken: on the CPU
  CHECK(static_cast<bool>(second) && device.encode_engine().open_sessions() == 1);
  CHECK_EQ(round_trip(rig.heap, *session, 6), 6);
  CHECK_EQ(rig.bench.engine->encodes, encodes + 6);
  CHECK_EQ(session->statistics().packets, 6);
  CHECK_EQ(round_trip(rig.heap, *second, 2), 2);
  CHECK_EQ(rig.bench.engine->encodes, encodes + 6);
  CHECK_EQ(device.encode_engine().bridge()->live_sessions(), 1);
  session.reset();
  second.reset();
  CHECK_EQ(device.encode_engine().open_sessions(), 0);
  CHECK_EQ(device.encode_engine().bridge()->live_sessions(), 0);
  // Other codecs and pictures beyond the capability table: on the CPU.
  EncoderConfig mjpeg = h264();
  mjpeg.codec = VideoCodec::Mjpeg;
  CHECK(static_cast<bool>(device.create_encoder(mjpeg)) && device.encode_engine().open_sessions() == 0);
  const int creates = rig.bench.engine->creates;
  (void)device.create_encoder(h264(8192, 64));
  CHECK(device.encode_engine().open_sessions() == 0 && rig.bench.engine->creates == creates);
  CHECK_EQ(rig.problems, 0);
  CHECK_EQ(rig.bench.engine->unknown, 0);

  if (physical) {
    // A task the checker refuses in the middle of a stream (the session's handle taken out of the checker's table, as if it had never been
    // created): the session's ring is wedged, its pictures fail, nothing reaches the engine; while it is open new sessions go to the CPU;
    // once it is closed the next one gets a new ring and runs on the engine again.
    AmdVideoVceEncodeBridge* bridge = const_cast<AmdVideoVceEncodeBridge*>(device.encode_engine().bridge());   // the test's hand on the table
    UniquePointer<IVideoEncoder> broken = device.create_encoder(h264());
    CHECK(static_cast<bool>(broken));
    CHECK_EQ(round_trip(rig.heap, *broken, 1), 1);
    bridge->release_sessions();
    const int before = rig.bench.engine->encodes;
    CHECK_EQ(round_trip(rig.heap, *broken, 2), 0);
    CHECK(bridge->last_failure() == AmdVideoVceEncodeBridge::Failure::CheckRefused && bridge->last_failure_refused());
    CHECK(bridge->last_check_status() == CheckStatus::NotCreated);
    CHECK_EQ(rig.bench.engine->encodes, before);
    CHECK(!device.encode_engine().running());
    UniquePointer<IVideoEncoder> cpu = device.create_encoder(h264());
    CHECK(static_cast<bool>(cpu) && device.encode_engine().open_sessions() == 1);
    cpu.reset();
    broken.reset();
    CHECK_EQ(device.encode_engine().open_sessions(), 0);
    UniquePointer<IVideoEncoder> again = device.create_encoder(h264());
    CHECK(static_cast<bool>(again) && device.encode_engine().running() && device.encode_engine().open_sessions() == 1);
    CHECK_EQ(round_trip(rig.heap, *again, 3), 3);
    CHECK_EQ(rig.bench.engine->encodes, before + 3);
    again.reset();
    CHECK_EQ(bridge->live_sessions(), 0);
    CHECK_EQ(rig.problems, 0);
  }

  device.disable_encode();
  CHECK(!device.encode_engine().ready() && device.info().accelerated_encode_codecs == 0);
  CHECK(strstr(device.engine_summary(), "given up") != nullptr);
  const int after = rig.bench.engine->creates;
  CHECK(static_cast<bool>(device.create_encoder(h264())));
  CHECK_EQ(rig.bench.engine->creates, after);
  CHECK(device.enable_encode(c) == EncodeEnable::Enabled);
  CHECK_EQ(device.info().accelerated_encode_codecs, codec_mask(VideoCodec::H264));
  device.shutdown();
  CHECK(!device.encode_engine().ready() && device.info().accelerated_encode_codecs == 0);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_tables();
  test_packet_dwords();
  test_bridge_jobs(Mode::Physical, false);
  test_bridge_jobs(Mode::Vm, false);
  test_bridge_jobs(Mode::Vm, true);
  test_bridge_refusals();
  test_bridge_failures();
  test_bridge_threads();
  test_device_refusals();
  test_device_failing_engine(Chip::Tonga, Mode::Physical, false);
  test_device_failing_engine(Chip::Polaris10, Mode::Vm, true);
  test_device_encodes(Chip::Tonga, Mode::Physical);
  test_device_encodes(Chip::Bonaire, Mode::Physical);
  test_device_encodes(Chip::Kaveri, Mode::Physical);
  test_device_encodes(Chip::Polaris10, Mode::Vm);
  test_device_encodes(Chip::Vega10, Mode::Vm, true);
  if (g_failed) {
    printf("AmdVideoVceEncodeTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("AmdVideoVceEncodeTest: all passed\n");
  return 0;
}
