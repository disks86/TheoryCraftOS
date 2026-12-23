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

// Host test of the AMD video unit's UVD decode path (AmdVideoUvdDecodeBridge, AmdVideoUvdCodecDevice) against
// docs/Hardware/AMD/VideoCodecs.md 1.3, 10.2, 10.4, 11 and 18 item 11:
//
// - the 10.4 IB numbers of every UVD version and the VM-mode chips;
// - the bridge under the existing AmdUvd6Ring on the unit's AmdVideoRing of UVD 3.1, 4.2, 5.0, 6.x (physical mode, through the 10.4
//   checker) and of Polaris UVD 6.3 and UVD 7 (VM mode), with a model of the engine (FakeAmdVideoDecodeEngine): create, decode and
//   destroy jobs word for word in the engine's numbers, the session context left out in physical mode, the checker's refusals (unknown
//   handle, unmapped buffer, the 256 MB segment rule, VCN-only commands), a stalled engine (the 2 s job timeout, then AmdUvd6Ring's own
//   wait ends at once and the ring is wedged), a detached ring, a malformed ring, AmdUvd6Ring's ring test, the set-up refusals and every
//   out-of-memory, a monotonic clock, two threads;
// - the device: the refusals, a failing and a hanging H.264 self-test, and an engine that decodes (a stand-in firmware that writes the CPU
//   decoder's pictures into the target the ruvd_msg names) on Tonga, Fiji and Bonaire (physical) and on Polaris 10 and Vega 10 (VM): H.264
//   on the engine and the other codecs (whose tests the stand-in fails) on the CPU, a session decoding a whole stream through the engine,
//   a second session on the CPU while the first holds the engine, disable_decode, the checker's session table empty afterwards.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <map>
#include <memory>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdVideoDecodeEngine.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnSelfTest.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvdBridge.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvdDevice.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::FakeAmdVideoDecodeEngine;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Form = FakeAmdVideoDecodeEngine::Form;

uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
uint32_t word(const uint8_t* p, uint64_t offset) { uint32_t v; memcpy(&v, p + offset, 4); return v; }
void put(uint8_t* p, uint64_t offset, uint32_t v) { memcpy(p + offset, &v, 4); }

// --- 10.4

void test_ib_regs() {
  DecodeIbRegs r;
  for (UvdModel m : {UvdModel::Uvd31, UvdModel::Uvd42, UvdModel::Uvd50, UvdModel::Uvd60}) {
    CHECK(uvd_decode_ib_regs(m, &r));
    CHECK(r.cmd == 0x3BC3 && r.data0 == 0x3BC4 && r.data1 == 0x3BC5 && r.engine_cntl == 0x3BC6 && r.no_op == 0x3BFF && r.data2 == 0);
  }
  CHECK(uvd_decode_ib_regs(UvdModel::Uvd70, &r));
  CHECK(r.cmd == 0x81C3 && r.data0 == 0x81C4 && r.data1 == 0x81C5 && r.engine_cntl == 0x81C6 && r.no_op == 0x81FF && r.data2 == 0);
  CHECK(!uvd_decode_ib_regs(UvdModel::None, &r) && !uvd_decode_ib_regs(UvdModel::Uvd22, &r));
  for (Chip c : {Chip::Polaris10, Chip::Polaris11, Chip::Polaris12, Chip::VegaM, Chip::Vega10, Chip::Vega12, Chip::Vega20}) CHECK(uvd_vm_mode(c));
  for (Chip c : {Chip::Tahiti, Chip::Bonaire, Chip::Kaveri, Chip::Tonga, Chip::Fiji, Chip::Carrizo, Chip::Stoney, Chip::Raven, Chip::Navi10})
    CHECK(!uvd_vm_mode(c));
}

// --- the bench: the unit's decode ring of a UVD version and a model of the engine behind it

constexpr reg::Reg kRptr{0x100, 0, false}, kWptr{0x101, 0, false};
constexpr uint32_t kUvd7Base1 = 0x7E00;
constexpr uint64_t kGpuBase = 0x4'0000'0000ull, kPhysicalBase = 0xE000'0000ull;

struct Bench {
  drivertest::DmaArena arena{64ull << 20};
  RegisterModel mmio{"mmio", 0x1000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio};
  AmdVideoRing ring;
  AmdVideoRegisterPort port{regs, kRptr, kWptr};
  std::unique_ptr<FakeAmdVideoDecodeEngine> engine;

  explicit Bench(UvdModel m) {
    DecodeRingRegs d;
    CHECK(decode_ring_regs(m, kUvd7Base1, &d));
    AmdVideoRingSetup s;
    s.flavor = RingFlavor::Decode;
    s.kind = RingKind::Decode;
    s.decode = d;
    s.ring_bytes = 4096;
    CHECK(ring.init(arena, s) == RingStatus::Ok);
    ring.attach(&port, nullptr);
    const FakeAmdVideoDecodeEngine::RingRegs rr{d.cmd, d.data0, d.data1, d.context_id, d.ib_vmid, d.ib_low, d.ib_high, d.ib_size, d.no_op, 0};
    engine = std::make_unique<FakeAmdVideoDecodeEngine>(mmio, kRptr.dword * 4, m == UvdModel::Uvd70 ? Form::Uvd7 : Form::Uvd, rr,
                                                        ring.contents().data(), ring.dwords());
    mmio.define(kWptr.dword * 4).on_write([this](uint64_t v) { engine->kick(static_cast<uint32_t>(v)); });
  }
};

