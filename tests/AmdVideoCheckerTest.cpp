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

// Host test of the AMD video command-stream checkers (AmdVideoChecker) against docs/Hardware/AMD/VideoCodecs.md sections 10.4, 10.5,
// 10.8.3, 10.8.4 and 10.9: Mesa-shaped IBs that pass (with the relocated addresses checked), each rule broken once, every truncated IB
// and every single-bit flip of a valid IB and message (never out of bounds; sessions never leak), and several threads submitting to the
// shared session tables at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdVideoResolver.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoChecker.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"

using namespace hardware::amd_video;
using amd_video_test::FakeAmdVideoRelocs;
using amd_video_test::FakeAmdVideoResolver;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)
#define CHECK_STATUS(expr, expected) do { const CheckStatus s_ = (expr); if (s_ != (expected)) { printf("FAILED line %d: %s = %s, expected %s\n", __LINE__, #expr, check_status_name(s_), check_status_name(expected)); ++g_failed; } } while (0)

namespace {

using Ib = std::vector<uint32_t>;
ArrayView<uint32_t> view(Ib& ib) { return ArrayView<uint32_t>(ib.data(), ib.size()); }
ArrayView<const uint32_t> cview(const Ib& ib) { return ArrayView<const uint32_t>(ib.data(), ib.size()); }

// ------------------------------------------------------------------------------------------------------------------------------------
// UVD (10.4)

constexpr uint32_t kCmd = 0x3BC3, kData0 = 0x3BC4, kData1 = 0x3BC5, kEngineCntl = 0x3BC6, kNoOp = 0x3BFF;
constexpr uint64_t kVcpu = 0x10000000;   // the VCPU buffer: segment 1

// The process's buffers: user address -> device address.
constexpr uint64_t kMsgVa = 0x100000, kFbVa = 0x200000, kBsVa = 0x300000, kDpbVa = 0x400000, kTargetVa = 0x8000000, kCtxVa = 0x9000000;

struct UvdWorld {
  FakeAmdVideoResolver resolver;
  size_t msg = 0;
  UvdWorld() {
    msg = resolver.map(kMsgVa, 4096, 0x10100000);
    resolver.map(kFbVa, 4096, 0x10200000);
    resolver.map(kBsVa, 0x100000, 0x50000000);
    resolver.map(kDpbVa, 64 << 20, 0x20000000);
    resolver.map(kTargetVa, 8 << 20, 0x30000000);
    resolver.map(kCtxVa, 8 << 20, 0x38000000);
  }
  // A create (0), decode (1) or destroy (2) message for `handle`; decode: H.264 1280x720, 4 references, the exact DPB minimum.
  void message(uint32_t type, uint32_t handle, uint32_t stream = 0) {
    resolver.mapping(msg).cpu.assign(4096, 0);
    resolver.put32s(msg, 0, {3556, type, handle});
    if (type != 1) return;
    resolver.put32(msg, 4 * 4, stream);
    resolver.put32(msg, 6 * 4, 1280);
    resolver.put32(msg, 7 * 4, 720);
    resolver.put32(msg, 9 * 4, 8473600);
    resolver.put32(msg, 28 * 4, 1280);
    resolver.put32(msg, 61 * 4, 3u << 16);
  }
};

void buffer_cmd(Ib& ib, uint64_t va, uint32_t command) {
  ib.insert(ib.end(), {packet0(kData0), static_cast<uint32_t>(va), packet0(kData1), static_cast<uint32_t>(va >> 32), packet0(kCmd),
                       command << 1});
}
void finish(Ib& ib) {
  ib.insert(ib.end(), {packet0(kEngineCntl), 1});
  while (ib.size() % 16 != 0) {
    if (ib.size() % 16 == 15) ib.push_back(kPacket2);
    else ib.insert(ib.end(), {packet0(kNoOp), 0});
  }
}
Ib create_ib() {
  Ib ib;
  buffer_cmd(ib, kMsgVa, 0);
  buffer_cmd(ib, kFbVa, 3);
  finish(ib);
  return ib;
}
Ib decode_ib() {
  Ib ib;
  buffer_cmd(ib, kMsgVa, 0);
  buffer_cmd(ib, kDpbVa, 1);
  buffer_cmd(ib, kTargetVa, 2);
  buffer_cmd(ib, kBsVa, 0x100);
  buffer_cmd(ib, kFbVa, 3);
  finish(ib);
  return ib;
}

void test_uvd_config() {
  UvdCheckConfig c;
  CHECK(uvd_check_config(UvdModel::Uvd42, kVcpu, false, &c));
  CHECK(c.cmd == kCmd && c.data0 == kData0 && c.data1 == kData1 && c.engine_cntl == kEngineCntl && c.no_op == kNoOp);
  CHECK(c.segment_rule && c.vcpu_buffer == kVcpu);
  CHECK(uvd_check_config(UvdModel::Uvd31, kVcpu, false, &c) && c.segment_rule);
  CHECK(uvd_check_config(UvdModel::Uvd60, kVcpu, true, &c) && !c.segment_rule && c.context_buffer);
  CHECK(!uvd_check_config(UvdModel::Uvd70, kVcpu, false, &c));
  CHECK(!uvd_check_config(UvdModel::None, kVcpu, false, &c));
}

void test_uvd_flow() {
  UvdWorld world;
  UvdCheckConfig config;
  CHECK(uvd_check_config(UvdModel::Uvd42, kVcpu, false, &config));
  UvdSessionTable sessions(10);
  constexpr uint64_t kOwner = 1, kOther = 2;

  // Create: the message and feedback addresses are replaced by their device addresses.
  world.message(0, 0x1234);
  Ib ib = create_ib();
  CHECK_EQ(ib.size(), 16);
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, kOwner), CheckStatus::Ok);
  CHECK_EQ(ib[1], 0x10100000);
  CHECK_EQ(ib[3], 0);
  CHECK_EQ(ib[7], 0x10200000);
  CHECK_EQ(sessions.live(), 1);
  // The same handle again: in use.
  ib = create_ib();
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, kOwner), CheckStatus::HandleInUse);

  // Decode with the exact minimums.
  world.message(1, 0x1234);
  ib = decode_ib();
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, kOwner), CheckStatus::Ok);
  CHECK_EQ(ib[7], 0x20000000);
  CHECK_EQ(ib[13], 0x30000000);
  CHECK_EQ(ib[19], 0x50000000);
  // Another process may not use the handle.
  ib = decode_ib();
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, kOther), CheckStatus::BadHandle);
  // Unknown handle.
  world.message(1, 0x9999);
  ib = decode_ib();
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, kOwner), CheckStatus::BadHandle);
  // A DPB size in the message one byte below the minimum.
  world.message(1, 0x1234);
  world.resolver.put32(world.msg, 9 * 4, 8473599);
  ib = decode_ib();
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, kOwner), CheckStatus::BadDpb);
  // The DPB buffer mapped with fewer bytes than the message's DPB size.
  world.message(1, 0x1234);
  ib = decode_ib();
  ib[7] = static_cast<uint32_t>(kDpbVa + (64 << 20) - 8473599);
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, kOwner), CheckStatus::TooSmall);
  // Target smaller than pitch x height x 3/2.
  ib = decode_ib();
  ib[13] = static_cast<uint32_t>(kTargetVa + (8 << 20) - 1382399);
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, kOwner), CheckStatus::TooSmall);
  // A context buffer before any decode message sized it is never big enough.
  {
    world.message(0, 0x777);
    Ib c;
    buffer_cmd(c, kMsgVa, 0);
    buffer_cmd(c, kCtxVa, 0x206);
    finish(c);
    CHECK_STATUS(uvd_check_ib(view(c), config, world.resolver, sessions, kOwner), CheckStatus::TooSmall);
    CHECK_EQ(sessions.live(), 2);   // as the reference driver: the create message took its slot before the failure
    world.message(2, 0x777);
    c = create_ib();
    CHECK_STATUS(uvd_check_ib(view(c), config, world.resolver, sessions, kOwner), CheckStatus::Ok);
    CHECK_EQ(sessions.live(), 1);
  }
  // Destroy frees the handle.
  world.message(2, 0x1234);
  ib = create_ib();
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, kOwner), CheckStatus::Ok);
  CHECK_EQ(sessions.live(), 0);
}

