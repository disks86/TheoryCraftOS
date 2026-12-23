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

// Host test of the AMD video unit's upper interface (AmdVideoCodecDevice) and of the bridge that carries the existing VCN sessions to the
// unit's rings (AmdVideoDecodeBridge), against docs/Hardware/AMD/VideoCodecs.md 1.3, 10.2, 10.4, 10.7, 10.9 and 18 item 11:
//
// - the IB registers of 10.4 per version; the decode IB read back from AmdVcn1Ring's own IB and written in every engine's form, word for
//   word (VCN 1.0 identical to the input, VCN 2.0, VCN 2.5 / 3.x, the VCN 4+ unified package with and without signature); every refusal;
//   every truncation and every single-bit flip of a valid IB;
// - the bridge under AmdVcn1Ring on the unit's AmdVideoRing and a model of the engine (FakeAmdVideoDecodeEngine): jobs of every form,
//   ring wrap-around, a stalled engine (the 2 s job timeout through the ITimeSource, then AmdVcn1Ring's own wait ends at once and the ring
//   is wedged), a detached ring, a malformed ring, an IB the target form cannot carry, the set-up refusals and out-of-memory, a monotonic
//   clock, two threads;
// - the device: the capability table and the codec-disable mask, the refusals, a failing and a hanging H.264 self-test, and an engine that
//   decodes (a stand-in firmware that writes the CPU decoder's pictures, as the firmware would) on VCN 2.0 and on VCN 4.0: H.264 on the
//   engine and the other codecs (whose test the stand-in fails) on the CPU, a session decoding a whole stream through the engine, a second
//   session on the CPU while the first holds the engine, disable_decode.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <memory>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdVideoDecodeEngine.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnSelfTest.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCodecDevice.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDecodeBridge.hpp"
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

// --- 10.4

void test_ib_regs() {
  DecodeIbRegs r;
  CHECK(decode_ib_regs(VcnModel::Vcn10, &r));
  CHECK(r.cmd == 0x81C3 && r.data0 == 0x81C4 && r.data1 == 0x81C5 && r.engine_cntl == 0x81C6 && r.data2 == 0 && r.no_op == 0x7E00 + 0x3FF);
  CHECK(decode_ib_regs(VcnModel::Vcn20, &r));
  CHECK(r.cmd == 0x503 && r.data0 == 0x504 && r.data1 == 0x505 && r.engine_cntl == 0x506 && r.data2 == 0x54C && r.no_op == 0x53F);
  for (VcnModel m : {VcnModel::Vcn25, VcnModel::Vcn30}) {
    CHECK(decode_ib_regs(m, &r));
    CHECK(r.cmd == 0xF && r.data0 == 0x10 && r.data1 == 0x11 && r.engine_cntl == 0x26D && r.data2 == 0x68 && r.no_op == 0x29);
  }
  for (VcnModel m : {VcnModel::None, VcnModel::Vcn40, VcnModel::Vcn403, VcnModel::Vcn405, VcnModel::Vcn50, VcnModel::Vcn501, VcnModel::Vcn502})
    CHECK(!decode_ib_regs(m, &r));
  // The decode ring's command words: VCN 1.0 without VCN_DEC_KMD_CMD (as AmdVcn1Ring and vcn_v1_0 write them), VCN 2.0+ with it.
  DecodeRingRegs ring;
  uint32_t v = 0;
  CHECK(decode_ring_regs(VcnModel::Vcn10, AmdVideoDecodeBridge::kVcn10Segment1, &ring) && !ring.kmd_command);
  CHECK(gpcom_value(ring, DecodeCommand::PacketStart, &v) && v == 0x14);
  CHECK(gpcom_value(ring, DecodeCommand::Fence, &v) && v == 0);
  CHECK(gpcom_value(ring, DecodeCommand::Trap, &v) && v == 2);
  CHECK(gpcom_value(ring, DecodeCommand::PacketEnd, &v) && v == 0x16);
  CHECK(gpcom_value(ring, DecodeCommand::WriteReg, &v) && v == 8);
  CHECK(decode_ring_regs(VcnModel::Vcn20, 0, &ring) && ring.kmd_command);
  CHECK(gpcom_value(ring, DecodeCommand::PacketStart, &v) && v == 0x80000014u);
  CHECK(decode_ring_regs(UvdModel::Uvd60, 0, &ring));
  CHECK(gpcom_value(ring, DecodeCommand::Trap, &v) && v == 2 && !gpcom_value(ring, DecodeCommand::PacketStart, &v));
}

// The buffers of a picture as the H.264 session names them (session context first), and the IB AmdVcn1Ring writes for them.
const AmdVcn1Ring::Buffer kPicture[] = {{0x5, 0x4'0000'1000ull}, {0x0, 0x4'0000'2000ull}, {0x1, 0x4'0010'0000ull}, {0x206, 0x4'0020'0000ull},
                                        {0x100, 0x4'0030'0000ull}, {0x2, 0x4'0040'0000ull}, {0x3, 0x4'0000'3000ull}, {0x204, 0x4'0000'3800ull}};

std::vector<uint32_t> vcn1_ib(ArrayView<const AmdVcn1Ring::Buffer> buffers, bool start) {
  std::vector<uint32_t> ib(1024);
  const uint32_t n = AmdVcn1Ring::build_indirect_buffer(buffers, start, ArrayView<uint32_t>(ib.data(), ib.size()));
  ib.resize(n);
  return ib;
}