// Work memory the sessions' buffers live in, as the checker's resolver sees it.
struct Window {
  std::vector<uint8_t> bytes;
  AmdVideoWindowResolver resolver;
  explicit Window(uint64_t size) : bytes(size), resolver(kGpuBase, MmioRegion(reinterpret_cast<uint64_t>(bytes.data()), size)) {}
  uint8_t* at(uint64_t gpu) { return bytes.data() + (gpu - kGpuBase); }
};

// ruvd_msg written out by hand from 10.4 and 11: dword 0 size, 1 type, 2 handle; decode: 4 stream type, 6 width, 7 height, 9 DPB size,
// 28 pitch, 61 (bits 23:16: reference frames - 1).
constexpr uint32_t kMsgBytes = 3556;
void create_message(uint8_t* m, uint32_t handle) {
  memset(m, 0, kMsgBytes);
  put(m, 0, kMsgBytes);
  put(m, 4, 0);
  put(m, 8, handle);
}
void decode_message(uint8_t* m, uint32_t handle, uint32_t dpb) {
  memset(m, 0, kMsgBytes);
  put(m, 0, kMsgBytes);
  put(m, 4, 1);
  put(m, 8, handle);
  put(m, 16, 7);     // H.264 perf
  put(m, 24, 64);
  put(m, 28, 64);
  put(m, 36, dpb);
  put(m, 112, 64);
  put(m, 244, 0);    // one reference
}
void destroy_message(uint8_t* m, uint32_t handle) {
  memset(m, 0, kMsgBytes);
  put(m, 0, kMsgBytes);
  put(m, 4, 2);
  put(m, 8, handle);
}

// The buffers of the sessions (session context first, section 11), all inside the window.
constexpr uint64_t kSessionCtx = kGpuBase + 0x1000, kMessage = kGpuBase + 0x40000, kDpb = kGpuBase + 0x100000, kContext = kGpuBase + 0x200000,
                   kBitstream = kGpuBase + 0x300000, kTarget = kGpuBase + 0x400000, kFeedback = kMessage + 0x1000, kIt = kMessage + 0x1800;
const AmdUvd6Ring::Buffer kCreate[] = {{0x5, kSessionCtx}, {0x0, kMessage}};
const AmdUvd6Ring::Buffer kPicture[] = {{0x5, kSessionCtx}, {0x0, kMessage}, {0x1, kDpb}, {0x206, kContext},
                                        {0x100, kBitstream}, {0x2, kTarget}, {0x3, kFeedback}, {0x204, kIt}};

struct Rig {
  Bench bench;
  Window window{8ull << 20};
  AmdVideoUvdDecodeBridge bridge{bench.time};
  std::unique_ptr<AmdUvd6Ring> uvd;
  std::vector<std::pair<uint32_t, uint64_t>> seen;
  uint32_t starts = 0;
  bool vm;

  Rig(UvdModel m, bool vm_mode, uint64_t vcpu_buffer = kGpuBase) : bench(m), vm(vm_mode) {
    AmdVideoUvdBridgeConfig c;
    c.model = m;
    c.vm_mode = vm_mode;
    c.ring = &bench.ring;
    c.vcpu_buffer = vcpu_buffer;
    c.context_buffer = true;
    c.max_sessions = 40;
    c.resolver = &window.resolver;
    CHECK(bridge.init(bench.arena, c) == BridgeStatus::Ok);
    uvd = std::make_unique<AmdUvd6Ring>(bridge, bridge.clock(), bridge.ring_memory());
    bench.engine->on_buffer = [this](uint32_t cmd, uint64_t a) { seen.emplace_back(cmd, a); };
    bench.engine->on_start = [this] { ++starts; };
  }
  AmdUvd6Ring::Result submit(ArrayView<const AmdUvd6Ring::Buffer> buffers, bool start) { return uvd->submit(buffers, start, 2000); }
};

// The IB the engine should read for `buffers`: the 10.4 form in its numbers, the session context left out in physical mode.
std::vector<uint32_t> expected_ib(Form form, ArrayView<const AmdUvd6Ring::Buffer> buffers, bool start, bool vm) {
  const FakeAmdVideoDecodeEngine::IbRegs r = FakeAmdVideoDecodeEngine::ib_regs(form);
  std::vector<uint32_t> out;
  for (const AmdUvd6Ring::Buffer& b : buffers) {
    if (!vm && b.command == 0x5) continue;
    out.insert(out.end(), {r.data0, lo(b.gpu_address), r.data1, hi(b.gpu_address), r.cmd, b.command << 1});
  }
  if (start) out.insert(out.end(), {r.engine_cntl, 1});
  while (out.size() % 16) out.insert(out.end(), {r.no_op, 0});
  return out;
}

