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

// The FSP boot (GspRm.md 7.3, 8.7.2, 8.8, 15.3) against the EMEM channel model (tests/FakeNvGspFsp.hpp): the secure-boot wait on both
// scratch registers; the exact register writes of a send; receive sizes, the 1 KiB limit and the pointer reset; every framing rule of a
// response broken once, every truncation and every bit flip of a response; the COT payload and GSP_FMC_BOOT_PARAMS byte by byte; the PRC
// knob read; the lockdown release through all its states and its failures; the cold boot and the resume end to end (the FMC copy, the
// boot parameters read back from DMA memory, frtsVidmemOffset 28 MiB on GB20x), FSP errors, and out of memory.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvGspFsp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFsp.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_gsp;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeNvGspFsp;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using S = NvGspFspStatus;
using Bytes = std::vector<uint8_t>;
constexpr uint32_t G = 0x110000;

Bytes fill(size_t n, uint8_t seed) { Bytes v(n); for (size_t i = 0; i < n; ++i) v[i] = uint8_t(seed + i * 11); return v; }
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
uint32_t r32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
uint64_t r64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }
uint16_t r16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return v; }
const NvGspChip& chip(uint16_t id) { return *nv_gsp_chip_by_id(id); }

struct Rig {
  DmaArena arena;
  RegisterModel bar0{"bar0", 16u << 20};
  FakeDriverTime time;
  FakeNvGspFsp fsp{bar0};
  NvGspFalcon gsp{bar0, time, G, true};
};

void test_framing() {
  CHECK_EQ(nv_gsp_mctp_header(), 0xc0000000u);
  CHECK_EQ(nv_gsp_nvdm_header(kNvdmTypeCot), 0x1410de7eu);
  CHECK_EQ(nv_gsp_nvdm_header(kNvdmTypePrc), 0x1310de7eu);
  const Bytes good = FakeNvGspFsp::response(0x14, 0, {1, 2, 3, 4});
  ConstByteView extra;
  CHECK(nv_gsp_check_fsp_response(view(good), 0x14, &extra).ok());
  CHECK(extra.size() == 4 && extra[0] == 1 && extra[3] == 4);
  CHECK(nv_gsp_check_fsp_response(view(good), 0x13, &extra).status == S::BadReply);
  const Bytes error = FakeNvGspFsp::response(0x14, 0x77);
  NvGspFspResult r = nv_gsp_check_fsp_response(view(error), 0x14, &extra);
  CHECK(r.status == S::FspError && r.code == 0x77);
  // Each field broken once.
  struct Break { size_t at; uint32_t xor_mask; };
  const Break breaks[] = {{0, 1u << 31}, {0, 1u << 30}, {4, 0x01}, {4, 0x40}, {4, 1u << 8}, {4, 1u << 23}, {4, 1u << 24}, {4, 1u << 31}, {12, 1}};
  for (const Break& b : breaks) {
    Bytes bad = good;
    FakeNvGspFsp::put(bad, b.at, FakeNvGspFsp::get(bad, b.at) ^ b.xor_mask);
    CHECK(nv_gsp_check_fsp_response(view(bad), 0x14, &extra).status == S::BadReply);
  }
  // Fields the document does not check: packet sequence, tag, endpoints, taskId.
  Bytes loose = good;
  FakeNvGspFsp::put(loose, 0, 0xc0000000u | 0x3f0f0f00u);
  FakeNvGspFsp::put(loose, 8, 0x1234);
  CHECK(nv_gsp_check_fsp_response(view(loose), 0x14, &extra).ok());
  // Every truncation fails, every bit flip is handled.
  for (size_t n = 0; n < 20; ++n) CHECK(nv_gsp_check_fsp_response(ConstByteView(good.data(), n), 0x14, &extra).status == S::BadReply);
  for (size_t bit = 0; bit < good.size() * 8; ++bit) {
    Bytes flipped = good;
    flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
    const NvGspFspResult f = nv_gsp_check_fsp_response(view(flipped), 0x14, &extra);
    // Unchecked: MCTP bits other than SOM/EOM, the NVDM integrity bit (7), the taskId, and what follows the response header.
    const bool payload = bit < 30 || bit == 39 || (bit >= 64 && bit < 96) || bit >= 160;
    if (payload) CHECK(f.ok());
    else CHECK(!f.ok());
  }
  for (uint32_t s = 0; s <= static_cast<uint32_t>(S::NotFspChip); ++s) CHECK(strcmp(nv_gsp_fsp_status_name(static_cast<S>(s)), "unknown") != 0);
}