void test_uvd_rules() {
  UvdWorld world;
  UvdCheckConfig config;
  CHECK(uvd_check_config(UvdModel::Uvd42, kVcpu, false, &config));
  UvdSessionTable sessions(10);
  world.message(0, 1);
  Ib ib = create_ib();
  ib.pop_back();
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, 1), CheckStatus::BadLength);
  // A packet whose values run past the end of the IB.
  ib = Ib(16, kPacket2);
  ib[15] = packet0(kNoOp, 3);
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, 1), CheckStatus::BadLength);
  // Packet types 1 and 3.
  ib = create_ib();
  ib[0] = 0x40000000 | kData0;
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, 1), CheckStatus::BadPacket);
  ib = create_ib();
  ib[0] = 0xC0000000 | kData0;
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, 1), CheckStatus::BadPacket);
  // A register off the whitelist.
  ib = create_ib();
  ib[0] = packet0(kData0 + 0x10);
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, 1), CheckStatus::BadRegister);
  // A command the checker does not know.
  ib = create_ib();
  ib[11] = 5 << 1;
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, 1), CheckStatus::BadCommand);
  CHECK_EQ(sessions.live(), 1);
  sessions.release_owner(1);
  CHECK_EQ(sessions.live(), 0);
  // A buffer before the message.
  {
    Ib b;
    buffer_cmd(b, kFbVa, 3);
    buffer_cmd(b, kMsgVa, 0);
    finish(b);
    CHECK_STATUS(uvd_check_ib(view(b), config, world.resolver, sessions, 1), CheckStatus::MessageFirst);
  }
  // No message at all; an empty IB.
  {
    Ib b(16, kPacket2);
    CHECK_STATUS(uvd_check_ib(view(b), config, world.resolver, sessions, 1), CheckStatus::NoMessage);
    Ib empty;
    CHECK_STATUS(uvd_check_ib(view(empty), config, world.resolver, sessions, 1), CheckStatus::NoMessage);
  }
  // CMD without DATA0/DATA1 before it.
  {
    Ib b = {packet0(kCmd), 0};
    finish(b);
    CHECK_STATUS(uvd_check_ib(view(b), config, world.resolver, sessions, 1), CheckStatus::BadCommand);
  }
  // Unmapped address.
  ib = create_ib();
  ib[1] = 0x7000;
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, 1), CheckStatus::Unmapped);
  // A message not 64-byte aligned.
  ib = create_ib();
  ib[1] = static_cast<uint32_t>(kMsgVa + 0x20);
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, 1), CheckStatus::BadMessage);   // 4064 bytes left: size passes
  // Message and feedback outside the VCPU buffer's segment; a buffer crossing 256 MB.
  {
    UvdWorld w2;
    w2.resolver.mapping(w2.msg).device = 0x20100000;
    w2.message(0, 1);
    Ib b = create_ib();
    CHECK_STATUS(uvd_check_ib(view(b), config, w2.resolver, sessions, 1), CheckStatus::Segment);
    // UVD 6: no segment rule.
    UvdCheckConfig six;
    CHECK(uvd_check_config(UvdModel::Uvd60, kVcpu, false, &six));
    b = create_ib();
    CHECK_STATUS(uvd_check_ib(view(b), six, w2.resolver, sessions, 1), CheckStatus::Ok);
    sessions.release_owner(1);
  }
  {
    UvdWorld w3;
    w3.resolver.mapping(2).device = 0x5FFFF000;   // bitstream crosses 0x60000000
    w3.message(1, 0x42);
    world.message(0, 0x42);
    Ib c = create_ib();
    CHECK_STATUS(uvd_check_ib(view(c), config, world.resolver, sessions, 1), CheckStatus::Ok);
    Ib d = decode_ib();
    CHECK_STATUS(uvd_check_ib(view(d), config, w3.resolver, sessions, 1), CheckStatus::Segment);
    sessions.release_owner(1);
  }
  // Zero handle; unknown message type; message the CPU cannot read.
  world.message(0, 0);
  ib = create_ib();
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, 1), CheckStatus::BadHandle);
  world.message(3, 1);
  ib = create_ib();
  CHECK_STATUS(uvd_check_ib(view(ib), config, world.resolver, sessions, 1), CheckStatus::BadMessage);
  {
    UvdWorld w4;
    w4.message(1, 9);
    w4.resolver.limit_cpu(w4.msg, 100);   // msg[59] and msg[61] are not visible
    Ib d = decode_ib();
    CHECK_STATUS(uvd_check_ib(view(d), config, w4.resolver, sessions, 1), CheckStatus::BadMessage);
  }
  // Full table.
  {
    UvdSessionTable small(2);
    for (uint32_t h = 1; h <= 2; ++h) {
      world.message(0, h);
      Ib c = create_ib();
      CHECK_STATUS(uvd_check_ib(view(c), config, world.resolver, small, 1), CheckStatus::Ok);
    }
    world.message(0, 3);
    Ib c = create_ib();
    CHECK_STATUS(uvd_check_ib(view(c), config, world.resolver, small, 1), CheckStatus::NoFreeHandle);
    CHECK_EQ(small.max_sessions(), 2);
    UvdSessionTable huge(1000);
    CHECK_EQ(huge.max_sessions(), kUvdMaxSessions);
  }
}

void test_uvd_messages() {
  UvdWorld world;
  UvdCheckConfig config;
  CHECK(uvd_check_config(UvdModel::Uvd60, kVcpu, false, &config));
  UvdSessionTable sessions(40);
  world.message(0, 7);
  Ib c = create_ib();
  CHECK_STATUS(uvd_check_ib(view(c), config, world.resolver, sessions, 1), CheckStatus::Ok);
  auto run = [&](auto setup) {
    world.message(1, 7);
    setup();
    Ib d = decode_ib();
    return uvd_check_ib(view(d), config, world.resolver, sessions, 1);
  };
  auto put = [&](uint32_t dword, uint32_t value) { world.resolver.put32(world.msg, dword * 4, value); };
  CHECK_STATUS(run([] {}), CheckStatus::Ok);
  CHECK_STATUS(run([&] { put(6, 15); }), CheckStatus::BadDimensions);
  CHECK_STATUS(run([&] { put(7, 4097); }), CheckStatus::BadDimensions);
  CHECK_STATUS(run([&] { put(28, 1279); }), CheckStatus::BadDimensions);
  CHECK_STATUS(run([&] { put(28, 4100); }), CheckStatus::BadDimensions);
  CHECK_STATUS(run([&] { put(4, 2); }), CheckStatus::BadCodec);
  CHECK_STATUS(run([&] { put(61, 17u << 16); }), CheckStatus::BadDpb);   // 18 references
  // VC-1: image x 3 + 80 x 46 x 128 + 80 x 64 + 80 x 128 + align(80 x 7 x 16, 64) = 4147200 + 471040 + 5120 + 10240 + 8960.
  CHECK_STATUS(run([&] { put(4, 1), put(9, 4642560); }), CheckStatus::Ok);
  CHECK_STATUS(run([&] { put(4, 1), put(9, 4642559); }), CheckStatus::BadDpb);
  // MPEG-2: image x 3; MPEG-4: + 80 x 46 x 64 + align(80 x 46 x 32, 64); MJPEG: 0.
  CHECK_STATUS(run([&] { put(4, 3), put(9, 4147200); }), CheckStatus::Ok);
  CHECK_STATUS(run([&] { put(4, 3), put(9, 4147199); }), CheckStatus::BadDpb);
  CHECK_STATUS(run([&] { put(4, 4), put(9, 4147200 + 235520 + 117760); }), CheckStatus::Ok);
  CHECK_STATUS(run([&] { put(4, 4), put(9, 4147200 + 235520 + 117759); }), CheckStatus::BadDpb);
  CHECK_STATUS(run([&] { put(4, 8), put(9, 0); }), CheckStatus::Ok);
  // H.264 perf without the context buffer: as H.264.
  CHECK_STATUS(run([&] { put(4, 7); }), CheckStatus::Ok);
  // HEVC 1280x720, msg[59] = 2 -> 4 references: image = align(1280 x 720 x 3/2, 256) = 1382400; DPB 5529600; context
  // (1535 / 16) x (975 / 16) x 16 x 4 + 52 KiB = 95 x 60 x 64 + 53248 = 418048. The IB has no context command, so only the DPB counts.
  CHECK_STATUS(run([&] { put(4, 16), put(59, 2), put(9, 5529600); }), CheckStatus::Ok);
  CHECK_STATUS(run([&] { put(4, 16), put(59, 2), put(9, 5529599); }), CheckStatus::BadDpb);
  CHECK_STATUS(run([&] { put(4, 16), put(59, 16), put(9, 0xFFFFFFFF); }), CheckStatus::BadDpb);   // 18 references
  // With a context buffer command: HEVC needs 418048 bytes there.
  {
    world.message(1, 7);
    put(4, 16), put(59, 2), put(9, 5529600);
    Ib d;
    buffer_cmd(d, kMsgVa, 0);
    buffer_cmd(d, kCtxVa + (8 << 20) - 418048, 0x206);
    finish(d);
    CHECK_STATUS(uvd_check_ib(view(d), config, world.resolver, sessions, 1), CheckStatus::Ok);
    d.clear();
    buffer_cmd(d, kMsgVa, 0);
    buffer_cmd(d, kCtxVa + (8 << 20) - 418047, 0x206);
    finish(d);
    CHECK_STATUS(uvd_check_ib(view(d), config, world.resolver, sessions, 1), CheckStatus::TooSmall);
  }
  // H.264 perf with the context buffer: the DPB drops the MB context and IT surface (5529600), the context needs 80 x 46 x 4 x 192.
  {
    UvdCheckConfig ctx = config;
    ctx.context_buffer = true;
    world.message(1, 7);
    put(4, 7), put(9, 5529600);
    auto build = [] {
      Ib d;
      buffer_cmd(d, kMsgVa, 0);
      buffer_cmd(d, kCtxVa + (8 << 20) - 2826240, 0x206);
      finish(d);
      return d;
    };
    Ib d = build();
    CHECK_STATUS(uvd_check_ib(view(d), ctx, world.resolver, sessions, 1), CheckStatus::Ok);
    d = build();
    CHECK_STATUS(uvd_check_ib(view(d), config, world.resolver, sessions, 1), CheckStatus::BadDpb);
  }
  // IT scaling table: 992 bytes.
  {
    world.message(1, 7);
    Ib d;
    buffer_cmd(d, kMsgVa, 0);
    buffer_cmd(d, kCtxVa + (8 << 20) - 992, 0x204);
    finish(d);
    CHECK_STATUS(uvd_check_ib(view(d), config, world.resolver, sessions, 1), CheckStatus::Ok);
    // A checked IB holds device addresses: checking it again finds nothing mapped there.
    CHECK_STATUS(uvd_check_ib(view(d), config, world.resolver, sessions, 1), CheckStatus::Unmapped);
    d.clear();
    buffer_cmd(d, kMsgVa, 0);
    buffer_cmd(d, kCtxVa + (8 << 20) - 991, 0x204);
    finish(d);
    CHECK_STATUS(uvd_check_ib(view(d), config, world.resolver, sessions, 1), CheckStatus::TooSmall);
  }
}