void test_bridge_jobs(UvdModel m, bool vm) {
  Rig rig(m, vm);
  const Form form = m == UvdModel::Uvd70 ? Form::Uvd7 : Form::Uvd;
  const uint32_t handle = 0x1234;
  create_message(rig.window.at(kMessage), handle);
  CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(kCreate), false) == AmdUvd6Ring::Result::Ok);
  CHECK_EQ(rig.bridge.live_sessions(), vm ? 0 : 1);
  decode_message(rig.window.at(kMessage), handle, 1u << 20);
  CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(kPicture), true) == AmdUvd6Ring::Result::Ok);
  destroy_message(rig.window.at(kMessage), handle);
  CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(kCreate), false) == AmdUvd6Ring::Result::Ok);
  CHECK_EQ(rig.bridge.live_sessions(), 0);
  CHECK_EQ(rig.bridge.jobs_done(), 3);
  CHECK_EQ(rig.bridge.jobs_failed(), 0);
  CHECK_EQ(rig.uvd->jobs_completed(), 3);
  CHECK_EQ(rig.bench.engine->jobs, 3);
  CHECK_EQ(rig.bench.engine->fences, 3);
  CHECK_EQ(rig.bench.engine->unknown, 0);
  CHECK_EQ(rig.starts, 1);
  CHECK_EQ(rig.bench.engine->ibs.size(), 3);
  if (rig.bench.engine->ibs.size() == 3) {
    CHECK(rig.bench.engine->ibs[0] == expected_ib(form, ArrayView<const AmdUvd6Ring::Buffer>(kCreate), false, vm));
    CHECK(rig.bench.engine->ibs[1] == expected_ib(form, ArrayView<const AmdUvd6Ring::Buffer>(kPicture), true, vm));
  }
  // The engine saw every buffer, in order; physical mode without the session context, at the same (relocated: identical) addresses.
  std::vector<std::pair<uint32_t, uint64_t>> want;
  for (int pass = 0; pass < 3; ++pass) {
    const AmdUvd6Ring::Buffer* list = pass == 1 ? kPicture : kCreate;
    const size_t n = pass == 1 ? 8 : 2;
    for (size_t k = 0; k < n; ++k)
      if (vm || list[k].command != 0x5) want.emplace_back(list[k].command, list[k].gpu_address);
  }
  CHECK(rig.seen == want);
  // Many more jobs than the ring holds: the CPU ring and the unit's ring both wrap.
  create_message(rig.window.at(kMessage), handle + 1);
  CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(kCreate), false) == AmdUvd6Ring::Result::Ok);
  decode_message(rig.window.at(kMessage), handle + 1, 1u << 20);
  for (int k = 0; k < 300; ++k) CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(kPicture), true) == AmdUvd6Ring::Result::Ok);
  CHECK_EQ(rig.starts, 301);
  CHECK_EQ(rig.bench.engine->unknown, 0);
  CHECK_EQ(rig.bridge.jobs_failed(), 0);
}

void test_bridge_refusals() {
  // Physical mode: a decode for a handle that was never created (10.4: the handle must belong to the same file).
  {
    Rig rig(UvdModel::Uvd60, false);
    decode_message(rig.window.at(kMessage), 77, 1u << 20);
    CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(kPicture), true) == AmdUvd6Ring::Result::TimedOut);
    CHECK(rig.uvd->wedged());
    CHECK(rig.bridge.last_failure() == AmdVideoUvdDecodeBridge::Failure::CheckRefused);
    CHECK(rig.bridge.last_check_status() == CheckStatus::BadHandle);
    CHECK_EQ(rig.bench.engine->jobs, 0);
    CHECK_EQ(rig.bench.time.total_delay_us(), 0);
  }
  // A buffer outside the work memory: unmapped.
  {
    Rig rig(UvdModel::Uvd50, false);
    create_message(rig.window.at(kMessage), 5);
    const AmdUvd6Ring::Buffer far[] = {{0x0, kMessage}, {0x100, kGpuBase + (64ull << 20)}};
    CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(far), false) == AmdUvd6Ring::Result::TimedOut);
    CHECK(rig.bridge.last_check_status() == CheckStatus::Unmapped);
    CHECK_EQ(rig.bench.engine->jobs, 0);
  }
  // UVD 4.2: the message must sit in the VCPU buffer's 256 MB segment.
  {
    Rig rig(UvdModel::Uvd42, false, kGpuBase + (256ull << 20));
    create_message(rig.window.at(kMessage), 5);
    CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(kCreate), false) == AmdUvd6Ring::Result::TimedOut);
    CHECK(rig.bridge.last_check_status() == CheckStatus::Segment);
    CHECK_EQ(rig.bench.engine->jobs, 0);
  }
  // A DPB below the H.264 minimum (10.4: image x refs with the context buffer).
  {
    Rig rig(UvdModel::Uvd31, false);
    create_message(rig.window.at(kMessage), 9);
    CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(kCreate), false) == AmdUvd6Ring::Result::Ok);
    decode_message(rig.window.at(kMessage), 9, 6144 - 1);
    CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(kPicture), true) == AmdUvd6Ring::Result::TimedOut);
    CHECK(rig.bridge.last_check_status() == CheckStatus::BadDpb);
    CHECK_EQ(rig.bench.engine->jobs, 1);
  }
  // VCN-only commands (probability table 4, subsample 0x700), in either mode.
  for (bool vm : {false, true}) {
    Rig rig(UvdModel::Uvd60, vm);
    const AmdUvd6Ring::Buffer vcn_only[] = {{0x0, kMessage}, {0x4, kDpb}};
    create_message(rig.window.at(kMessage), 3);
    CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(vcn_only), false) == AmdUvd6Ring::Result::TimedOut);
    CHECK(rig.bridge.last_failure() == AmdVideoUvdDecodeBridge::Failure::IbRefused);
    CHECK(rig.bridge.last_ib_error() == DecodeIbError::UnknownCommand);
    CHECK_EQ(rig.bench.engine->jobs, 0);
  }
  // No message at all.
  {
    Rig rig(UvdModel::Uvd70, true);
    const AmdUvd6Ring::Buffer none[] = {{0x100, kBitstream}};
    CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(none), true) == AmdUvd6Ring::Result::TimedOut);
    CHECK(rig.bridge.last_ib_error() == DecodeIbError::NoMessage);
  }
}