void test_secure_boot() {
  {
    Rig rig;
    rig.bar0.define(0x0200bc).script({0, 0x10, 0x80});
    rig.bar0.poke(0x0200bc, 0xff);
    NvGspFsp fsp(rig.bar0, rig.time, chip(0x180));
    CHECK(fsp.wait_secure_boot().ok());
    CHECK(rig.bar0.read_count(0x0200bc) == 4 && rig.bar0.read_count(0xad00bc) == 0);
  }
  {
    Rig rig;
    rig.bar0.poke(0xad00bc, 0xff);
    NvGspFsp fsp(rig.bar0, rig.time, chip(0x1b2));
    CHECK(fsp.wait_secure_boot().ok());
    NvGspFsp gb100(rig.bar0, rig.time, chip(0x1a0));
    const NvGspFspResult r = gb100.wait_secure_boot();   // GB10x reads 0x0200bc, which stays 0
    CHECK(r.status == S::SecureBootTimeout && r.code == 0);
    CHECK(rig.time.total_delay_us() >= NvGspFsp::kSecureBootTimeoutUs);
  }
  {
    Rig rig;
    rig.bar0.poke(0x0200bc, 0xffffffff);
    NvGspFsp fsp(rig.bar0, rig.time, chip(0x180));
    CHECK(fsp.wait_secure_boot().status == S::DeviceDead);
    NvGspFsp booter(rig.bar0, rig.time, chip(0x172));
    CHECK(booter.wait_secure_boot().status == S::NotFspChip);
  }
}

void test_transport() {
  {  // The exact writes of a send.
    Rig rig;
    NvGspFsp fsp(rig.bar0, rig.time, chip(0x180));
    const Bytes m = fill(12, 1);
    CHECK(fsp.send(view(m)).ok());
    CHECK(rig.bar0.wrote_exactly({{0x8f2ac0, 0x01000000}, {0x8f2ac4, r32(m.data())}, {0x8f2ac4, r32(m.data() + 4)}, {0x8f2ac4, r32(m.data() + 8)},
                                  {0x8f2c04, 8}, {0x8f2c00, 0}}));
    CHECK(rig.fsp.received.size() == 1 && rig.fsp.received[0] == m);
    // A full channel.
    const Bytes big = fill(1024, 2);
    CHECK(fsp.send(view(big)).ok());
    CHECK(rig.fsp.received.back() == big && rig.fsp.overflows == 0);
    // Sizes the channel cannot carry.
    CHECK(fsp.send(ConstByteView(big.data(), 0)).status == S::BadMessage);
    CHECK(fsp.send(ConstByteView(big.data(), 6)).status == S::BadMessage);
    const Bytes huge = fill(1028, 3);
    CHECK(fsp.send(view(huge)).status == S::BadMessage);
  }
  {  // FSP never takes the previous message.
    Rig rig;
    rig.bar0.poke(0x8f2c04, 8);
    NvGspFsp fsp(rig.bar0, rig.time, chip(0x180));
    const Bytes m = fill(8, 1);
    CHECK(fsp.send(view(m)).status == S::QueueBusy);
    CHECK(rig.time.total_delay_us() >= NvGspFsp::kQueueIdleTimeoutUs);
    CHECK(rig.bar0.writes().empty());
  }
  {  // Receive: the exact reads, then both pointers back to 0.
    Rig rig;
    NvGspFsp fsp(rig.bar0, rig.time, chip(0x180));
    const Bytes answer = fill(16, 9);
    rig.time.at(5000, [&] { rig.fsp.post(answer); });
    uint8_t buffer[64];
    uint32_t size = 0;
    CHECK(fsp.receive(ByteView(buffer, sizeof(buffer)), &size).ok());
    CHECK(size == 16 && memcmp(buffer, answer.data(), 16) == 0);
    CHECK(rig.bar0.wrote_exactly({{0x8f2ac0, 0x02000000}, {0x8f2c84, 0}, {0x8f2c80, 0}}));
    // Larger than the caller's buffer, larger than the channel, tail before head: rejected and cleared.
    rig.fsp.post(fill(80, 1));
    CHECK(fsp.receive(ByteView(buffer, sizeof(buffer)), &size).status == S::BadReply && size == 0);
    CHECK(rig.bar0.peek(0x8f2c84) == 0);
    rig.bar0.poke(0x8f2c84, 1024);
    uint8_t large[2048];
    CHECK(fsp.receive(ByteView(large, sizeof(large)), &size).status == S::BadReply);
    rig.bar0.poke(0x8f2c80, 8);
    rig.bar0.poke(0x8f2c84, 4);
    CHECK(fsp.receive(ByteView(large, sizeof(large)), &size).status == S::BadReply);
    rig.bar0.poke(0x8f2c84, 6);
    rig.bar0.poke(0x8f2c80, 0);
    CHECK(fsp.receive(ByteView(large, sizeof(large)), &size).status == S::BadReply);
    // Nothing comes.
    const uint64_t before = rig.time.total_delay_us();
    CHECK(fsp.receive(ByteView(buffer, sizeof(buffer)), &size).status == S::NoReply);
    CHECK(rig.time.total_delay_us() - before >= NvGspFsp::kReplyTimeoutUs);
  }
}