std::vector<uint32_t> expected_gpcom(Form form, ArrayView<const AmdVcn1Ring::Buffer> buffers, bool start) {
  const FakeAmdVideoDecodeEngine::IbRegs r = FakeAmdVideoDecodeEngine::ib_regs(form);
  std::vector<uint32_t> out;
  for (const AmdVcn1Ring::Buffer& b : buffers) out.insert(out.end(), {r.data0, lo(b.gpu_address), r.data1, hi(b.gpu_address), r.cmd, b.command << 1});
  if (start) out.insert(out.end(), {r.engine_cntl, 1});
  while (out.size() % 16) out.insert(out.end(), {r.no_op, 0});
  return out;
}

void test_ib_forms() {
  const ArrayView<const AmdVcn1Ring::Buffer> picture(kPicture, 8);
  const std::vector<uint32_t> source = vcn1_ib(picture, true);
  CHECK_EQ(source.size(), 64);   // 8 x 6 + 2 = 50, padded to 64
  DecodeIbRegs v10;
  CHECK(decode_ib_regs(VcnModel::Vcn10, &v10));
  DecodeIbJob job;
  CHECK(parse_decode_ib(ArrayView<const uint32_t>(source.data(), source.size()), v10, &job) == DecodeIbError::None);
  CHECK_EQ(job.count, 8);
  CHECK(job.start);
  for (uint32_t k = 0; k < 8; ++k) CHECK(job.buffers[k].command == kPicture[k].command && job.buffers[k].address == kPicture[k].gpu_address);

  uint32_t out[256];
  uint32_t n = 0;
  // VCN 1.0: the engine gets exactly what AmdVcn1Ring wrote.
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn10, job, false, &n) == DecodeIbError::None);
  CHECK(std::vector<uint32_t>(out, out + n) == source);
  CHECK(std::vector<uint32_t>(out, out + n) == expected_gpcom(Form::Vcn10, picture, true));
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn20, job, false, &n) == DecodeIbError::None);
  CHECK(std::vector<uint32_t>(out, out + n) == expected_gpcom(Form::Vcn20, picture, true));
  for (VcnModel m : {VcnModel::Vcn25, VcnModel::Vcn30}) {
    CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), m, job, false, &n) == DecodeIbError::None);
    CHECK(std::vector<uint32_t>(out, out + n) == expected_gpcom(Form::Vcn25, picture, true));
  }
  // A message without a start: no ENGINE_CNTL.
  {
    const AmdVcn1Ring::Buffer create[2] = {{0x5, 0x4'0000'1000ull}, {0x0, 0x4'0000'2000ull}};
    const std::vector<uint32_t> s = vcn1_ib(ArrayView<const AmdVcn1Ring::Buffer>(create, 2), false);
    DecodeIbJob j;
    CHECK(parse_decode_ib(ArrayView<const uint32_t>(s.data(), s.size()), v10, &j) == DecodeIbError::None);
    CHECK(!j.start && j.count == 2);
    CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn20, j, false, &n) == DecodeIbError::None);
    CHECK(std::vector<uint32_t>(out, out + n) == expected_gpcom(Form::Vcn20, ArrayView<const AmdVcn1Ring::Buffer>(create, 2), false));
  }
  // VCN 4+: the unified package, every command in its slot of rvcn_decode_buffer_t (structure order), with and without signature.
  for (VcnModel m : {VcnModel::Vcn40, VcnModel::Vcn403, VcnModel::Vcn405, VcnModel::Vcn50, VcnModel::Vcn501, VcnModel::Vcn502}) {
    for (bool signature : {false, true}) {
      CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), m, job, signature, &n) == DecodeIbError::None);
      const uint32_t base = signature ? 4 : 0;
      CHECK_EQ(n, base + 4 + 2 + 33);
      if (signature) {
        uint32_t sum = 0;
        for (uint32_t k = 4; k < n; ++k) sum += out[k];
        CHECK(out[0] == 0x10 && out[1] == 0x30000002u && out[2] == sum && out[3] == n - 4);
      }
      CHECK(out[base] == 0x10 && out[base + 1] == 0x30000001u && out[base + 2] == 3 && out[base + 3] == (n - base) * 4);
      CHECK(out[base + 4] == 140 && out[base + 5] == 1);
      const uint32_t* b = out + base + 6;
      CHECK_EQ(b[0], 0x1 | 0x2 | 0x8 | 0x100000 | 0x4 | 0x800 | 0x10 | 0x200);
      const uint64_t want[16] = {0x4'0000'2000ull, 0x4'0010'0000ull, 0x4'0040'0000ull, 0x4'0000'1000ull, 0x4'0030'0000ull, 0x4'0020'0000ull,
                                 0x4'0000'3000ull, 0, 0, 0, 0x4'0000'3800ull, 0, 0, 0, 0, 0};
      for (uint32_t s = 0; s < 16; ++s) CHECK(b[1 + 2 * s] == hi(want[s]) && b[2 + 2 * s] == lo(want[s]));
    }
  }
}