void test_bridge_failures() {
  // A stalled engine: the bridge waits the job timeout through the ITimeSource, AmdUvd6Ring's own wait then ends at once.
  {
    Rig rig(UvdModel::Uvd70, true);
    rig.bench.engine->stalled = true;
    std::vector<uint64_t> clock;
    clock.push_back(rig.bridge.clock().now_us());
    CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(kCreate), false) == AmdUvd6Ring::Result::TimedOut);
    CHECK(rig.uvd->wedged());
    CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(kCreate), false) == AmdUvd6Ring::Result::Wedged);
    CHECK(rig.bridge.last_failure() == AmdVideoUvdDecodeBridge::Failure::Timeout);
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
    AmdUvd6Ring again(rig.bridge, rig.bridge.clock(), rig.bridge.ring_memory());
    CHECK(again.submit(ArrayView<const AmdUvd6Ring::Buffer>(kCreate), false, 2000) == AmdUvd6Ring::Result::Ok);
    CHECK_EQ(rig.bridge.jobs_done(), 1);
  }
  // A detached ring: refused at once.
  {
    Rig rig(UvdModel::Uvd60, true);
    rig.bench.ring.detach();
    CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(kCreate), false) == AmdUvd6Ring::Result::TimedOut);
    CHECK(rig.bridge.last_failure() == AmdVideoUvdDecodeBridge::Failure::SubmitRefused);
    CHECK(rig.bridge.last_ring_status() == RingStatus::NotReady);
    CHECK_EQ(rig.bench.time.total_delay_us(), 0);
  }
  // AmdUvd6Ring's own ring test runs against the bridge's register file and reaches nothing of the engine.
  {
    Rig rig(UvdModel::Uvd60, false);
    CHECK(rig.uvd->test());
    CHECK_EQ(rig.bridge.read(AmdVideoUvdDecodeBridge::kContextIdRegister), 0xDEADBEEF);
    CHECK_EQ(rig.bench.engine->jobs, 0);
    CHECK_EQ(rig.bridge.jobs_failed(), 0);
    create_message(rig.window.at(kMessage), 1);
    CHECK(rig.submit(ArrayView<const AmdUvd6Ring::Buffer>(kCreate), false) == AmdUvd6Ring::Result::Ok);   // and jobs follow it
  }
  // Ring words that are not AmdUvd6Ring's framing: refused, and consumed.
  {
    Rig rig(UvdModel::Uvd60, true);
    const AmdUvd6Ring::Memory& m = rig.bridge.ring_memory();
    auto run = [&](std::vector<uint32_t> words) {
      const uint32_t at = rig.bridge.read(AmdVideoUvdDecodeBridge::kRptrRegister);
      for (size_t k = 0; k < words.size(); ++k) m.ring.write32(((at + k) % AmdVideoUvdDecodeBridge::kRingDwords) * 4, words[k]);
      rig.bridge.write(AmdVideoUvdDecodeBridge::kWptrRegister, static_cast<uint32_t>((at + words.size()) % AmdVideoUvdDecodeBridge::kRingDwords));
    };
    run({0xC0001234u, 0});
    CHECK(rig.bridge.last_failure() == AmdVideoUvdDecodeBridge::Failure::RingMalformed);
    CHECK_EQ(rig.bridge.read(AmdVideoUvdDecodeBridge::kRptrRegister), 2);
    CHECK_EQ(rig.bridge.read(0x1234), 0);
    DecodeRingRegs r;
    CHECK(decode_ring_regs(UvdModel::Uvd60, 0, &r));
    const uint64_t fa = m.fence_gpu_address;
    // A fence without an IB; an IB that is not the bridge's; an unknown GPCOM command; a VMID other than 0; padding alone.
    run({packet0(r.context_id), 1, packet0(r.data0), lo(fa), packet0(r.data1), hi(fa) & 0xFF, packet0(r.cmd), 0, packet0(r.data0), 0,
         packet0(r.data1), 0, packet0(r.cmd), 2});
    CHECK_EQ(rig.bridge.jobs_failed(), 2);
    run({packet0(r.ib_vmid), 0, packet0(r.ib_low), 0x1000, packet0(r.ib_high), 0, packet0(r.ib_size), 16, packet0(r.context_id), 1,
         packet0(r.data0), lo(fa), packet0(r.data1), hi(fa) & 0xFF, packet0(r.cmd), 0, packet0(r.data0), 0, packet0(r.data1), 0, packet0(r.cmd), 2});
    CHECK_EQ(rig.bridge.jobs_failed(), 3);
    run({packet0(r.cmd), 8});
    CHECK_EQ(rig.bridge.jobs_failed(), 4);
    const uint64_t ib = m.ib_gpu_address;
    run({packet0(r.ib_vmid), 3, packet0(r.ib_low), lo(ib), packet0(r.ib_high), hi(ib), packet0(r.ib_size), 16, packet0(r.context_id), 1,
         packet0(r.data0), lo(fa), packet0(r.data1), hi(fa) & 0xFF, packet0(r.cmd), 0, packet0(r.data0), 0, packet0(r.data1), 0, packet0(r.cmd), 2});
    CHECK_EQ(rig.bridge.jobs_failed(), 5);
    run({packet0(r.no_op), 0});
    CHECK_EQ(rig.bridge.jobs_failed(), 6);
    run({packet0(r.context_id)});   // half a pair
    CHECK_EQ(rig.bridge.jobs_failed(), 7);
    rig.bridge.write(0x1234, 5);
    CHECK_EQ(rig.bridge.jobs_failed(), 7);
    CHECK_EQ(rig.bench.engine->jobs, 0);
  }
  // Set-up refusals and out of memory.
  {
    Bench b(UvdModel::Uvd60);
    Window w(1ull << 20);
    AmdVideoUvdDecodeBridge bridge(b.time);
    AmdVideoUvdBridgeConfig c;
    c.model = UvdModel::Uvd60;
    c.resolver = &w.resolver;
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);   // no ring
    c.ring = &b.ring;
    for (UvdModel m : {UvdModel::None, UvdModel::Uvd22}) {
      c.model = m;
      CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);
    }
    c.model = UvdModel::Uvd70;                                   // UVD 7 runs in VM mode only
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);
    c.model = UvdModel::Uvd60;
    c.resolver = nullptr;                                        // physical mode needs the buffers
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);
    c.resolver = &w.resolver;
    c.max_sessions = 7;
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);
    c.max_sessions = 10;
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
    // A ring of another flavor.
    AmdVideoRing encode;
    AmdVideoRingSetup s;
    s.flavor = RingFlavor::UvdEncode;
    s.kind = RingKind::Encode;
    CHECK(encode.init(b.arena, s) == RingStatus::Ok);
    AmdVideoUvdDecodeBridge other(b.time);
    c.ring = &encode;
    CHECK(other.init(b.arena, c) == BridgeStatus::BadConfig);
    // A resolver outside its window.
    IbBuffer out;
    CHECK(!w.resolver.resolve(kGpuBase - 1, &out) && !w.resolver.resolve(kGpuBase + (1ull << 20), &out));
    CHECK(w.resolver.resolve(kGpuBase + 16, &out) && out.device_address == kGpuBase + 16 && out.bytes == (1ull << 20) - 16 &&
          out.cpu.size() == out.bytes);
    AmdVideoWindowResolver empty;
    CHECK(!empty.resolve(0, &out));
  }
}