void test_prc() {
  Rig rig;
  rig.fsp.handler = [](const Bytes& m) {
    CHECK_EQ(FakeNvGspFsp::get(m, 0), 0xc0000000u);
    CHECK_EQ(FakeNvGspFsp::get(m, 4), 0x1310de7eu);
    CHECK(m.size() == 12 && m[8] == 0x0c && m[9] == 0x02 && m[10] == 0x29 && m[11] == 0);
    return FakeNvGspFsp::response(0x13, 0, {0x01, 0x00, 0xee, 0xee});
  };
  NvGspFsp fsp(rig.bar0, rig.time, chip(0x1b2));
  uint16_t value = 0;
  CHECK(fsp.read_prc_knob(kPrcObjectVgpuMode, kPrcFlagActiveBoot, &value).ok());
  CHECK_EQ(value, 1);
  // A reply without the value word.
  rig.fsp.handler = [](const Bytes&) { return FakeNvGspFsp::response(0x13, 0); };
  CHECK(fsp.read_prc_knob(kPrcObjectVgpuMode, 0, &value).status == S::BadReply);
  rig.fsp.handler = [](const Bytes&) { return FakeNvGspFsp::response(0x13, 5, {1, 0, 0, 0}); };
  const NvGspFspResult r = fsp.read_prc_knob(kPrcObjectVgpuMode, 0, &value);
  CHECK(r.status == S::FspError && r.code == 5);
  rig.fsp.handler = [](const Bytes&) { return FakeNvGspFsp::response(0x14, 0, {1, 0, 0, 0}); };
  CHECK(fsp.read_prc_knob(kPrcObjectVgpuMode, 0, &value).status == S::BadReply);
  rig.fsp.handler = nullptr;
  CHECK(fsp.read_prc_knob(kPrcObjectVgpuMode, 0, &value).status == S::NoReply);
}