void test_ib_refusals() {
  DecodeIbRegs v10;
  CHECK(decode_ib_regs(VcnModel::Vcn10, &v10));
  DecodeIbJob job;
  auto parse = [&](std::vector<uint32_t> words) { return parse_decode_ib(ArrayView<const uint32_t>(words.data(), words.size()), v10, &job); };
  const uint32_t d0 = packet0(v10.data0), d1 = packet0(v10.data1), cmd = packet0(v10.cmd), cntl = packet0(v10.engine_cntl);
  CHECK(parse({d0, 0x1000, d1, 4, cmd, 0}) == DecodeIbError::None);
  CHECK(parse({d0, 0x1000, d1, 4, cmd, 0, kPacket2, packet0(v10.no_op), 0}) == DecodeIbError::None);   // both fillers
  CHECK(parse({d0, 0x1000, d1, 4, cmd}) == DecodeIbError::Malformed);                                 // value missing
  CHECK(parse({d0, 0x1000, d1, 4, packet0(v10.cmd, 1), 0, 0}) == DecodeIbError::Malformed);           // two values
  CHECK(parse({d0, 0x1000, d1, 4, 0xC0000000u | v10.cmd, 0}) == DecodeIbError::Malformed);            // type 3
  CHECK(parse({d0, 0x1000, packet0(0x1234), 4, cmd, 0}) == DecodeIbError::Malformed);                 // another register
  CHECK(parse({d0, 0x1000, d1, 4, cmd, 1}) == DecodeIbError::Malformed);                              // bit 0 of a command
  CHECK(parse({d0, 0x1000, d1, 4, cmd, 0, cntl, 2}) == DecodeIbError::Malformed);                     // ENGINE_CNTL = 2
  CHECK(parse({d0, 0x1000, d1, 4, cmd, 0, cntl, 1, cmd, 2}) == DecodeIbError::Malformed);             // a buffer after the start
  CHECK(parse({d0, 0x1000, d1, 4, cmd, 0x800 << 1}) == DecodeIbError::UnknownCommand);                // write memory
  CHECK(parse({d0, 0x1000, d1, 4, cmd, 0x7 << 1}) == DecodeIbError::UnknownCommand);
  CHECK(parse({d0, 0x1000, d1, 4, cmd, 0, cmd, 0}) == DecodeIbError::DuplicateBuffer);
  CHECK(parse({d0, 0x1000, d1, 4, cmd, 2 << 1, cntl, 1}) == DecodeIbError::NoMessage);
  CHECK(parse({}) == DecodeIbError::NoMessage);

  uint32_t out[256];
  uint32_t n = 0;
  DecodeIbJob j;
  j.count = 1;
  j.buffers[0] = {0x0, 0x1000};
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn20, j, false, &n) == DecodeIbError::None);
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 15), VcnModel::Vcn20, j, false, &n) == DecodeIbError::TooLong);
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 20), VcnModel::Vcn40, j, true, &n) == DecodeIbError::TooLong);
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::None, j, false, &n) == DecodeIbError::Malformed);
  DecodeIbJob bad = j;
  bad.buffers[0].address = 0x0000'8000'0000'0000ull;   // bit 47 set, 63:48 clear: not canonical
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn40, bad, false, &n) == DecodeIbError::BadAddress);
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn20, bad, false, &n) == DecodeIbError::None);   // 64 bits on GPCOM
  bad.buffers[0].address = 0xFFFF'8000'0000'0000ull;   // the high half: canonical
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn40, bad, false, &n) == DecodeIbError::None);
  bad.buffers[0].address = 0;
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn40, bad, false, &n) == DecodeIbError::BadAddress);
  bad = j;
  bad.buffers[1] = {0x0, 0x2000};
  bad.count = 2;
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn40, bad, false, &n) == DecodeIbError::DuplicateBuffer);
  bad.buffers[1] = {0x800, 0x2000};
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn40, bad, false, &n) == DecodeIbError::UnknownCommand);
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn20, bad, false, &n) == DecodeIbError::UnknownCommand);
  bad.count = DecodeIbJob::kMaxBuffers + 1;
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn20, bad, false, &n) == DecodeIbError::TooManyBuffers);
  bad = j;
  bad.buffers[0].command = 0x2;
  CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn20, bad, false, &n) == DecodeIbError::NoMessage);
  for (DecodeIbError e : {DecodeIbError::None, DecodeIbError::Malformed, DecodeIbError::TooManyBuffers, DecodeIbError::UnknownCommand,
                          DecodeIbError::DuplicateBuffer, DecodeIbError::NoMessage, DecodeIbError::TooLong, DecodeIbError::BadAddress})
    CHECK(strcmp(decode_ib_error_name(e), "unknown") != 0);
}

// Every prefix and every single-bit flip of a valid IB: parsed or refused, never out of bounds, and what is parsed is written again.
void test_ib_truncation_and_flips() {
  const std::vector<uint32_t> source = vcn1_ib(ArrayView<const AmdVcn1Ring::Buffer>(kPicture, 8), true);
  DecodeIbRegs v10;
  CHECK(decode_ib_regs(VcnModel::Vcn10, &v10));
  uint32_t out[256];
  uint32_t parsed = 0, refused = 0;
  for (size_t len = 0; len <= source.size(); ++len) {
    std::vector<uint32_t> cut(source.begin(), source.begin() + len);   // a vector of its own: ASan sees a read past the cut
    DecodeIbJob job;
    const DecodeIbError e = parse_decode_ib(ArrayView<const uint32_t>(cut.data(), cut.size()), v10, &job);
    if (e == DecodeIbError::None) {
      ++parsed;
      uint32_t n = 0;
      CHECK(write_decode_ib(ArrayView<uint32_t>(out, 256), VcnModel::Vcn40, job, true, &n) == DecodeIbError::None);
    } else {
      ++refused;
    }
  }
  CHECK(parsed > 0 && refused > 0);
  for (size_t w = 0; w < source.size(); ++w) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      std::vector<uint32_t> flipped = source;
      flipped[w] ^= 1u << bit;
      DecodeIbJob job;
      const DecodeIbError e = parse_decode_ib(ArrayView<const uint32_t>(flipped.data(), flipped.size()), v10, &job);
      if (e != DecodeIbError::None) continue;
      CHECK(job.count <= DecodeIbJob::kMaxBuffers);
      for (VcnModel m : {VcnModel::Vcn20, VcnModel::Vcn30, VcnModel::Vcn50}) {
        uint32_t n = 0;
        const DecodeIbError we = write_decode_ib(ArrayView<uint32_t>(out, 256), m, job, false, &n);
        CHECK(we == DecodeIbError::None || we == DecodeIbError::BadAddress);
        CHECK(n <= 256);
      }
    }
  }
}