// Two threads with an AmdUvd6Ring each on two bridges of the same unit ring: the ring's lock keeps the jobs apart.
void test_bridge_threads() {
  Bench b(UvdModel::Uvd70);
  AmdVideoUvdDecodeBridge first(b.time), second(b.time);
  AmdVideoUvdBridgeConfig c;
  c.model = UvdModel::Uvd70;
  c.vm_mode = true;
  c.ring = &b.ring;
  CHECK(first.init(b.arena, c) == BridgeStatus::Ok && second.init(b.arena, c) == BridgeStatus::Ok);
  AmdUvd6Ring r1(first, first.clock(), first.ring_memory()), r2(second, second.clock(), second.ring_memory());
  std::atomic<int> bad{0};
  auto work = [&](AmdUvd6Ring* r) {
    for (int k = 0; k < 200; ++k)
      if (r->submit(ArrayView<const AmdUvd6Ring::Buffer>(kPicture), true, 2000) != AmdUvd6Ring::Result::Ok) ++bad;
  };
  std::thread t1(work, &r1), t2(work, &r2);
  t1.join();
  t2.join();
  CHECK_EQ(bad.load(), 0);
  CHECK_EQ(first.jobs_done() + second.jobs_done(), 400);
  CHECK_EQ(b.engine->fences, 400);
  CHECK_EQ(b.engine->unknown, 0);
}

// --- the device

struct FakeMapper final : IRegisterMapper {
  uint8_t* host = nullptr;
  uint64_t physical_base = 0, size = 0;
  int maps = 0;
  bool map_registers(uint64_t physical, uint64_t length, MmioRegion* region) override {
    if (physical < physical_base || length > size || physical - physical_base > size - length) return false;
    ++maps;
    *region = MmioRegion(reinterpret_cast<uint64_t>(host + (physical - physical_base)), length);
    return true;
  }
};

// The CPU decoder's pictures of the H.264 self-test stream, by decode order (pts k x 1000), as I420.
struct Reference {
  std::map<int64_t, std::vector<uint8_t>> i420;
  std::map<int64_t, VideoFormat> format;
};

void take(H264Decoder& dec, Reference* r) {
  VideoFrame f;
  while (dec.receive(&f)) {
    std::vector<uint8_t> bytes;
    for (uint32_t p = 0; p < 3; ++p)
      for (uint32_t y = 0; y < f.format.plane_height(p); ++y)
        bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + f.format.plane_width(p));
    r->i420[f.pts_us] = bytes;
    r->format[f.pts_us] = f.format;
  }
}

// The engine around the device: the work memory, the unit's decode ring of the chip's UVD, and a stand-in for the firmware that "decodes"
// an H.264 picture (stream type 7) by writing the CPU decoder's picture for it into the target as linear NV12 at the pitch and offsets the
// ruvd_msg names (dt_pitch byte 112, dt_luma_top_offset 128, dt_chroma_top_offset 136), and does nothing for any other stream type.
struct DeviceRig {
  static constexpr uint64_t kArena = 48ull << 20;
  Bench bench;
  std::vector<uint8_t> arena;
  FakeMapper mapper;
  const Reference* reference = nullptr;
  bool write_pictures = true;
  bool vm;
  std::map<uint32_t, uint64_t> buffer;
  int creates = 0, destroys = 0, decodes = 0, session_decodes = 0, problems = 0, session_contexts = 0;