void test_cot_payload() {
  const Bytes hash = fill(48, 1), key = fill(97, 2), sig = fill(96, 3);
  NvGspCotParams p;
  p.version = 2;
  p.fmc_address = 0x1122334455667788ull;
  p.frts_vidmem_offset = 28 * kMiB;
  p.frts_vidmem_size = 1u << 20;
  p.hash = view(hash);
  p.public_key = view(key);
  p.signature = view(sig);
  p.boot_params_address = 0xaabbccdd00ull;
  Bytes out(kCotPayloadBytes, 0xcc);
  CHECK(nv_gsp_fill_cot_payload(p, ByteView(out.data(), out.size())));
  const uint8_t* d = out.data();
  CHECK_EQ(r16(d + 0), 2);
  CHECK_EQ(r16(d + 2), 860);
  CHECK_EQ(r64(d + 4), 0x1122334455667788ull);
  CHECK_EQ(r64(d + 0xc), 0);
  CHECK_EQ(r32(d + 0x14), 0);
  CHECK_EQ(r64(d + 0x18), 28 * kMiB);
  CHECK_EQ(r32(d + 0x20), 1u << 20);
  CHECK(memcmp(d + 0x24, hash.data(), 48) == 0);
  CHECK(memcmp(d + 0x54, key.data(), 97) == 0);
  for (uint32_t i = 97; i < 384; ++i) CHECK_EQ(d[0x54 + i], 0);
  CHECK(memcmp(d + 0x1d4, sig.data(), 96) == 0);
  for (uint32_t i = 96; i < 384; ++i) CHECK_EQ(d[0x1d4 + i], 0);
  CHECK_EQ(r64(d + 0x354), 0xaabbccdd00ull);
  // Rules.
  NvGspCotParams bad = p;
  const Bytes short_hash = fill(47, 1), long_key = fill(385, 1);
  bad.hash = view(short_hash);
  CHECK(!nv_gsp_fill_cot_payload(bad, ByteView(out.data(), out.size())));
  bad = p;
  bad.public_key = view(long_key);
  CHECK(!nv_gsp_fill_cot_payload(bad, ByteView(out.data(), out.size())));
  bad = p;
  bad.signature = view(long_key);
  CHECK(!nv_gsp_fill_cot_payload(bad, ByteView(out.data(), out.size())));
  CHECK(!nv_gsp_fill_cot_payload(p, ByteView(out.data(), 859)));
}

void test_boot_params() {
  NvGspFmcBootParams p;
  p.rm_desc_address = 0x123456789000ull;
  p.boot_args_address = 0xabcdef000ull;
  Bytes out(80, 0xcc);
  nv_gsp_fill_fmc_boot_params(p, ByteView(out.data(), out.size()));
  const uint8_t* d = out.data();
  CHECK_EQ(r32(d + 0x00), 0);
  CHECK_EQ(r32(d + 0x04), 0);
  CHECK_EQ(r32(d + 0x08), 1);
  CHECK_EQ(r32(d + 0x0c), 256);
  CHECK_EQ(r64(d + 0x10), 0x123456789000ull);
  CHECK_EQ(r64(d + 0x18), 0);
  CHECK_EQ(r32(d + 0x20), 0);
  CHECK_EQ(r32(d + 0x24), 1);
  CHECK_EQ(r32(d + 0x28), 2);
  CHECK_EQ(r32(d + 0x2c), 0);
  CHECK_EQ(r64(d + 0x30), 0xabcdef000ull);
  for (uint32_t i = 0x38; i < 0x50; ++i) CHECK_EQ(d[i], 0);
}