void test_uvd_fuzz() {
  UvdWorld world;
  UvdCheckConfig config;
  CHECK(uvd_check_config(UvdModel::Uvd42, kVcpu, false, &config));
  UvdSessionTable sessions(10);
  world.message(0, 5);
  Ib c = create_ib();
  CHECK_STATUS(uvd_check_ib(view(c), config, world.resolver, sessions, 1), CheckStatus::Ok);
  world.message(1, 5);
  const Ib good = decode_ib();
  // Every truncation: refused (16-dword multiples that cut the IB lose its message or its commands' buffers only when they apply).
  for (size_t n = 0; n < good.size(); ++n) {
    Ib t(good.begin(), good.begin() + static_cast<long>(n));
    const CheckStatus s = uvd_check_ib(view(t), config, world.resolver, sessions, 1);
    if (n % 16 != 0) CHECK_STATUS(s, CheckStatus::BadLength);
    if (n == 0) CHECK_STATUS(s, CheckStatus::NoMessage);
  }
  // Every single-bit flip of the IB and of the message: no crash, and the session table holds only what creates added.
  uint32_t accepted = 0;
  for (size_t bit = 0; bit < good.size() * 32; ++bit) {
    Ib f = good;
    f[bit / 32] ^= 1u << (bit % 32);
    accepted += uvd_check_ib(view(f), config, world.resolver, sessions, 1) == CheckStatus::Ok;
  }
  for (size_t bit = 0; bit < 64 * 32; ++bit) {
    world.message(1, 5);
    uint8_t* m = world.resolver.mapping(world.msg).cpu.data();
    m[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    Ib d = good;
    accepted += uvd_check_ib(view(d), config, world.resolver, sessions, 1) == CheckStatus::Ok;
  }
  CHECK(accepted > 0);
  CHECK(sessions.live() <= 10);
}

void test_uvd_threads() {
  UvdCheckConfig config;
  CHECK(uvd_check_config(UvdModel::Uvd60, kVcpu, false, &config));
  UvdSessionTable sessions(40);
  constexpr int kThreads = 8, kRounds = 200;
  std::vector<std::thread> threads;
  int errors[kThreads] = {};
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      UvdWorld world;   // each thread's own process
      for (int round = 0; round < kRounds; ++round) {
        const uint32_t handle = static_cast<uint32_t>(t * 1000 + round + 1);
        world.message(0, handle);
        Ib c = create_ib();
        errors[t] += uvd_check_ib(view(c), config, world.resolver, sessions, static_cast<uint64_t>(t + 1)) != CheckStatus::Ok;
        world.message(1, handle);
        Ib d = decode_ib();
        errors[t] += uvd_check_ib(view(d), config, world.resolver, sessions, static_cast<uint64_t>(t + 1)) != CheckStatus::Ok;
        world.message(2, handle);
        Ib x = create_ib();
        errors[t] += uvd_check_ib(view(x), config, world.resolver, sessions, static_cast<uint64_t>(t + 1)) != CheckStatus::Ok;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  for (int e : errors) CHECK_EQ(e, 0);
  CHECK_EQ(sessions.live(), 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------
// VCE (10.5)

constexpr uint64_t kVceFb = 0x100000, kVceCtx = 0x200000, kVceBs = 0x1000000, kVceLuma = 0x2000000, kVceChroma = 0x3000000;

struct VceWorld {
  FakeAmdVideoResolver resolver;
  VceWorld() {
    resolver.map(kVceFb, 2 * 4096, 0x10000000);
    resolver.map(kVceCtx, 8 << 20, 0x11000000);
    resolver.map(kVceBs, 1 << 20, 0x12000000);
    resolver.map(kVceLuma, 4 << 20, 0x13000000);
    resolver.map(kVceChroma, 2 << 20, 0x14000000);
  }
};

void session(Ib& ib, uint32_t handle) { ib.insert(ib.end(), {12, 0x00000001, handle}); }
void task_info(Ib& ib, uint32_t fb, uint32_t bs) { ib.insert(ib.end(), {32, 0x00000002, 0, 0, 0, 0, fb, bs}); }
void create(Ib& ib, uint32_t luma, uint32_t chroma, uint32_t height_qw) {
  ib.insert(ib.end(), {76, 0x01000001, 0, 66, 41, 0, 1920, 1088, luma, chroma, height_qw, 0, 0, 0, 0, 0, 0, 0, 0});
}
void feedback(Ib& ib, uint64_t va) { ib.insert(ib.end(), {20, 0x05000005, static_cast<uint32_t>(va >> 32), static_cast<uint32_t>(va), 1}); }
void context(Ib& ib, uint64_t va) { ib.insert(ib.end(), {16, 0x05000001, static_cast<uint32_t>(va >> 32), static_cast<uint32_t>(va)}); }
void bitstream(Ib& ib, uint64_t va, uint32_t bytes) {
  ib.insert(ib.end(), {20, 0x05000004, static_cast<uint32_t>(va >> 32), static_cast<uint32_t>(va), bytes});
}
void encode(Ib& ib, uint32_t height, uint32_t luma_pitch, uint32_t chroma_pitch) {
  ib.insert(ib.end(), {64, 0x03000001, 0, 0, 0, 0, 0, 0, 0, static_cast<uint32_t>(kVceLuma >> 32), static_cast<uint32_t>(kVceLuma),
                       static_cast<uint32_t>(kVceChroma >> 32), static_cast<uint32_t>(kVceChroma), height, luma_pitch, chroma_pitch});
}
void destroy(Ib& ib) { ib.insert(ib.end(), {8, 0x02000001}); }

Ib vce_create_ib(uint32_t handle) {
  Ib ib;
  session(ib, handle);
  task_info(ib, 0, 0);
  create(ib, 2048, 2048, 136);
  feedback(ib, kVceFb);
  return ib;
}
Ib vce_encode_ib(uint32_t handle) {
  Ib ib;
  session(ib, handle);
  task_info(ib, 1, 0);
  context(ib, kVceCtx);
  bitstream(ib, kVceBs, 0x100000);
  encode(ib, 1088, 2048, 2048);
  feedback(ib, kVceFb);
  return ib;
}
Ib vce_destroy_ib(uint32_t handle) {
  Ib ib;
  session(ib, handle);
  destroy(ib);
  return ib;
}

void test_vce_flow() {
  VceWorld world;
  VceSessionTable sessions;
  VceCheckConfig config;
  Ib ib = vce_create_ib(7);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::Ok);
  CHECK_EQ(ib[33], 0x10000000);   // feedback lo (the packet starts at dword 30: size, id, hi, lo)
  CHECK_EQ(ib[32], 0);
  CHECK_EQ(sessions.live(), 1);
  ib = vce_encode_ib(7);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::Ok);
  // Context: 2 x (2048 x 136 x 8 + 2048 x 136 x 4) = 6684672 bytes fit in 8 MiB; patched to its device address.
  CHECK_EQ(ib[14], 0x11000000);
  CHECK_EQ(ib[18], 0x12000000);
  CHECK_EQ(ib[30], 0x13000000);   // encode luma lo (packet at 20: +9 hi, +10 lo)
  CHECK_EQ(ib[32], 0x14000000);
  // Feedback slot 1: the address points 4096 bytes in, the relocated base is the buffer's start.
  CHECK_EQ(ib[39], 0x10000000);
  // Another owner.
  ib = vce_encode_ib(7);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 2), CheckStatus::BadHandle);
  // Destroy.
  ib = vce_destroy_ib(7);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::Ok);
  CHECK_EQ(sessions.live(), 0);
  // Destroy and create again in one IB: the slot stays.
  ib = vce_create_ib(8);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::Ok);
  ib.clear();
  session(ib, 8);
  destroy(ib);
  create(ib, 2048, 2048, 136);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::Ok);
  CHECK_EQ(sessions.live(), 1);
  // Create on a live session without a destroy: in use.
  ib.clear();
  session(ib, 8);
  create(ib, 2048, 2048, 136);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::HandleInUse);
  CHECK_EQ(sessions.live(), 1);
  sessions.release_owner(1);
  CHECK_EQ(sessions.live(), 0);
}