// --- the bridge on a unit ring

constexpr reg::Reg kRptr{0x100, 0, false}, kWptr{0x101, 0, false};

Form form_of(VcnModel m) {
  switch (m) {
    case VcnModel::Vcn10: return Form::Vcn10;
    case VcnModel::Vcn20: return Form::Vcn20;
    case VcnModel::Vcn25:
    case VcnModel::Vcn30: return Form::Vcn25;
    default: return Form::Unified;
  }
}

struct Bench {
  drivertest::DmaArena arena{64ull << 20};
  RegisterModel mmio{"mmio", 0x1000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio};
  AmdVideoRing ring;
  AmdVideoRegisterPort port{regs, kRptr, kWptr};
  std::unique_ptr<FakeAmdVideoDecodeEngine> engine;
  VcnModel model;

  explicit Bench(VcnModel m) : model(m) {
    AmdVideoRingSetup s;
    FakeAmdVideoDecodeEngine::RingRegs rr{};
    if (form_of(m) == Form::Unified) {
      s.flavor = RingFlavor::VcnEncode;
      s.kind = RingKind::Unified;
    } else {
      DecodeRingRegs d;
      CHECK(decode_ring_regs(m, AmdVideoDecodeBridge::kVcn10Segment1, &d));
      s.flavor = RingFlavor::Decode;
      s.kind = RingKind::Decode;
      s.decode = d;
      rr = {d.cmd, d.data0, d.data1, d.context_id, d.ib_vmid, d.ib_low, d.ib_high, d.ib_size, d.no_op, m == VcnModel::Vcn10 ? 0u : 0x80000000u};
    }
    s.ring_bytes = 4096;
    CHECK(ring.init(arena, s) == RingStatus::Ok);
    ring.attach(&port, nullptr);
    engine = std::make_unique<FakeAmdVideoDecodeEngine>(mmio, kRptr.dword * 4, form_of(m), rr, ring.contents().data(), ring.dwords());
    mmio.define(kWptr.dword * 4).on_write([this](uint64_t v) { engine->kick(static_cast<uint32_t>(v)); });
  }
};

struct BridgeRig {
  Bench bench;
  AmdVideoDecodeBridge bridge{bench.time};
  std::unique_ptr<AmdVcn1Ring> vcn1;
  explicit BridgeRig(VcnModel m, bool signature = false) : bench(m) {
    AmdVideoDecodeBridgeConfig c;
    c.model = m;
    c.ring = &bench.ring;
    c.signature = signature;
    CHECK(bridge.init(bench.arena, c) == BridgeStatus::Ok);
    vcn1 = std::make_unique<AmdVcn1Ring>(bridge, bridge.clock(), bridge.ring_memory());
  }
};

void test_bridge_jobs(VcnModel m, bool signature) {
  BridgeRig rig(m, signature);
  std::vector<std::pair<uint32_t, uint64_t>> seen;
  uint32_t starts = 0;
  rig.bench.engine->on_buffer = [&](uint32_t c, uint64_t a) { seen.emplace_back(c, a); };
  rig.bench.engine->on_start = [&] { ++starts; };
  const ArrayView<const AmdVcn1Ring::Buffer> picture(kPicture, 8);
  CHECK(rig.vcn1->submit(picture, true, 2000) == AmdVcn1Ring::Result::Ok);
  CHECK_EQ(rig.bridge.jobs_done(), 1);
  if (rig.bridge.jobs_failed()) printf("  model %d: failure %d ib %d ring %d\n", int(m), int(rig.bridge.last_failure()), int(rig.bridge.last_ib_error()), int(rig.bridge.last_ring_status()));
  CHECK_EQ(rig.bridge.jobs_failed(), 0);
  CHECK_EQ(rig.bench.engine->jobs, 1);
  CHECK_EQ(rig.bench.engine->fences, 1);
  CHECK_EQ(rig.bench.engine->unknown, 0);
  CHECK_EQ(starts, 1);
  if (form_of(m) == Form::Unified) {
    // Structure order: message, dpb, target, session context, bitstream, context, feedback, IT scaling.
    const std::vector<std::pair<uint32_t, uint64_t>> want = {{0x0, 0x4'0000'2000ull}, {0x1, 0x4'0010'0000ull}, {0x2, 0x4'0040'0000ull},
                                                              {0x5, 0x4'0000'1000ull}, {0x100, 0x4'0030'0000ull}, {0x206, 0x4'0020'0000ull},
                                                              {0x3, 0x4'0000'3000ull}, {0x204, 0x4'0000'3800ull}};
    CHECK(seen == want);
    CHECK_EQ(rig.bench.engine->ibs[0].size(), (signature ? 4u : 0u) + 39u);
  } else {
    std::vector<std::pair<uint32_t, uint64_t>> want;
    for (const AmdVcn1Ring::Buffer& b : kPicture) want.emplace_back(b.command, b.gpu_address);
    CHECK(seen == want);
    CHECK(rig.bench.engine->ibs[0] == expected_gpcom(form_of(m), picture, true));
  }
  // Many jobs: the bridge's CPU ring (1024 dwords, 32 per job) and the unit ring wrap several times; the sequence numbers keep counting.
  for (uint32_t k = 0; k < 100; ++k) CHECK(rig.vcn1->submit(picture, (k & 1) != 0, 2000) == AmdVcn1Ring::Result::Ok);
  CHECK_EQ(rig.vcn1->jobs_completed(), 101);
  CHECK_EQ(rig.bridge.jobs_done(), 101);
  CHECK_EQ(rig.bench.engine->fences, 101);
  CHECK_EQ(rig.bench.engine->unknown, 0);
  CHECK_EQ(rig.bench.ring.outstanding(), 0);
  CHECK_EQ(rig.bench.time.total_delay_us(), 0);   // every fence was there at the first look
}