  DeviceRig(UvdModel m, bool vm_mode) : bench(m), arena(kArena), vm(vm_mode) {
    mapper.host = arena.data();
    mapper.physical_base = kPhysicalBase;
    mapper.size = arena.size();
    bench.engine->on_buffer = [this](uint32_t c, uint64_t a) { on_buffer(c, a); };
    bench.engine->on_start = [this] { on_start(); };
  }
  uint8_t* translate(uint64_t gpu, uint64_t bytes) {
    if (gpu < kGpuBase || bytes > arena.size() || gpu - kGpuBase > arena.size() - bytes) return nullptr;
    return arena.data() + (gpu - kGpuBase);
  }
  AmdVideoUvdDeviceConfig config(Chip chip) {
    AmdVideoUvdDeviceConfig c;
    c.chip = chip;
    c.ring = &bench.ring;
    c.vcpu_buffer = kGpuBase;
    c.context_buffer = true;
    c.max_sessions = 40;
    c.mapper = &mapper;
    c.work_gpu = kGpuBase;
    c.work_physical = kPhysicalBase;
    c.work_bytes = arena.size();
    return c;
  }
  void on_buffer(uint32_t command, uint64_t address) {
    if (bench.engine->jobs != job) {   // the first buffer of a new IB
      job = bench.engine->jobs;
      buffer.clear();
    }
    // Section 11: the session context comes first and only on Polaris and later; physical mode never names it.
    if (command == 0x5) {
      ++session_contexts;
      if (!vm || !buffer.empty()) ++problems;
    }
    buffer[command] = address;
    if (command != 0) return;
    const uint8_t* m = translate(address, kMsgBytes);
    if (!m) { ++problems; return; }
    if (word(m, 0) != kMsgBytes) ++problems;
    const uint32_t type = word(m, 4);
    if (type == 0) { ++creates; session_decodes = 0; }
    if (type == 2) ++destroys;
  }
  void on_start() {
    const uint8_t* m = translate(buffer[0], kMsgBytes);
    const uint64_t target_address = buffer[2];
    if (!m) { ++problems; return; }
    if (word(m, 4) != 1) { ++problems; return; }   // only decode messages start the engine
    const uint32_t k = static_cast<uint32_t>(session_decodes++);
    ++decodes;
    if (!write_pictures || !reference || word(m, 16) != 7) return;
    const auto frame = reference->i420.find(int64_t{k} * 1000);
    const uint32_t pitch = word(m, 112), luma = word(m, 128), chroma = word(m, 136);
    if (frame == reference->i420.end()) { ++problems; return; }
    const VideoFormat& fmt = reference->format.at(int64_t{k} * 1000);
    const uint32_t cw = fmt.chroma_width(), ch = fmt.chroma_height();
    const uint64_t bytes = uint64_t{chroma} + uint64_t{pitch} * ch;
    uint8_t* target = translate(target_address, bytes > uint64_t{luma} + uint64_t{pitch} * fmt.height ? bytes : uint64_t{luma} + uint64_t{pitch} * fmt.height);
    if (!target) { ++problems; return; }
    const std::vector<uint8_t>& yuv = frame->second;
    for (uint32_t y = 0; y < fmt.height; ++y) memcpy(target + luma + uint64_t{pitch} * y, yuv.data() + uint64_t{y} * fmt.width, fmt.width);
    const uint8_t* u = yuv.data() + uint64_t{fmt.width} * fmt.height;
    const uint8_t* v = u + uint64_t{cw} * ch;
    for (uint32_t y = 0; y < ch; ++y)
      for (uint32_t x = 0; x < cw; ++x) {
        target[chroma + uint64_t{pitch} * y + 2 * x] = u[uint64_t{y} * cw + x];
        target[chroma + uint64_t{pitch} * y + 2 * x + 1] = v[uint64_t{y} * cw + x];
      }
  }
  uint32_t job = 0;
};

DecoderConfig h264_config() {
  DecoderConfig c;
  c.codec = VideoCodec::H264;
  c.output = PixelFormat::I420;
  return c;
}

void test_device_refusals() {
  DeviceRig rig(UvdModel::Uvd60, true);
  AmdVideoUvdCodecDevice device(rig.bench.arena, rig.bench.time);
  CHECK(device.info().hardware_engine && !device.info().accelerated);
  CHECK_EQ(device.info().accelerated_decode_codecs, 0);
  CHECK(strstr(device.engine_summary(), "not set up") != nullptr);
  CHECK(static_cast<bool>(device.create_decoder(h264_config())));   // on the CPU
  for (Chip chip : {Chip::Raven, Chip::Aruba, Chip::Navi10, Chip::Count}) CHECK(device.enable_decode(rig.config(chip)) == DecodeEnable::BadConfig);
  AmdVideoUvdDeviceConfig c = rig.config(Chip::Polaris10);
  c.ring = nullptr;
  CHECK(device.enable_decode(c) == DecodeEnable::BadConfig);
  c = rig.config(Chip::Polaris10);
  c.mapper = nullptr;
  CHECK(device.enable_decode(c) == DecodeEnable::BadConfig);
  c = rig.config(Chip::Polaris10);
  c.work_gpu += 1;
  CHECK(device.enable_decode(c) == DecodeEnable::BadConfig);
  c = rig.config(Chip::Tonga);                    // physical mode: the window must be mappable as a whole
  c.work_bytes = rig.arena.size() * 2;
  CHECK(device.enable_decode(c) == DecodeEnable::BadConfig);
  c = rig.config(Chip::Tonga);
  c.max_sessions = 3;
  CHECK(device.enable_decode(c) == DecodeEnable::BadConfig);
  CHECK(!device.decode_running() && device.bridge() == nullptr);
  CHECK_EQ(device.info().accelerated_decode_codecs, 0);
  CHECK_EQ(rig.creates, 0);
}