void test_vce_rules() {
  VceWorld world;
  VceSessionTable sessions;
  VceCheckConfig config;
  Ib ib;
  // A new session without create: refused, and its slot is given back.
  ib = vce_encode_ib(9);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::NotCreated);
  CHECK_EQ(sessions.live(), 0);
  // No session first.
  ib.clear();
  task_info(ib, 0, 0);
  session(ib, 9);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::NoSession);
  // Packet sizes.
  ib = vce_create_ib(9);
  ib[0] = 6;
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::BadPacket);
  ib = vce_create_ib(9);
  ib[0] = 13;
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::BadPacket);
  ib = vce_create_ib(9);
  ib[3] = 0x1000;   // the task-info packet claims to run past the end
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::BadLength);
  // A session packet too short for its handle; a zero handle.
  ib = {8, 1};
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::BadPacket);
  ib = vce_create_ib(0);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::BadHandle);
  // Unknown command; hw config only where allowed.
  ib = vce_create_ib(9);
  ib.insert(ib.end(), {8, 0x07000000});
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::BadCommand);
  CHECK_EQ(sessions.live(), 0);
  ib = vce_create_ib(9);
  ib.insert(ib.end(), {8, 0x0500000c});
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::BadCommand);
  VceCheckConfig kaveri = config;
  kaveri.hw_config_allowed = true;
  ib = vce_create_ib(9);
  ib.insert(ib.end(), {8, 0x0500000c});
  CHECK_STATUS(vce_check_ib(view(ib), kaveri, &world.resolver, sessions, 1), CheckStatus::Ok);
  ib = vce_destroy_ib(9);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::Ok);
  // Image sizes.
  ib.clear();
  session(ib, 9);
  create(ib, 4097, 2048, 136);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::BadImageSize);
  ib.clear();
  session(ib, 9);
  create(ib, 2048, 2048, 289);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::BadImageSize);
  CHECK_EQ(sessions.live(), 0);
  ib = vce_create_ib(9);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::Ok);
  ib.clear();
  session(ib, 9);
  encode(ib, 2305, 2048, 2048);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::BadImageSize);
  CHECK_EQ(sessions.live(), 1);   // an existing session is not released by a failed IB
  // Too small: the luma buffer is 4 MiB, a 4096 x 2304 luma plane is 9 MiB.
  ib.clear();
  session(ib, 9);
  encode(ib, 2304, 4096, 4096);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::TooSmall);
  // Unmapped bitstream; a buffer above 4 GiB.
  ib.clear();
  session(ib, 9);
  bitstream(ib, 0x7000000, 16);
  CHECK_STATUS(vce_check_ib(view(ib), config, &world.resolver, sessions, 1), CheckStatus::Unmapped);
  {
    VceWorld high;
    high.resolver.mapping(2).device = 0x100000000ull;
    ib.clear();
    session(ib, 9);
    bitstream(ib, kVceBs, 16);
    CHECK_STATUS(vce_check_ib(view(ib), config, &high.resolver, sessions, 1), CheckStatus::Segment);
    VceCheckConfig vce3vm = config;
    vce3vm.low4g = false;
    CHECK_STATUS(vce_check_ib(view(ib), vce3vm, &high.resolver, sessions, 1), CheckStatus::Ok);
    CHECK_EQ(ib[6], 0);
    CHECK_EQ(ib[5], 1);   // hi dword patched
  }
  // A missing resolver in physical mode.
  ib = vce_destroy_ib(9);
  CHECK_STATUS(vce_check_ib(view(ib), config, nullptr, sessions, 1), CheckStatus::Unmapped);
  // Full table: 16 sessions.
  for (uint32_t h = 100; h < 100 + kVceMaxSessions - 1; ++h) {
    Ib c = vce_create_ib(h);
    CHECK_STATUS(vce_check_ib(view(c), config, &world.resolver, sessions, 1), CheckStatus::Ok);
  }
  Ib c = vce_create_ib(999);
  CHECK_STATUS(vce_check_ib(view(c), config, &world.resolver, sessions, 1), CheckStatus::NoFreeHandle);
  sessions.release_owner(1);
  CHECK_EQ(sessions.live(), 0);

  // VM mode: only sessions; unknown ids pass, no relocation.
  VceCheckConfig vm;
  vm.physical = false;
  ib = vce_create_ib(5);
  ib.insert(ib.end(), {8, 0x07000000});
  CHECK_STATUS(vce_check_ib(view(ib), vm, nullptr, sessions, 1), CheckStatus::Ok);
  CHECK_EQ(ib[33], static_cast<uint32_t>(kVceFb));
  ib = vce_encode_ib(6);
  CHECK_STATUS(vce_check_ib(view(ib), vm, nullptr, sessions, 1), CheckStatus::NotCreated);
  ib = vce_destroy_ib(5);
  CHECK_STATUS(vce_check_ib(view(ib), vm, nullptr, sessions, 1), CheckStatus::Ok);
  CHECK_EQ(sessions.live(), 0);
}

void test_vce_fuzz() {
  VceWorld world;
  VceSessionTable sessions;
  VceCheckConfig config;
  Ib setup = vce_create_ib(3);
  CHECK_STATUS(vce_check_ib(view(setup), config, &world.resolver, sessions, 1), CheckStatus::Ok);
  const Ib good = vce_encode_ib(3);
  for (size_t n = 0; n < good.size(); ++n) {
    Ib t(good.begin(), good.begin() + static_cast<long>(n));
    (void)vce_check_ib(view(t), config, &world.resolver, sessions, 1);
  }
  for (size_t bit = 0; bit < good.size() * 32; ++bit) {
    Ib f = good;
    f[bit / 32] ^= 1u << (bit % 32);
    const CheckStatus s = vce_check_ib(view(f), config, &world.resolver, sessions, 1);
    // A failed IB never leaves a session behind and never frees session 3; a flip of the encode id into destroy (one bit apart) is a
    // valid destroy, after which session 3 is created again.
    CHECK(sessions.live() == 1 || (s == CheckStatus::Ok && sessions.live() == 0));
    if (sessions.live() == 0) {
      Ib again = vce_create_ib(3);
      CHECK_STATUS(vce_check_ib(view(again), config, &world.resolver, sessions, 1), CheckStatus::Ok);
    }
  }
}