void test_bridge_failures() {
  // A stalled engine: the bridge waits the job timeout through the ITimeSource, AmdVcn1Ring's own wait then ends at once.
  {
    BridgeRig rig(VcnModel::Vcn20);
    rig.bench.engine->stalled = true;
    std::vector<uint64_t> clock;
    clock.push_back(rig.bridge.clock().now_us());
    CHECK(rig.vcn1->submit(ArrayView<const AmdVcn1Ring::Buffer>(kPicture, 8), true, 2000) == AmdVcn1Ring::Result::TimedOut);
    CHECK(rig.vcn1->wedged());
    CHECK(rig.vcn1->submit(ArrayView<const AmdVcn1Ring::Buffer>(kPicture, 8), true, 2000) == AmdVcn1Ring::Result::Wedged);
    CHECK_EQ(rig.bridge.jobs_failed(), 1);
    CHECK(rig.bridge.last_failure() == AmdVideoDecodeBridge::Failure::Timeout);
    const uint64_t waited = rig.bench.time.total_delay_us();
    CHECK(waited >= AmdVideoRing::kJobTimeoutUs && waited < AmdVideoRing::kJobTimeoutUs + 1000);
    CHECK_EQ(rig.bench.ring.outstanding(), 1);   // the job stays in flight for the family unit's hang recovery
    for (int k = 0; k < 5; ++k) {
      const uint64_t now = rig.bridge.clock().now_us();
      CHECK(now >= clock.back());
      clock.push_back(now);
    }
    // A new AmdVcn1Ring on the same bridge (after the family unit's reset) starts where the bridge's ring was consumed.
    rig.bench.engine->stalled = false;
    (void)rig.bench.ring.abandon_all();
    AmdVcn1Ring again(rig.bridge, rig.bridge.clock(), rig.bridge.ring_memory());
    CHECK(again.submit(ArrayView<const AmdVcn1Ring::Buffer>(kPicture, 8), true, 2000) == AmdVcn1Ring::Result::Ok);
    CHECK_EQ(rig.bridge.jobs_done(), 1);
    CHECK(rig.bridge.clock().now_us() >= clock.back());
  }
  // A detached ring: refused at once, nothing waited.
  {
    BridgeRig rig(VcnModel::Vcn30);
    rig.bench.ring.detach();
    CHECK(rig.vcn1->submit(ArrayView<const AmdVcn1Ring::Buffer>(kPicture, 8), true, 2000) == AmdVcn1Ring::Result::TimedOut);
    CHECK(rig.bridge.last_failure() == AmdVideoDecodeBridge::Failure::SubmitRefused);
    CHECK(rig.bridge.last_ring_status() == RingStatus::NotReady);
    CHECK_EQ(rig.bench.time.total_delay_us(), 0);
    CHECK_EQ(rig.bench.engine->jobs, 0);
  }
  // An address the unified package cannot carry: the IB is refused, nothing reaches the engine.
  {
    BridgeRig rig(VcnModel::Vcn40);
    const AmdVcn1Ring::Buffer far[1] = {{0x0, 0x0000'8000'0000'0000ull}};
    CHECK(rig.vcn1->submit(ArrayView<const AmdVcn1Ring::Buffer>(far, 1), false, 2000) == AmdVcn1Ring::Result::TimedOut);
    CHECK(rig.bridge.last_failure() == AmdVideoDecodeBridge::Failure::IbRefused);
    CHECK(rig.bridge.last_ib_error() == DecodeIbError::BadAddress);
    CHECK_EQ(rig.bench.engine->jobs, 0);
  }
  // Ring words that are not AmdVcn1Ring's framing: refused, and consumed.
  {
    BridgeRig rig(VcnModel::Vcn20);
    const AmdVcn1Ring::Memory& m = rig.bridge.ring_memory();
    m.ring.write32(0, 0xC0001234u);
    m.ring.write32(4, 0);
    rig.bridge.write(AmdVideoDecodeBridge::kWptrRegister, 2);
    CHECK(rig.bridge.last_failure() == AmdVideoDecodeBridge::Failure::RingMalformed);
    CHECK_EQ(rig.bridge.read(AmdVideoDecodeBridge::kRptrRegister), 2);
    CHECK_EQ(rig.bridge.read(0x1234), 0);
    // A job without its IB, and one whose IB is not the bridge's.
    DecodeRingRegs r;
    CHECK(decode_ring_regs(VcnModel::Vcn10, AmdVideoDecodeBridge::kVcn10Segment1, &r));
    uint32_t start = 0, end = 0, fence = 0;
    CHECK(gpcom_value(r, DecodeCommand::PacketStart, &start) && gpcom_value(r, DecodeCommand::PacketEnd, &end) &&
          gpcom_value(r, DecodeCommand::Fence, &fence));
    auto run = [&](std::vector<uint32_t> words) {
      const uint32_t at = rig.bridge.read(AmdVideoDecodeBridge::kRptrRegister);
      for (size_t k = 0; k < words.size(); ++k) m.ring.write32(((at + k) % AmdVideoDecodeBridge::kRingDwords) * 4, words[k]);
      rig.bridge.write(AmdVideoDecodeBridge::kWptrRegister, static_cast<uint32_t>((at + words.size()) % AmdVideoDecodeBridge::kRingDwords));
    };
    const uint64_t fa = m.fence_gpu_address;
    run({packet0(r.cmd), start, packet0(r.context_id), 1, packet0(r.data0), lo(fa), packet0(r.data1), hi(fa) & 0xFF, packet0(r.cmd), fence,
         packet0(r.cmd), end});
    CHECK(rig.bridge.last_failure() == AmdVideoDecodeBridge::Failure::RingMalformed);
    CHECK_EQ(rig.bridge.jobs_failed(), 2);
    run({packet0(r.cmd), start, packet0(r.ib_vmid), 0, packet0(r.ib_low), 0x1000, packet0(r.ib_high), 0, packet0(r.ib_size), 16,
         packet0(r.context_id), 1, packet0(r.data0), lo(fa), packet0(r.data1), hi(fa) & 0xFF, packet0(r.cmd), fence, packet0(r.cmd), end});
    CHECK_EQ(rig.bridge.jobs_failed(), 3);
    run({packet0(r.cmd), start});   // half a job, then a wrap of the pointer by an odd count
    CHECK_EQ(rig.bridge.jobs_failed(), 4);
    rig.bridge.write(0x1234, 5);   // any other register: nothing
    CHECK_EQ(rig.bridge.jobs_failed(), 4);
    CHECK_EQ(rig.bench.engine->jobs, 0);
  }
  // Set-up refusals and out of memory.
  {
    Bench b(VcnModel::Vcn20);
    AmdVideoDecodeBridge bridge(b.time);
    AmdVideoDecodeBridgeConfig c;
    c.model = VcnModel::Vcn20;
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);   // no ring
    c.ring = &b.ring;
    c.model = VcnModel::Vcn40;                                   // a decode ring for a unified engine
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);
    c.model = VcnModel::None;
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);
    c.model = VcnModel::Vcn30;
    c.instance = 1;                                              // 10.9: instance 0 only
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);
    c.instance = 0;
    c.job_timeout_us = 0;
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);
    c.job_timeout_us = AmdVideoRing::kJobTimeoutUs;
    const uint64_t before = b.arena.live_device_allocations();
    for (uint32_t k = 0; k < 4; ++k) {
      b.arena.fail_after(k, false);
      CHECK(bridge.init(b.arena, c) == BridgeStatus::NoMemory);
      b.arena.clear_failures();
      CHECK_EQ(b.arena.live_device_allocations(), before);
    }
    CHECK(bridge.init(b.arena, c) == BridgeStatus::Ok);
    CHECK(bridge.init(b.arena, c) == BridgeStatus::BadConfig);   // once
    Bench u(VcnModel::Vcn40);
    AmdVideoDecodeBridge unified(u.time);
    c.ring = &u.ring;
    c.model = VcnModel::Vcn20;                                   // a unified ring for a decode-ring engine
    CHECK(unified.init(u.arena, c) == BridgeStatus::BadConfig);
    c.model = VcnModel::Vcn40;
    c.instance = 1;
    CHECK(unified.init(u.arena, c) == BridgeStatus::BadConfig);
    c.model = VcnModel::Vcn50;                                   // 10.9 steers only on 3.0 and 4.0
    CHECK(unified.init(u.arena, c) == BridgeStatus::Ok);
  }
}