void test_lockdown() {
  const uint64_t params = 0x0000000312345000ull;
  {  // Locked (0xbadf41xx, then 0), the FMC not yet started, then lockdown bit, then released.
    Rig rig;
    rig.bar0.poke(G + 0x0f4, 0xbadf4123);
    rig.bar0.poke(G + 0x040, 0x12345000);
    rig.bar0.poke(G + 0x044, 0x3);
    rig.time.at(3000, [&] { rig.bar0.poke(G + 0x0f4, 0); });
    rig.time.at(6000, [&] { rig.bar0.poke(G + 0x0f4, 0x2400); });
    rig.time.at(9000, [&] { rig.bar0.poke(G + 0x040, 0); });
    rig.time.at(12000, [&] { rig.bar0.poke(G + 0x0f4, 0x0400); });
    CHECK(nv_gsp_wait_lockdown_release(rig.gsp, rig.time, params).ok());
    CHECK(rig.time.total_delay_us() >= 12000 && rig.time.total_delay_us() < 14000);
  }
  {  // An FMC error code.
    Rig rig;
    rig.bar0.poke(G + 0x0f4, 0x400);
    rig.bar0.poke(G + 0x040, 0xdead);
    const NvGspFspResult r = nv_gsp_wait_lockdown_release(rig.gsp, rig.time, params);
    CHECK(r.status == S::FmcError && r.code == 0xdead);
    // Same low word, other high word: also an error.
    rig.bar0.poke(G + 0x040, 0x12345000);
    rig.bar0.poke(G + 0x044, 0x4);
    CHECK(nv_gsp_wait_lockdown_release(rig.gsp, rig.time, params).status == S::FmcError);
  }
  {  // Never released (lockdown bit stays), never readable, dead.
    Rig rig;
    rig.bar0.poke(G + 0x0f4, 0x2000);
    CHECK(nv_gsp_wait_lockdown_release(rig.gsp, rig.time, params, 50'000).status == S::LockdownTimeout);
    Rig locked;
    locked.bar0.poke(G + 0x0f4, 0xbadf4100);
    CHECK(nv_gsp_wait_lockdown_release(locked.gsp, locked.time, params, 50'000).status == S::LockdownTimeout);
    CHECK(locked.bar0.read_count(G + 0x040) == 0);   // mailboxes are read only once HWCFG2 is readable
    locked.bar0.poke(G + 0x0f4, 0xffffffff);
    CHECK(nv_gsp_wait_lockdown_release(locked.gsp, locked.time, params).status == S::DeviceDead);
  }
}

struct Boot {
  Rig rig;
  Bytes image = fill(3000, 0x41), hash = fill(48, 0x42), key = fill(97, 0x43), sig = fill(96, 0x44);
  NvGspFmcImage fmc;
  NvGspWprLayout layout;
  Bytes cot;
  Boot() {
    fmc.cot_version = 2;
    fmc.image = view(image);
    fmc.hash = view(hash);
    fmc.public_key = view(key);
    fmc.signature = view(sig);
    layout.host_placed = false;
    layout.non_wpr_heap_size = 2 * kMiB + 128 * kKiB;
    layout.pmu_reserved_size = 0x1820000;
    rig.bar0.poke(0xad00bc, 0xff);
    rig.bar0.poke(G + 0x0f4, 0x400);
    rig.fsp.handler = [this](const Bytes& m) {
      cot = m;
      return FakeNvGspFsp::response(0x14, 0);
    };
  }
};

void test_fsp_boot() {
  {
    Boot b;
    NvGspFspBoot boot;
    CHECK(boot.boot(chip(0x1b2), b.fmc, b.layout, 0x5550000, 0x6660000, b.rig.gsp, b.rig.bar0, b.rig.time, b.rig.arena).ok());
    CHECK_EQ(b.cot.size(), 868);
    CHECK_EQ(FakeNvGspFsp::get(b.cot, 4), 0x1410de7eu);
    const uint8_t* d = b.cot.data() + 8;
    CHECK_EQ(r16(d), 2);
    CHECK_EQ(r16(d + 2), 860);
    const uint8_t* fmc_copy = reinterpret_cast<const uint8_t*>(r64(d + 4));
    CHECK(r64(d + 4) == boot.fmc_address() && memcmp(fmc_copy, b.image.data(), b.image.size()) == 0);
    CHECK_EQ(r64(d + 0x18), 28 * kMiB);
    CHECK_EQ(r32(d + 0x20), 1u << 20);
    CHECK(memcmp(d + 0x24, b.hash.data(), 48) == 0 && memcmp(d + 0x54, b.key.data(), 97) == 0 && memcmp(d + 0x1d4, b.sig.data(), 96) == 0);
    CHECK_EQ(r64(d + 0x354), boot.boot_params_address());
    const uint8_t* params = reinterpret_cast<const uint8_t*>(boot.boot_params_address());
    CHECK_EQ(r32(params + 0x08), 1);
    CHECK_EQ(r32(params + 0x0c), 256);
    CHECK_EQ(r64(params + 0x10), 0x5550000);
    CHECK_EQ(params[0x24], 1);
    CHECK_EQ(r32(params + 0x28), 2);
    CHECK_EQ(r64(params + 0x30), 0x6660000);
    CHECK_EQ(b.rig.arena.live_device_allocations(), 2);
    // Resume: the S/R metadata in the same page, FRTS fields 0.
    CHECK(boot.resume(chip(0x1b2), b.fmc, 0x7770000, kGspDmaTargetNoncoherentSystem, b.rig.gsp, b.rig.bar0, b.rig.time).ok());
    d = b.cot.data() + 8;
    CHECK_EQ(r64(d + 0x18), 0);
    CHECK_EQ(r32(d + 0x20), 0);
    CHECK_EQ(r64(d + 4), boot.fmc_address());
    CHECK_EQ(r32(params + 0x08), 2);
    CHECK_EQ(r64(params + 0x10), 0x7770000);
    CHECK_EQ(r64(params + 0x30), 0x6660000);
    CHECK(boot.resume(chip(0x1b2), b.fmc, 0x7770000, 3, b.rig.gsp, b.rig.bar0, b.rig.time).status == S::BadArgument);
    boot.release();
    CHECK_EQ(b.rig.arena.live_device_allocations(), 0);
    CHECK(boot.resume(chip(0x1b2), b.fmc, 0x7770000, 2, b.rig.gsp, b.rig.bar0, b.rig.time).status == S::BadArgument);
  }
  {  // GH100: COT version 1 and a 2 MiB reservation.
    Boot b;
    b.fmc.cot_version = 1;
    b.rig.bar0.poke(0x0200bc, 0xff);
    NvGspFspBoot boot;
    CHECK(boot.boot(chip(0x180), b.fmc, b.layout, 1, 2, b.rig.gsp, b.rig.bar0, b.rig.time, b.rig.arena).ok());
    CHECK_EQ(r16(b.cot.data() + 8), 1);
    CHECK_EQ(r64(b.cot.data() + 8 + 0x18), 28 * kMiB);   // ALIGN(2 MiB + 0x1820000, 2 MiB);
  }
  {  // FSP refuses the COT; the FMC reports an error; out of memory; wrong inputs.
    Boot b;
    b.rig.fsp.handler = [](const Bytes&) { return FakeNvGspFsp::response(0x14, 0x30); };
    NvGspFspBoot boot;
    NvGspFspResult r = boot.boot(chip(0x1b2), b.fmc, b.layout, 1, 2, b.rig.gsp, b.rig.bar0, b.rig.time, b.rig.arena);
    CHECK(r.status == S::FspError && r.code == 0x30);
    Boot e;
    e.rig.bar0.poke(G + 0x040, 0xbad);
    NvGspFspBoot boot_e;   // (declared after its arena, which must outlive it)
    r = boot_e.boot(chip(0x1b2), e.fmc, e.layout, 1, 2, e.rig.gsp, e.rig.bar0, e.rig.time, e.rig.arena);
    CHECK(r.status == S::FmcError && r.code == 0xbad);
    for (uint32_t n = 0; n < 2; ++n) {
      Boot o;
      NvGspFspBoot oom;
      o.rig.arena.fail_after(n);
      CHECK(oom.boot(chip(0x1b2), o.fmc, o.layout, 1, 2, o.rig.gsp, o.rig.bar0, o.rig.time, o.rig.arena).status == S::OutOfMemory);
      o.rig.arena.clear_failures();
      CHECK_EQ(o.rig.arena.live_device_allocations(), 0);
      CHECK(o.rig.fsp.received.empty());
    }
    Boot w;
    NvGspFspBoot other;
    CHECK(other.boot(chip(0x172), w.fmc, w.layout, 1, 2, w.rig.gsp, w.rig.bar0, w.rig.time, w.rig.arena).status == S::NotFspChip);
    w.layout.host_placed = true;
    CHECK(other.boot(chip(0x1b2), w.fmc, w.layout, 1, 2, w.rig.gsp, w.rig.bar0, w.rig.time, w.rig.arena).status == S::BadArgument);
    w.layout.host_placed = false;
    const Bytes long_key = fill(385, 1);
    w.fmc.public_key = view(long_key);
    CHECK(other.boot(chip(0x1b2), w.fmc, w.layout, 1, 2, w.rig.gsp, w.rig.bar0, w.rig.time, w.rig.arena).status == S::BadArgument);
    CHECK(w.rig.fsp.received.empty());
    // FSP's own boot never completes.
    Boot s;
    s.rig.bar0.poke(0xad00bc, 0);
    CHECK(other.boot(chip(0x1b2), s.fmc, s.layout, 1, 2, s.rig.gsp, s.rig.bar0, s.rig.time, s.rig.arena).status == S::SecureBootTimeout);
  }
}

}  // namespace

int main() {
  test_framing();
  test_secure_boot();
  test_transport();
  test_prc();
  test_cot_payload();
  test_boot_params();
  test_lockdown();
  test_fsp_boot();
  if (g_failed) {
    printf("NvGspFspTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvGspFspTest: all passed\n");
  return 0;
}