void test_vce_threads() {
  VceSessionTable sessions;
  VceCheckConfig config;
  constexpr int kThreads = 8, kRounds = 200;
  std::vector<std::thread> threads;
  int errors[kThreads] = {};
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      VceWorld world;
      for (int round = 0; round < kRounds; ++round) {
        const uint32_t handle = static_cast<uint32_t>(t * 1000 + round + 1);
        Ib c = vce_create_ib(handle);
        // With 8 threads and 16 slots a create always finds room.
        errors[t] += vce_check_ib(view(c), config, &world.resolver, sessions, static_cast<uint64_t>(t + 1)) != CheckStatus::Ok;
        Ib e = vce_encode_ib(handle);
        errors[t] += vce_check_ib(view(e), config, &world.resolver, sessions, static_cast<uint64_t>(t + 1)) != CheckStatus::Ok;
        Ib d = vce_destroy_ib(handle);
        errors[t] += vce_check_ib(view(d), config, &world.resolver, sessions, static_cast<uint64_t>(t + 1)) != CheckStatus::Ok;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  for (int e : errors) CHECK_EQ(e, 0);
  CHECK_EQ(sessions.live(), 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------
// radeon UVD (VideoCodecs.Legacy.md 2.2): DATA0 = offset in the buffer, DATA1 = relocation index x 4.

struct RadeonUvdWorld {
  FakeAmdVideoRelocs relocs;
  RadeonUvdWorld() {
    relocs.add(4096, 0x10100000);      // 0 message (the VCPU buffer's segment)
    relocs.add(4096, 0x10200000);      // 1 feedback
    relocs.add(64 << 20, 0x20000000);  // 2 DPB
    relocs.add(8 << 20, 0x30000000);   // 3 target
    relocs.add(1 << 20, 0x50000000);   // 4 bitstream
  }
  // H.264 1280x720: wmb 80, hmb 46, image align(1382400, 1024) = 1382400; DPB 1382400 x 17 + 80 x 46 x 17 x 192 + 80 x 46 x 32.
  static constexpr uint32_t kDpb = 23500800 + 12011520 + 117760;
  void message(uint32_t type, uint32_t handle, uint32_t stream = 0) {
    relocs.buffer(0).cpu.assign(4096, 0);
    relocs.put32s(0, 0, {2048, type, handle});
    relocs.put32(0, 4 * 4, stream);
    if (type != 1) return;
    relocs.put32(0, 6 * 4, 1280);
    relocs.put32(0, 7 * 4, 720);
    relocs.put32(0, 9 * 4, kDpb);
    relocs.put32(0, 28 * 4, 1280);
  }
};

void radeon_cmd(Ib& ib, uint32_t index, uint32_t offset, uint32_t command) {
  ib.insert(ib.end(), {packet0(kData0), offset, packet0(kData1), index * 4, packet0(kCmd), command << 1});
}
Ib radeon_create_ib() {
  Ib ib;
  radeon_cmd(ib, 0, 0, 0);
  radeon_cmd(ib, 1, 0, 3);
  finish(ib);
  return ib;
}
Ib radeon_decode_ib() {
  Ib ib;
  radeon_cmd(ib, 0, 0, 0);
  radeon_cmd(ib, 2, 0, 1);
  radeon_cmd(ib, 3, 0, 2);
  radeon_cmd(ib, 4, 0, 0x100);
  radeon_cmd(ib, 1, 0, 3);
  finish(ib);
  return ib;
}

void test_radeon_uvd() {
  CHECK_EQ(radeon_uvd_sessions(true, 1, 0x37), 30);
  CHECK_EQ(radeon_uvd_sessions(true, 1, 0x36), 10);
  CHECK_EQ(radeon_uvd_sessions(true, 0, 0x40), 10);
  CHECK_EQ(radeon_uvd_sessions(false, 1, 0x40), 10);
  RadeonUvdWorld world;
  RadeonUvdConfig config;
  config.vcpu_buffer = kVcpu;
  UvdSessionTable sessions(radeon_uvd_sessions(false, 0, 0));
  world.message(0, 0x55);
  Ib ib = radeon_create_ib();
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::Ok);
  CHECK_EQ(ib[1], 0x10100000);
  CHECK_EQ(ib[3], 0);
  CHECK_EQ(ib[7], 0x10200000);
  CHECK_EQ(sessions.live(), 1);
  ib = radeon_create_ib();
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::HandleInUse);
  // Decode at the exact minimums; the target needs `image` bytes once the message is read.
  world.message(1, 0x55);
  ib = radeon_decode_ib();
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::Ok);
  CHECK_EQ(ib[7], 0x20000000);
  CHECK_EQ(ib[13], 0x30000000);
  CHECK_EQ(ib[19], 0x50000000);
  ib = radeon_decode_ib();
  ib[13] = (8 << 20) - 1382400;
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::Ok);
  ib = radeon_decode_ib();
  ib[13] = (8 << 20) - 1382399;
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::TooSmall);
  ib = radeon_decode_ib();
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 2), CheckStatus::BadHandle);
  world.relocs.put32(0, 9 * 4, RadeonUvdWorld::kDpb - 1);
  ib = radeon_decode_ib();
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::BadDpb);
  // A DPB command without a decode message needs 32 MiB.
  world.message(0, 0x66);
  ib.clear();
  radeon_cmd(ib, 0, 0, 0);
  radeon_cmd(ib, 2, (64 << 20) - (32 << 20), 1);
  finish(ib);
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::Ok);
  world.message(2, 0x66);
  ib = radeon_create_ib();
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::Ok);
  world.message(0, 0x66);
  ib.clear();
  radeon_cmd(ib, 0, 0, 0);
  radeon_cmd(ib, 2, (64 << 20) - (32 << 20) + 1, 1);
  finish(ib);
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::TooSmall);
  sessions.release_owner(1);
  // A second message; the commands only amdgpu knows; relocation errors.
  world.message(0, 0x77);
  ib.clear();
  radeon_cmd(ib, 0, 0, 0);
  radeon_cmd(ib, 0, 0, 0);
  finish(ib);
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::ExtraMessage);
  sessions.release_owner(1);
  for (uint32_t command : {0x204u, 0x206u, 4u}) {
    ib = radeon_create_ib();
    ib[11] = command << 1;
    CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::BadCommand);
    sessions.release_owner(1);
  }
  ib = radeon_create_ib();
  ib[3] = 5 * 4;
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::Unmapped);
  ib = radeon_create_ib();
  ib[3] = 2;
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::Unmapped);
  ib = radeon_create_ib();
  ib[1] = 4096;
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::TooSmall);
  ib = radeon_create_ib();
  ib[1] = 4096 - 2047;   // 2047 bytes left: below the 2048-byte message minimum
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::TooSmall);
  ib = radeon_create_ib();
  ib[1] = 0x20;          // 4064 bytes left, but not 64-byte aligned
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::BadMessage);
  CHECK_EQ(sessions.live(), 0);
  // Codecs: MPEG-2 and MPEG-4 only from Palm on; HEVC, H.264 perf and MJPEG never.
  world.message(0, 0x88, 3);
  ib = radeon_create_ib();
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::BadCodec);
  RadeonUvdConfig palm = config;
  palm.mpeg_allowed = true;
  ib = radeon_create_ib();
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), palm, world.relocs, sessions, 1), CheckStatus::Ok);
  for (uint32_t codec : {7u, 8u, 16u}) {
    world.message(0, 0x99, codec);
    ib = radeon_create_ib();
    CHECK_STATUS(radeon_uvd_check_ib(view(ib), palm, world.relocs, sessions, 1), CheckStatus::BadCodec);
  }
  // MPEG-2 decode: image x 3; VC-1 as amdgpu; pitch and size bounds.
  auto decode = [&](auto setup) {
    world.message(1, 0x88, 3);
    world.relocs.put32(0, 9 * 4, 4147200);
    setup();
    Ib d = radeon_decode_ib();
    return radeon_uvd_check_ib(view(d), palm, world.relocs, sessions, 1);
  };
  auto put = [&](uint32_t dword, uint32_t value) { world.relocs.put32(0, dword * 4, value); };
  CHECK_STATUS(decode([] {}), CheckStatus::Ok);
  CHECK_STATUS(decode([&] { put(9, 4147199); }), CheckStatus::BadDpb);
  CHECK_STATUS(decode([&] { put(4, 1), put(9, 4642560); }), CheckStatus::Ok);
  CHECK_STATUS(decode([&] { put(4, 1), put(9, 4642559); }), CheckStatus::BadDpb);
  CHECK_STATUS(decode([&] { put(4, 4), put(9, 4147200 + 235520 + 117760); }), CheckStatus::Ok);
  CHECK_STATUS(decode([&] { put(28, 1279); }), CheckStatus::BadDimensions);
  CHECK_STATUS(decode([&] { put(6, 16385), put(28, 16385); }), CheckStatus::BadDimensions);
  CHECK_STATUS(decode([&] { put(4, 3), put(6, 0), put(7, 0), put(9, 0); }), CheckStatus::Ok);   // radeon sets no lower bound
  CHECK_STATUS(decode([&] { put(1, 5); }), CheckStatus::BadMessage);
  CHECK_STATUS(decode([&] { put(2, 0); }), CheckStatus::BadHandle);
  // Segments: message outside the VCPU buffer's segment; a buffer crossing 256 MB.
  {
    RadeonUvdWorld w;
    w.relocs.buffer(0).device = 0x20100000;
    w.message(0, 1);
    Ib c = radeon_create_ib();
    CHECK_STATUS(radeon_uvd_check_ib(view(c), config, w.relocs, sessions, 1), CheckStatus::Segment);
    w.relocs.buffer(0).device = 0x10100000;
    w.relocs.buffer(4).device = 0x5FFFF000;
    CHECK_STATUS(radeon_uvd_check_ib(view(c = radeon_create_ib()), config, w.relocs, sessions, 1), CheckStatus::Ok);
    w.message(1, 1);
    Ib d = radeon_decode_ib();
    CHECK_STATUS(radeon_uvd_check_ib(view(d), config, w.relocs, sessions, 1), CheckStatus::Segment);
    sessions.release_owner(1);
  }
  // Structure.
  ib = radeon_create_ib();
  ib.pop_back();
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::BadLength);
  ib = radeon_create_ib();
  ib[0] = packet0(0x3BC7);
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::BadRegister);
  ib = radeon_create_ib();
  ib[0] = 0xC0000000;
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::BadPacket);
  ib = Ib(16, kPacket2);
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::NoMessage);
  // Every bit flip of a decode IB and of its message: no crash, and the table never overflows.
  world.message(0, 0x55);
  ib = radeon_create_ib();
  CHECK_STATUS(radeon_uvd_check_ib(view(ib), config, world.relocs, sessions, 1), CheckStatus::Ok);
  const Ib good = radeon_decode_ib();
  for (size_t bit = 0; bit < good.size() * 32; ++bit) {
    world.message(1, 0x55);
    Ib f = good;
    f[bit / 32] ^= 1u << (bit % 32);
    (void)radeon_uvd_check_ib(view(f), config, world.relocs, sessions, 1);
  }
  for (size_t bit = 0; bit < 128 * 8; ++bit) {
    world.message(1, 0x55);
    world.relocs.buffer(0).cpu[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    Ib d = good;
    (void)radeon_uvd_check_ib(view(d), config, world.relocs, sessions, 1);
  }
  CHECK(sessions.live() <= 10);
}