void test_device_failing_engine(Chip chip, UvdModel model, bool vm, bool hangs) {
  DeviceRig rig(model, vm);
  rig.write_pictures = false;
  rig.bench.engine->stalled = hangs;
  AmdVideoUvdCodecDevice device(rig.bench.arena, rig.bench.time);
  const DecodeEnable result = device.enable_decode(rig.config(chip));
  CHECK(result == (hangs ? DecodeEnable::EngineFailed : DecodeEnable::TestFailed));
  CHECK_EQ(device.info().accelerated_decode_codecs, 0);
  CHECK(!device.decode_running());
  CHECK(strstr(device.engine_summary(), "CPU") != nullptr);
  if (hangs) {
    CHECK(rig.bench.time.total_delay_us() >= AmdVideoRing::kJobTimeoutUs);
    CHECK(rig.bench.time.total_delay_us() < 2 * AmdVideoRing::kJobTimeoutUs);
  } else {
    CHECK(rig.creates == 1 && rig.decodes >= 1 && rig.destroys == 1);
  }
  CHECK_EQ(rig.problems, 0);
  CHECK(static_cast<bool>(device.create_decoder(h264_config())));
  CHECK(rig.creates == (hangs ? 0 : 1));
}

void test_device_decodes(Chip chip, UvdModel model, bool vm) {
  drivertest::DmaArena heap{1ull << 20};
  AmdVcnSelfTest::Stream stream(heap);
  CHECK(AmdVcnSelfTest::build_stream(heap, &stream) && stream.count == AmdVcnSelfTest::kPictures);
  Reference ref;
  {
    H264Decoder dec(heap);
    for (uint32_t i = 0; i < stream.count; ++i) {
      take(dec, &ref);
      dec.decode(stream.packet(i), int64_t{i} * 1000);
      take(dec, &ref);
    }
    dec.flush();
    take(dec, &ref);
  }
  CHECK_EQ(ref.i420.size(), AmdVcnSelfTest::kPictures);

  DeviceRig rig(model, vm);
  rig.reference = &ref;
  AmdVideoUvdCodecDevice device(rig.bench.arena, rig.bench.time);
  const AmdVideoUvdDeviceConfig c = rig.config(chip);
  const DecodeEnable enabled = device.enable_decode(c);
  CHECK(enabled == DecodeEnable::Enabled);
  if (enabled != DecodeEnable::Enabled && device.bridge()) {
    printf("  bridge: failure %u, ib %s, check %s\n", unsigned(device.bridge()->last_failure()), decode_ib_error_name(device.bridge()->last_ib_error()),
           check_status_name(device.bridge()->last_check_status()));
  }
  CHECK_EQ(rig.problems, 0);
  CHECK_EQ(rig.bench.engine->unknown, 0);
  CHECK(device.decode_running());
  CHECK_EQ(device.info().accelerated_decode_codecs, codec_mask(VideoCodec::H264));
  CHECK(!device.hevc10_ready() && !device.vc1_interlaced_ready());
  CHECK(!device.info().accelerated);
  CHECK((device.engine_decode_codecs() & codec_mask(VideoCodec::H264)) != 0);
  CHECK(strstr(device.engine_summary(), "on the engine: H.264") != nullptr);
  CHECK(device.bridge() && device.bridge()->jobs_done() > 0);
  // Physical mode: the checker refuses the VC-1 test's Simple/Main profile messages (sizes in macroblocks, below 10.4's 16-sample minimum);
  // the refusal never reached the engine, the ring was made again and the tests went on. VM mode refuses nothing.
  if (vm) CHECK_EQ(device.bridge()->jobs_failed(), 0);
  else CHECK(device.bridge()->jobs_failed() == 0 || device.bridge()->last_failure_refused());
  CHECK_EQ(device.bridge()->live_sessions(), 0);   // every self-test session was destroyed again
  CHECK(vm ? rig.session_contexts > 0 : rig.session_contexts == 0);

  // A session through the engine: the self-test stream again, every picture from the engine, equal to the CPU's.
  const int creates = rig.creates, decodes = rig.decodes;
  UniquePointer<IVideoDecoder> session = device.create_decoder(h264_config());
  CHECK(static_cast<bool>(session));
  UniquePointer<IVideoDecoder> second = device.create_decoder(h264_config());   // the engine is taken: on the CPU
  CHECK(static_cast<bool>(second));
  auto drain = [&](IVideoDecoder& d, std::vector<std::vector<uint8_t>>* out) {
    VideoFrame f;
    while (d.receive(&f)) {
      std::vector<uint8_t> bytes;
      for (uint32_t p = 0; p < 3; ++p)
        for (uint32_t y = 0; y < f.format.plane_height(p); ++y)
          bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + f.format.plane_width(p));
      out->push_back(bytes);
    }
  };
  std::vector<std::vector<uint8_t>> pictures, cpu_pictures;
  for (uint32_t i = 0; i < stream.count; ++i) {
    VideoPacket p;
    p.data = stream.packet(i);
    p.pts_us = int64_t{i} * 1000;
    CHECK(session->submit(p) == SubmitResult::Accepted);
    drain(*session, &pictures);
    CHECK(second->submit(p) == SubmitResult::Accepted);
    drain(*second, &cpu_pictures);
  }
  session->flush();
  drain(*session, &pictures);
  second->flush();
  drain(*second, &cpu_pictures);
  CHECK_EQ(pictures.size(), AmdVcnSelfTest::kPictures);
  CHECK(pictures == cpu_pictures);
  CHECK_EQ(rig.creates, creates + 1);
  CHECK_EQ(rig.decodes, decodes + int(AmdVcnSelfTest::kPictures));
  if (!vm) CHECK_EQ(device.bridge()->live_sessions(), 1);
  session.reset();
  second.reset();
  CHECK_EQ(device.bridge()->live_sessions(), 0);
  CHECK_EQ(rig.problems, 0);
  CHECK_EQ(rig.bench.engine->unknown, 0);
  CHECK_EQ(device.open_engine_sessions(), 0);
  if (!vm) {
    // A job the checker refuses in the middle of a stream (here: the session's handle taken out of the checker's table, as if another
    // process had never created it): the session's ring is wedged, its stream fails, nothing reaches the engine; once the session is
    // closed the next one gets a new ring and runs on the engine again.
    AmdVideoUvdDecodeBridge* bridge = const_cast<AmdVideoUvdDecodeBridge*>(device.bridge());   // the test's hand on the checker's table
    UniquePointer<IVideoDecoder> broken = device.create_decoder(h264_config());
    CHECK(static_cast<bool>(broken) && device.open_engine_sessions() == 1);
    VideoPacket p;
    p.data = stream.packet(0);
    p.pts_us = 0;
    CHECK(broken->submit(p) == SubmitResult::Accepted);
    bridge->release_sessions();
    const int engine_decodes = rig.decodes;
    std::vector<std::vector<uint8_t>> lost;
    for (uint32_t i = 1; i < stream.count; ++i) {
      drain(*broken, &lost);
      p.data = stream.packet(i);
      p.pts_us = int64_t{i} * 1000;
      (void)broken->submit(p);
    }
    broken->flush();
    drain(*broken, &lost);
    CHECK(bridge->last_failure() == AmdVideoUvdDecodeBridge::Failure::CheckRefused && bridge->last_failure_refused());
    CHECK(bridge->last_check_status() == CheckStatus::BadHandle);
    CHECK_EQ(rig.decodes, engine_decodes);
    CHECK(!device.decode_running());
    // While it is open, new sessions go to the CPU.
    const int before = rig.creates;
    UniquePointer<IVideoDecoder> cpu = device.create_decoder(h264_config());
    CHECK(static_cast<bool>(cpu) && device.open_engine_sessions() == 1 && rig.creates == before);
    cpu.reset();
    broken.reset();
    CHECK_EQ(device.open_engine_sessions(), 0);
    UniquePointer<IVideoDecoder> again = device.create_decoder(h264_config());
    CHECK(static_cast<bool>(again) && device.decode_running() && device.open_engine_sessions() == 1);
    std::vector<std::vector<uint8_t>> again_pictures;
    for (uint32_t i = 0; i < stream.count; ++i) {
      p.data = stream.packet(i);
      p.pts_us = int64_t{i} * 1000;
      CHECK(again->submit(p) == SubmitResult::Accepted);
      drain(*again, &again_pictures);
    }
    again->flush();
    drain(*again, &again_pictures);
    CHECK(again_pictures == cpu_pictures);
    CHECK_EQ(rig.creates, before + 1);
    again.reset();
    CHECK_EQ(device.bridge()->live_sessions(), 0);
    CHECK_EQ(rig.problems, 0);
  }
  DecoderConfig vp9;
  vp9.codec = VideoCodec::Vp9;
  CHECK(static_cast<bool>(device.create_decoder(vp9)));
  device.disable_decode();
  CHECK(!device.decode_running() && device.info().accelerated_decode_codecs == 0);
  CHECK(strstr(device.engine_summary(), "given up") != nullptr);
  const int after = rig.creates;
  CHECK(static_cast<bool>(device.create_decoder(h264_config())));
  CHECK_EQ(rig.creates, after);
  CHECK(device.enable_decode(c) == DecodeEnable::Enabled);
  CHECK_EQ(device.info().accelerated_decode_codecs, codec_mask(VideoCodec::H264));
  device.shutdown();
  CHECK(!device.decode_running());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_ib_regs();
  for (UvdModel m : {UvdModel::Uvd31, UvdModel::Uvd42, UvdModel::Uvd50, UvdModel::Uvd60}) test_bridge_jobs(m, false);
  test_bridge_jobs(UvdModel::Uvd60, true);
  test_bridge_jobs(UvdModel::Uvd70, true);
  test_bridge_refusals();
  test_bridge_failures();
  test_bridge_threads();
  test_device_refusals();
  test_device_failing_engine(Chip::Tonga, UvdModel::Uvd50, false, false);
  test_device_failing_engine(Chip::Polaris10, UvdModel::Uvd60, true, true);
  test_device_decodes(Chip::Tonga, UvdModel::Uvd50, false);
  test_device_decodes(Chip::Fiji, UvdModel::Uvd60, false);
  test_device_decodes(Chip::Bonaire, UvdModel::Uvd42, false);
  test_device_decodes(Chip::Polaris10, UvdModel::Uvd60, true);
  test_device_decodes(Chip::Vega10, UvdModel::Uvd70, true);
  if (g_failed) {
    printf("AmdVideoUvdDeviceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("AmdVideoUvdDeviceTest: all passed\n");
  return 0;
}