// Two threads with an AmdVcn1Ring each on two bridges of the same unit ring: the ring's lock keeps the jobs apart.
void test_bridge_threads() {
  Bench b(VcnModel::Vcn20);
  AmdVideoDecodeBridge first(b.time), second(b.time);
  AmdVideoDecodeBridgeConfig c;
  c.model = VcnModel::Vcn20;
  c.ring = &b.ring;
  CHECK(first.init(b.arena, c) == BridgeStatus::Ok && second.init(b.arena, c) == BridgeStatus::Ok);
  AmdVcn1Ring r1(first, first.clock(), first.ring_memory()), r2(second, second.clock(), second.ring_memory());
  std::atomic<int> bad{0};
  auto work = [&](AmdVcn1Ring* r) {
    for (int k = 0; k < 200; ++k)
      if (r->submit(ArrayView<const AmdVcn1Ring::Buffer>(kPicture, 8), true, 2000) != AmdVcn1Ring::Result::Ok) ++bad;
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
  bool map_registers(uint64_t physical, uint64_t length, MmioRegion* region) override {
    if (physical < physical_base || length > size || physical - physical_base > size - length) return false;
    *region = MmioRegion(reinterpret_cast<uint64_t>(host + (physical - physical_base)), length);
    return true;
  }
};

uint32_t word(const uint8_t* p, uint64_t offset) { uint32_t v; memcpy(&v, p + offset, 4); return v; }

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

// The engine around the device: the work memory, the unit ring of the model, and a stand-in for the firmware that "decodes" an H.264
// picture by writing the CPU decoder's picture for it into the target as linear NV12 (pitch and chroma offset from the decode message,
// rvcn_dec_message_decode_t), and does nothing for any other stream type.
struct DeviceRig {
  static constexpr uint64_t kGpuBase = 0x4'0000'0000ull, kPhysicalBase = 0xE000'0000ull, kArena = 48ull << 20;
  Bench bench;
  std::vector<uint8_t> arena;
  FakeMapper mapper;
  const Reference* reference = nullptr;
  bool write_pictures = true;
  std::map<uint32_t, uint64_t> buffer;
  int creates = 0, destroys = 0, decodes = 0, session_decodes = 0, problems = 0;

  explicit DeviceRig(VcnModel m) : bench(m), arena(kArena) {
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
  AmdVideoCodecDeviceConfig config(IpVersion vcn) {
    AmdVideoCodecDeviceConfig c;
    c.vcn = vcn;
    c.ring = &bench.ring;
    c.mapper = &mapper;
    c.work_gpu = kGpuBase;
    c.work_physical = kPhysicalBase;
    c.work_bytes = arena.size();
    return c;
  }
  void on_buffer(uint32_t command, uint64_t address) {
    buffer[command] = address;
    if (command != 0) return;
    const uint8_t* m = translate(address, 40);
    if (!m) { ++problems; return; }
    const uint32_t type = word(m, 12);
    if (type == 0) { ++creates; session_decodes = 0; }
    if (type == 2) ++destroys;
  }
  void on_start() {
    const uint8_t* m = translate(buffer[0], 1360);
    if (!m) { ++problems; return; }
    if (word(m, 12) != 1) return;   // a create or destroy (unified form: every package comes here)
    const uint32_t dec = 56;
    const uint32_t k = static_cast<uint32_t>(session_decodes++);
    ++decodes;
    if (!write_pictures || !reference || word(m, dec) != 7) return;   // only H.264 (RDECODE_CODEC_H264_PERF)
    const auto frame = reference->i420.find(int64_t{k} * 1000);
    const uint32_t dt_size = word(m, dec + 24), pitch = word(m, dec + 100), chroma_offset = word(m, dec + 144);
    uint8_t* target = translate(buffer[2], dt_size);
    if (frame == reference->i420.end() || !target) { ++problems; return; }
    const VideoFormat& fmt = reference->format.at(int64_t{k} * 1000);
    const std::vector<uint8_t>& yuv = frame->second;
    const uint32_t cw = fmt.chroma_width(), ch = fmt.chroma_height();
    if (uint64_t{pitch} * fmt.height > dt_size || chroma_offset + uint64_t{pitch} * ch > dt_size) { ++problems; return; }
    for (uint32_t y = 0; y < fmt.height; ++y) memcpy(target + uint64_t{pitch} * y, yuv.data() + uint64_t{y} * fmt.width, fmt.width);
    const uint8_t* u = yuv.data() + uint64_t{fmt.width} * fmt.height;
    const uint8_t* v = u + uint64_t{cw} * ch;
    for (uint32_t y = 0; y < ch; ++y)
      for (uint32_t x = 0; x < cw; ++x) {
        target[chroma_offset + uint64_t{pitch} * y + 2 * x] = u[uint64_t{y} * cw + x];
        target[chroma_offset + uint64_t{pitch} * y + 2 * x + 1] = v[uint64_t{y} * cw + x];
      }
  }
};

DecoderConfig h264_config() {
  DecoderConfig c;
  c.codec = VideoCodec::H264;
  c.output = PixelFormat::I420;
  return c;
}

void test_device_refusals() {
  DeviceRig rig(VcnModel::Vcn20);
  AmdVideoCodecDevice device(rig.bench.arena, rig.bench.time);
  CHECK(device.info().hardware_engine && !device.info().accelerated);
  CHECK_EQ(device.info().accelerated_decode_codecs, 0);
  CHECK(device.can_decode(VideoCodec::H264) && device.can_decode(VideoCodec::Av1));   // on the CPU
  CHECK(strstr(device.engine_summary(), "not set up") != nullptr);
  UniquePointer<IVideoDecoder> cpu = device.create_decoder(h264_config());
  CHECK(static_cast<bool>(cpu));
  cpu.reset();

  AmdVideoCodecDeviceConfig c = rig.config(IpVersion{0, 0, 0});
  CHECK(device.enable_decode(c) == DecodeEnable::BadConfig);   // no table
  c = rig.config(IpVersion{2, 0, 0});
  c.codec_disable_mask = kCodecDisableH264;
  CHECK(device.enable_decode(c) == DecodeEnable::NoDecode);
  CHECK((device.engine_decode_codecs() & codec_mask(VideoCodec::H264)) == 0);
  c = rig.config(IpVersion{2, 0, 0});
  c.ring = nullptr;
  CHECK(device.enable_decode(c) == DecodeEnable::BadConfig);
  c = rig.config(IpVersion{4, 0, 0});                          // a decode ring for a unified engine
  CHECK(device.enable_decode(c) == DecodeEnable::BadConfig);
  c = rig.config(IpVersion{2, 0, 0});
  c.mapper = nullptr;
  CHECK(device.enable_decode(c) == DecodeEnable::BadConfig);
  c = rig.config(IpVersion{2, 0, 0});
  c.work_gpu += 1;                                             // not page aligned
  CHECK(device.enable_decode(c) == DecodeEnable::BadConfig);
  CHECK(!device.decode_running() && device.bridge() == nullptr);
  CHECK_EQ(device.info().accelerated_decode_codecs, 0);
  for (DecodeEnable e : {DecodeEnable::Enabled, DecodeEnable::BadConfig, DecodeEnable::NoMemory, DecodeEnable::NoDecode, DecodeEnable::TestFailed,
                         DecodeEnable::EngineFailed})
    CHECK(strcmp(decode_enable_name(e), "unknown") != 0);
}

void test_device_failing_engine(bool hangs) {
  DeviceRig rig(VcnModel::Vcn20);
  rig.write_pictures = false;
  rig.bench.engine->stalled = hangs;
  AmdVideoCodecDevice device(rig.bench.arena, rig.bench.time);
  const DecodeEnable result = device.enable_decode(rig.config(IpVersion{2, 0, 0}));
  CHECK(result == (hangs ? DecodeEnable::EngineFailed : DecodeEnable::TestFailed));
  CHECK_EQ(device.info().accelerated_decode_codecs, 0);
  CHECK(!device.decode_running());
  CHECK(strstr(device.engine_summary(), "CPU") != nullptr);
  if (hangs) {
    CHECK(rig.bench.time.total_delay_us() >= AmdVideoRing::kJobTimeoutUs);   // one job's timeout, then the test gave up
    CHECK(rig.bench.time.total_delay_us() < 2 * AmdVideoRing::kJobTimeoutUs);
  } else {
    CHECK(rig.creates == 1 && rig.decodes >= 1 && rig.destroys == 1);   // the test ran until the first wrong picture, then closed its session
  }
  UniquePointer<IVideoDecoder> cpu = device.create_decoder(h264_config());
  CHECK(static_cast<bool>(cpu));
  CHECK(rig.creates == (hangs ? 0 : 1));   // on the CPU: nothing reaches the engine
}

void test_device_decodes(VcnModel model, IpVersion vcn, bool signature) {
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

  DeviceRig rig(model);
  rig.reference = &ref;
  AmdVideoCodecDevice device(rig.bench.arena, rig.bench.time);
  AmdVideoCodecDeviceConfig c = rig.config(vcn);
  c.signature = signature;
  CHECK(device.enable_decode(c) == DecodeEnable::Enabled);
  CHECK_EQ(rig.problems, 0);
  CHECK_EQ(rig.bench.engine->unknown, 0);
  CHECK(device.decode_running());
  // H.264 passed; the stand-in fails every other codec's test, so they stay on the CPU (the ring kept working).
  CHECK_EQ(device.info().accelerated_decode_codecs, codec_mask(VideoCodec::H264));
  CHECK(!device.info().accelerated);
  CHECK((device.engine_decode_codecs() & codec_mask(VideoCodec::H264)) != 0);
  CHECK((device.engine_decode_codecs() & codec_mask(VideoCodec::Hevc)) != 0);
  CHECK(strstr(device.engine_summary(), "on the engine: H.264") != nullptr);
  CHECK(device.bridge() && device.bridge()->jobs_failed() == 0 && device.bridge()->jobs_done() > 0);

  // A session through the engine: the self-test stream again, every picture from the engine, equal to the CPU's.
  const int creates = rig.creates, decodes = rig.decodes;
  UniquePointer<IVideoDecoder> session = device.create_decoder(h264_config());
  CHECK(static_cast<bool>(session));
  // A second session while the first holds the engine's work memory: on the CPU.
  UniquePointer<IVideoDecoder> second = device.create_decoder(h264_config());
  CHECK(static_cast<bool>(second));
  std::vector<std::vector<uint8_t>> pictures;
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
  std::vector<std::vector<uint8_t>> cpu_pictures;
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
  CHECK_EQ(rig.creates, creates + 1);                                     // only the first session went to the engine
  CHECK_EQ(rig.decodes, decodes + int(AmdVcnSelfTest::kPictures));
  session.reset();
  second.reset();
  CHECK_EQ(rig.problems, 0);
  CHECK_EQ(rig.bench.engine->unknown, 0);
  // Other codecs go to the CPU.
  DecoderConfig vp9;
  vp9.codec = VideoCodec::Vp9;
  CHECK(static_cast<bool>(device.create_decoder(vp9)));
  device.disable_decode();
  CHECK(!device.decode_running() && device.info().accelerated_decode_codecs == 0);
  CHECK(strstr(device.engine_summary(), "given up") != nullptr);
  const int after = rig.creates;
  CHECK(static_cast<bool>(device.create_decoder(h264_config())));
  CHECK_EQ(rig.creates, after);
  // Enabled again (after the family unit restarted the engine): the same result.
  CHECK(device.enable_decode(c) == DecodeEnable::Enabled);
  CHECK_EQ(device.info().accelerated_decode_codecs, codec_mask(VideoCodec::H264));
  device.shutdown();
  CHECK(!device.decode_running());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_ib_regs();
  test_ib_forms();
  test_ib_refusals();
  test_ib_truncation_and_flips();
  for (VcnModel m : {VcnModel::Vcn10, VcnModel::Vcn20, VcnModel::Vcn25, VcnModel::Vcn30}) test_bridge_jobs(m, false);
  for (VcnModel m : {VcnModel::Vcn40, VcnModel::Vcn50}) {
    test_bridge_jobs(m, false);
    test_bridge_jobs(m, true);
  }
  test_bridge_failures();
  test_bridge_threads();
  test_device_refusals();
  test_device_failing_engine(false);
  test_device_failing_engine(true);
  test_device_decodes(VcnModel::Vcn20, IpVersion{2, 0, 0}, false);
  test_device_decodes(VcnModel::Vcn40, IpVersion{4, 0, 0}, true);
  if (g_failed) {
    printf("AmdVideoCodecDeviceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("AmdVideoCodecDeviceTest: all passed\n");
  return 0;
}