// ------------------------------------------------------------------------------------------------------------------------------------
// radeon VCE (VideoCodecs.Legacy.md 1.9): hi dword = relocation index x 4, lo dword = offset.

struct RadeonVceWorld {
  FakeAmdVideoRelocs relocs;
  RadeonVceWorld() {
    relocs.add(8192, 0x10000000);      // 0 feedback
    relocs.add(8 << 20, 0x11000000);   // 1 context
    relocs.add(1 << 20, 0x12000000);   // 2 bitstream
    relocs.add(4 << 20, 0x13000000);   // 3 luma
    relocs.add(2 << 20, 0x14000000);   // 4 chroma
  }
};
// Image = 2048 x 136 x 8 x 3 / 2 = 3342336 bytes.
constexpr uint32_t kRadeonVceImage = 3342336;

void radeon_reloc(Ib& ib, uint32_t id, uint32_t index, uint32_t offset) { ib.insert(ib.end(), {16, id, index * 4, offset}); }
Ib radeon_vce_create(uint32_t handle) {
  Ib ib;
  session(ib, handle);
  task_info(ib, 0, 0);
  create(ib, 2048, 2048, 136);
  ib.insert(ib.end(), {20, 0x05000005, 0, 0, 1});
  return ib;
}
Ib radeon_vce_encode(uint32_t handle) {
  Ib ib;
  session(ib, handle);
  task_info(ib, 0, 0);
  radeon_reloc(ib, 0x05000001, 1, 0);
  ib.insert(ib.end(), {20, 0x05000004, 2 * 4, 0, 0x100000});
  ib.insert(ib.end(), {64, 0x03000001, 0, 0, 0, 0, 0, 0, 0, 3 * 4, 0, 4 * 4, 0, 1088, 2048, 2048});
  ib.insert(ib.end(), {20, 0x05000005, 0, 0, 1});
  return ib;
}

void test_radeon_vce() {
  RadeonVceWorld world;
  VceSessionTable sessions;
  Ib ib = radeon_vce_create(4);
  CHECK_STATUS(radeon_vce_check_ib(view(ib), world.relocs, sessions, 1), CheckStatus::Ok);
  CHECK_EQ(ib[33], 0x10000000);
  CHECK_EQ(ib[32], 0);
  ib = radeon_vce_encode(4);
  CHECK_STATUS(radeon_vce_check_ib(view(ib), world.relocs, sessions, 1), CheckStatus::Ok);
  CHECK_EQ(ib[14], 0x11000000);   // context lo (packet at 11)
  CHECK_EQ(ib[13], 0);
  CHECK_EQ(ib[18], 0x12000000);
  CHECK_EQ(ib[30], 0x13000000);   // encode packet at 20: luma lo at +10
  CHECK_EQ(ib[32], 0x14000000);
  CHECK_EQ(ib[39], 0x10000000);
  // Sizes: context 2 x image, luma image, chroma image / 3, bitstream its dword 4, feedback 4096.
  auto with = [&](size_t at, uint32_t value) {
    Ib e = radeon_vce_encode(4);
    e[at] = value;
    return radeon_vce_check_ib(view(e), world.relocs, sessions, 1);
  };
  CHECK_STATUS(with(14, (8 << 20) - 2 * kRadeonVceImage), CheckStatus::Ok);
  CHECK_STATUS(with(14, (8 << 20) - 2 * kRadeonVceImage + 1), CheckStatus::TooSmall);
  CHECK_STATUS(with(30, (4 << 20) - kRadeonVceImage), CheckStatus::Ok);
  CHECK_STATUS(with(30, (4 << 20) - kRadeonVceImage + 1), CheckStatus::TooSmall);
  CHECK_STATUS(with(32, (2 << 20) - kRadeonVceImage / 3), CheckStatus::Ok);
  CHECK_STATUS(with(32, (2 << 20) - kRadeonVceImage / 3 + 1), CheckStatus::TooSmall);
  CHECK_STATUS(with(19, 0x100001), CheckStatus::TooSmall);
  CHECK_STATUS(with(39, 8192 - 4095), CheckStatus::TooSmall);
  CHECK_STATUS(with(39, 8192 - 4096), CheckStatus::Ok);
  CHECK_STATUS(with(13, 5 * 4), CheckStatus::Unmapped);
  CHECK_STATUS(with(13, 1), CheckStatus::Unmapped);
  CHECK_STATUS(with(14, 8 << 20), CheckStatus::TooSmall);
  CHECK_STATUS(with(4, 0x05000002), CheckStatus::BadCommand);   // aux buffer: amdgpu only
  CHECK_STATUS(with(4, 0x0500000c), CheckStatus::BadCommand);   // hw config: amdgpu only
  CHECK_STATUS(with(4, 0x0500000d), CheckStatus::BadCommand);   // MV buffer: amdgpu only
  CHECK_STATUS(with(4, 0x01000001), CheckStatus::HandleInUse);  // create on a live session
  CHECK_EQ(sessions.live(), 1);
  CHECK_STATUS(radeon_vce_check_ib(view(ib = radeon_vce_encode(4)), world.relocs, sessions, 2), CheckStatus::BadHandle);
  // A packet after destroy; destroy frees on success.
  ib = vce_destroy_ib(4);
  task_info(ib, 0, 0);
  CHECK_STATUS(radeon_vce_check_ib(view(ib), world.relocs, sessions, 1), CheckStatus::AfterDestroy);
  CHECK_EQ(sessions.live(), 1);
  ib = vce_destroy_ib(4);
  CHECK_STATUS(radeon_vce_check_ib(view(ib), world.relocs, sessions, 1), CheckStatus::Ok);
  CHECK_EQ(sessions.live(), 0);
  // No create: freed again.
  ib = radeon_vce_encode(5);
  CHECK_STATUS(radeon_vce_check_ib(view(ib), world.relocs, sessions, 1), CheckStatus::NotCreated);
  CHECK_EQ(sessions.live(), 0);
  // A size that would wrap.
  ib.clear();
  session(ib, 6);
  create(ib, 0xFFFFFFFF, 0, 0xFFFFFFFF);
  CHECK_STATUS(radeon_vce_check_ib(view(ib), world.relocs, sessions, 1), CheckStatus::BadImageSize);
  CHECK_EQ(sessions.live(), 0);
  // Structure.
  ib = radeon_vce_create(7);
  ib[0] = 7;
  CHECK_STATUS(radeon_vce_check_ib(view(ib), world.relocs, sessions, 1), CheckStatus::BadPacket);
  ib = radeon_vce_create(7);
  ib[3] = 0x1000;
  CHECK_STATUS(radeon_vce_check_ib(view(ib), world.relocs, sessions, 1), CheckStatus::BadLength);
  ib.clear();
  task_info(ib, 0, 0);
  CHECK_STATUS(radeon_vce_check_ib(view(ib), world.relocs, sessions, 1), CheckStatus::NoSession);
  // 16 sessions.
  for (uint32_t h = 1; h <= kVceMaxSessions; ++h) {
    Ib c = radeon_vce_create(h);
    CHECK_STATUS(radeon_vce_check_ib(view(c), world.relocs, sessions, 1), CheckStatus::Ok);
  }
  ib = radeon_vce_create(100);
  CHECK_STATUS(radeon_vce_check_ib(view(ib), world.relocs, sessions, 1), CheckStatus::NoFreeHandle);
  sessions.release_owner(1);
  // Truncations and bit flips: no crash; a failed IB never leaves its session behind.
  ib = radeon_vce_create(8);
  CHECK_STATUS(radeon_vce_check_ib(view(ib), world.relocs, sessions, 1), CheckStatus::Ok);
  const Ib good = radeon_vce_encode(8);
  for (size_t n = 0; n < good.size(); ++n) {
    Ib t(good.begin(), good.begin() + static_cast<long>(n));
    (void)radeon_vce_check_ib(view(t), world.relocs, sessions, 1);
  }
  for (size_t bit = 0; bit < good.size() * 32; ++bit) {
    Ib f = good;
    f[bit / 32] ^= 1u << (bit % 32);
    const CheckStatus s = radeon_vce_check_ib(view(f), world.relocs, sessions, 1);
    CHECK(sessions.live() == 1 || (s == CheckStatus::Ok && sessions.live() == 0));
    if (sessions.live() == 0) {
      Ib again = radeon_vce_create(8);
      CHECK_STATUS(radeon_vce_check_ib(view(again), world.relocs, sessions, 1), CheckStatus::Ok);
    }
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------
// JPEG (10.8.3, 10.8.4)

void test_jpeg() {
  // A Mesa-shaped decode: register writes, a wait, NOPs.
  const Ib good = {packetj(0x4000, 0, 0, 0), 1, packetj(0x401f, 0, 0, 0), 80, packetj(0x41c2, 0, 0, 0), 0, packetj(0x4119, 0, 3, 3), 2,
                   pj::kNop, 0, packetj(0x412b, 0, 0, 0), 5};
  CHECK_STATUS(jpeg_check_ib(cview(good)), CheckStatus::Ok);
  CHECK_STATUS(jpeg_check_ib(ArrayView<const uint32_t>()), CheckStatus::Ok);
  Ib b = good;
  b[0] = packetj(0x4000, 1, 0, 0);   // res
  CHECK_STATUS(jpeg_check_ib(cview(b)), CheckStatus::BadPacket);
  b = good;
  b[0] = packetj(0x4000, 0, 3, 0);   // type 0 with cond 3
  CHECK_STATUS(jpeg_check_ib(cview(b)), CheckStatus::BadPacket);
  b = good;
  b[6] = packetj(0x4119, 0, 0, 3);   // type 3 with cond 0
  CHECK_STATUS(jpeg_check_ib(cview(b)), CheckStatus::BadPacket);
  for (uint32_t reg : {0x3FFFu, 0x41C3u, 0x4120u, 0x4125u, 0x412Au, 0x18000u}) {
    b = good;
    b[2] = packetj(reg, 0, 0, 0);
    CHECK_STATUS(jpeg_check_ib(cview(b)), CheckStatus::BadRegister);
    b[2] = packetj(reg, 0, 3, 3);
    CHECK_STATUS(jpeg_check_ib(cview(b)), CheckStatus::BadRegister);
  }
  for (uint32_t type : {1u, 2u, 4u, 5u, 7u, 8u, 15u}) {
    b = good;
    b[0] = packetj(0x4000, 0, 0, type);
    CHECK_STATUS(jpeg_check_ib(cview(b)), CheckStatus::BadPacket);
  }
  b = good;
  b[8] = packetj(0x4000, 0, 0, 6);   // a type-6 packet that is not the exact NOP
  CHECK_STATUS(jpeg_check_ib(cview(b)), CheckStatus::BadPacket);
  // Values are not inspected; flips in header bits outside the register field are refused.
  uint32_t refused = 0;
  for (uint32_t bit = 18; bit < 32; ++bit) {
    b = good;
    b[0] ^= 1u << bit;
    refused += jpeg_check_ib(cview(b)) != CheckStatus::Ok;
  }
  CHECK_EQ(refused, 14);
  for (size_t n = 0; n <= good.size(); ++n) CHECK_STATUS(jpeg_check_ib(cview(good).first(n)), CheckStatus::Ok);

  // JPEG 1.0.
  const Ib good1 = {packetj(0x8000, 0, 0, 0), 1, packetj(0x803f, 0, 0, 7), 0, packetj(0x8238, 0, 0, 0), 1, packetj(0x8239, 0, 0, 0), 2,
                    packetj(0x825a, 0, 0, 0), 3, packetj(0x825b, 0, 0, 0), 4, packetj(0x8328, 0, 0, 0), 5, packetj(0x8329, 0, 0, 1), 6,
                    packetj(0x83a0, 0, 0, 3), 7, pj::kNop, 0};
  CHECK_STATUS(jpeg1_check_ib(cview(good1)), CheckStatus::Ok);
  b = good1;
  b[0] = packetj(0x8000, 0, 3, 0);   // cond must be 0 everywhere
  CHECK_STATUS(jpeg1_check_ib(cview(b)), CheckStatus::BadPacket);
  b = good1;
  b[0] = packetj(0x8000, 2, 0, 0);
  CHECK_STATUS(jpeg1_check_ib(cview(b)), CheckStatus::BadPacket);
  b = good1;
  b[4] = packetj(0x8237, 0, 0, 0);
  CHECK_STATUS(jpeg1_check_ib(cview(b)), CheckStatus::BadRegister);
  b = good1;
  b[12] = packetj(0x8328, 0, 0, 1);   // type 1 only for CTX_DATA
  CHECK_STATUS(jpeg1_check_ib(cview(b)), CheckStatus::BadRegister);
  b = good1;
  b[16] = packetj(0x8329, 0, 0, 3);   // type 3 only for SOFT_RESET
  CHECK_STATUS(jpeg1_check_ib(cview(b)), CheckStatus::BadRegister);
  b = good1;
  b[16] = packetj(0x83a0, 0, 0, 4);
  CHECK_STATUS(jpeg1_check_ib(cview(b)), CheckStatus::BadPacket);
  b = good1;
  b[16] = packetj(0x83a0, 0, 0, 6);
  CHECK_STATUS(jpeg1_check_ib(cview(b)), CheckStatus::BadPacket);
  // The JPEG 2.0 checker refuses a JPEG 1.0 IB and the other way round.
  CHECK(jpeg_check_ib(cview(good1)) != CheckStatus::Ok);
  CHECK(jpeg1_check_ib(cview(good)) != CheckStatus::Ok);
}

// ------------------------------------------------------------------------------------------------------------------------------------
// Steering (10.9)

constexpr uint64_t kSteerMsgVa = 0x100000;

struct SteerWorld {
  FakeAmdVideoResolver resolver;
  size_t msg = 0;
  SteerWorld() { msg = resolver.map(kSteerMsgVa, 4096, 0x40000000); }
  // A create message: header (size 64, 1 buffer, type 0), one create entry at dword 6 pointing at dword 10 with `codec`.
  void create_message(uint32_t codec, uint32_t type = 0) {
    resolver.mapping(msg).cpu.assign(4096, 0);
    resolver.put32s(msg, 0, {0, 64, 1, type, 0, 0, 1, 40, 16, 0, codec});
  }
};

Ib vcn3_ib(uint64_t msg) {
  return {packet0(0x10), static_cast<uint32_t>(msg), packet0(0x11), static_cast<uint32_t>(msg >> 32), packet0(0x0F), 0,
          packet0(0x10), 0, packet0(0x11), 0, packet0(0x0F), 1 << 1};
}

void test_vcn3_steering() {
  SteerWorld world;
  Steering s = Steering::Instance0;
  world.create_message(0x10);   // HEVC: any instance
  Ib ib = vcn3_ib(kSteerMsgVa);
  CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, false, &s), CheckStatus::Ok);
  CHECK(s == Steering::AnyInstance);
  for (uint32_t codec : {0x7u, 0x11u}) {
    world.create_message(codec);
    CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, false, &s), CheckStatus::Ok);
    CHECK(s == Steering::AnyInstance);
  }
  world.create_message(0x13);   // AV1: instance 0
  CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, false, &s), CheckStatus::Ok);
  CHECK(s == Steering::Instance0);
  CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, true, &s), CheckStatus::Harvested);
  // A sign-extended user address is masked to 48 bits.
  Ib high = vcn3_ib(0xFFFF000000000000ull | kSteerMsgVa);
  CHECK_STATUS(vcn3_decode_steering(cview(high), world.resolver, false, &s), CheckStatus::Ok);
  CHECK(s == Steering::Instance0);
  // A decode message (type 1) is not inspected.
  world.create_message(0x13, 1);
  CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, false, &s), CheckStatus::Ok);
  CHECK(s == Steering::AnyInstance);
  // An entry that is not a create entry is skipped.
  world.create_message(0x13);
  world.resolver.put32(world.msg, 6 * 4, 2);
  CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, false, &s), CheckStatus::Ok);
  CHECK(s == Steering::AnyInstance);
  // Malformed messages.
  world.create_message(0x13);
  Ib odd = vcn3_ib(kSteerMsgVa + 4);
  CHECK_STATUS(vcn3_decode_steering(cview(odd), world.resolver, false, &s), CheckStatus::BadMessage);
  Ib tail = vcn3_ib(kSteerMsgVa + 4096 - 8);   // fewer than 16 bytes left
  CHECK_STATUS(vcn3_decode_steering(cview(tail), world.resolver, false, &s), CheckStatus::BadMessage);
  Ib nowhere = vcn3_ib(0x900000);
  CHECK_STATUS(vcn3_decode_steering(cview(nowhere), world.resolver, false, &s), CheckStatus::Unmapped);
  world.resolver.put32(world.msg, 4, 4097);   // total size larger than the buffer
  CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, false, &s), CheckStatus::BadMessage);
  world.create_message(0x13);
  world.resolver.put32(world.msg, 4, 20);     // fewer than 6 dwords
  CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, false, &s), CheckStatus::BadMessage);
  world.create_message(0x13);
  world.resolver.put32(world.msg, 8, 3);      // 3 entries do not fit 64 bytes
  CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, false, &s), CheckStatus::BadMessage);
  world.create_message(0x13);
  world.resolver.put32(world.msg, 7 * 4, 4090);   // the create structure leaves the buffer
  CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, false, &s), CheckStatus::BadMessage);
  world.create_message(0x13);
  world.resolver.put32(world.msg, 8 * 4, 3);      // size below 4
  CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, false, &s), CheckStatus::BadMessage);
  world.create_message(0x13);
  world.resolver.put32s(world.msg, 7 * 4, {0xFFFFFFF0u, 0x20});   // offset + size wraps 32 bits
  CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, false, &s), CheckStatus::BadMessage);
  // A create structure at an unaligned offset is read as it lies.
  world.create_message(0);
  world.resolver.put32s(world.msg, 7 * 4, {42, 16});
  world.resolver.put32(world.msg, 40, 0);
  world.resolver.put32(world.msg, 42, 0x10);
  CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, false, &s), CheckStatus::Ok);
  CHECK(s == Steering::AnyInstance);
  // The CPU sees only part of the message.
  world.create_message(0x13);
  world.resolver.limit_cpu(world.msg, 24);
  CHECK_STATUS(vcn3_decode_steering(cview(ib), world.resolver, false, &s), CheckStatus::BadMessage);
  world.resolver.limit_cpu(world.msg, 4096);
  // Every truncation and every bit flip of the message: no crash.
  world.create_message(0x13);
  for (size_t n = 0; n <= ib.size(); ++n) (void)vcn3_decode_steering(cview(ib).first(n), world.resolver, false, &s);
  for (uint32_t bit = 0; bit < 64 * 8; ++bit) {
    world.create_message(0x13);
    world.resolver.mapping(world.msg).cpu[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    (void)vcn3_decode_steering(cview(ib), world.resolver, true, &s);
  }
}

Ib vcn4_decode_ib(uint64_t msg, uint32_t valid) {
  Ib ib = {16, kVcnEngineInfo, 3, 0, 8 + 132, 1, valid, static_cast<uint32_t>(msg >> 32), static_cast<uint32_t>(msg)};
  ib.resize(4 + 35, 0);
  ib[3] = static_cast<uint32_t>(ib.size() * 4);
  return ib;
}
Ib vcn4_encode_ib(uint32_t standard) {
  Ib ib = {16, kVcnEngineInfo, 2, 0, 16, 1, 0x00010010, 0, 12, 2, 1, 24, 3, standard, 1920, 1088, 0, 0};
  ib[3] = static_cast<uint32_t>(ib.size() * 4);
  return ib;
}

void test_vcn4_steering() {
  SteerWorld world;
  Steering s = Steering::Instance0;
  world.create_message(0x13);
  Ib ib = vcn4_decode_ib(kSteerMsgVa, 1);
  CHECK_STATUS(vcn4_unified_steering(cview(ib), world.resolver, false, &s), CheckStatus::Ok);
  CHECK(s == Steering::Instance0);
  CHECK_STATUS(vcn4_unified_steering(cview(ib), world.resolver, true, &s), CheckStatus::Harvested);
  world.create_message(0x10);
  CHECK_STATUS(vcn4_unified_steering(cview(ib), world.resolver, false, &s), CheckStatus::Ok);
  CHECK(s == Steering::AnyInstance);
  // No message flag: nothing to inspect.
  world.create_message(0x13);
  ib = vcn4_decode_ib(kSteerMsgVa, 0x2);
  CHECK_STATUS(vcn4_unified_steering(cview(ib), world.resolver, false, &s), CheckStatus::Ok);
  CHECK(s == Steering::AnyInstance);
  ib = vcn4_decode_ib(0x900000, 1);
  CHECK_STATUS(vcn4_unified_steering(cview(ib), world.resolver, false, &s), CheckStatus::Unmapped);
  // Encode: AV1 session init pins, HEVC does not.
  ib = vcn4_encode_ib(2);
  CHECK_STATUS(vcn4_unified_steering(cview(ib), world.resolver, false, &s), CheckStatus::Ok);
  CHECK(s == Steering::Instance0);
  ib = vcn4_encode_ib(0);
  CHECK_STATUS(vcn4_unified_steering(cview(ib), world.resolver, false, &s), CheckStatus::Ok);
  CHECK(s == Steering::AnyInstance);
  // A signature packet first is walked over.
  ib = vcn4_encode_ib(2);
  ib.insert(ib.begin(), {16, kVcnSignature, 0, 0});
  CHECK_STATUS(vcn4_unified_steering(cview(ib), world.resolver, false, &s), CheckStatus::Ok);
  CHECK(s == Steering::Instance0);
  // A packet size below 8 ends the walk.
  ib = vcn4_encode_ib(2);
  ib[0] = 4;
  CHECK_STATUS(vcn4_unified_steering(cview(ib), world.resolver, false, &s), CheckStatus::Ok);
  CHECK(s == Steering::AnyInstance);
  // A decode engine-info packet cut before its message address.
  ib = vcn4_decode_ib(kSteerMsgVa, 1);
  CHECK_STATUS(vcn4_unified_steering(cview(ib).first(8), world.resolver, false, &s), CheckStatus::BadPacket);
  CHECK_STATUS(vcn4_unified_steering(cview(ib).first(2), world.resolver, false, &s), CheckStatus::BadPacket);
  CHECK_STATUS(vcn4_unified_steering(cview(ib).first(1), world.resolver, false, &s), CheckStatus::Ok);
  // Every truncation and bit flip of both IBs: no crash, no read outside the IB.
  for (const Ib& good : {vcn4_decode_ib(kSteerMsgVa, 1), vcn4_encode_ib(2)}) {
    for (size_t n = 0; n <= good.size(); ++n) (void)vcn4_unified_steering(cview(good).first(n), world.resolver, false, &s);
    for (size_t bit = 0; bit < good.size() * 32; ++bit) {
      Ib f = good;
      f[bit / 32] ^= 1u << (bit % 32);
      (void)vcn4_unified_steering(cview(f), world.resolver, false, &s);
    }
  }
}

}  // namespace

int main() {
  test_uvd_config();
  test_uvd_flow();
  test_uvd_rules();
  test_uvd_messages();
  test_uvd_fuzz();
  test_uvd_threads();
  test_vce_flow();
  test_vce_rules();
  test_vce_fuzz();
  test_vce_threads();
  test_radeon_uvd();
  test_radeon_vce();
  test_jpeg();
  test_vcn3_steering();
  test_vcn4_steering();
  if (g_failed == 0) printf("AmdVideoCheckerTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
