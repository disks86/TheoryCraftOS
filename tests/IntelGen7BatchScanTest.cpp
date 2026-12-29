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

// Section 10 "Batch scanning" of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md: which path a batch takes (SECURE, SOL reset, length 0,
// alignment, the 256 KiB bias), the scan with its two outcomes and the trampoline of each chip, the ring commands of each path, the
// parser's tables against the Registers companion's part 2, and truncated and bit-flipped batches.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7BatchScan.hpp"

using namespace hardware::intel_gen7;
namespace im = hardware::intel_mem;
using im::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

const Gen7Variant kIvb = variant(0x0162), kByt = variant(0x0f31), kHsw = variant(0x0416);

constexpr uint32_t kNoop = 0, kEnd = 0x05000000, kUserInterrupt = 0x01000000;
constexpr uint32_t kLri1 = 0x11000001;   // MI_LOAD_REGISTER_IMM, one register

void test_plan(const Gen7Variant& v) {
  Gen7BatchPlan p;
  Gen7BatchRequest r;
  r.length = 64;
  CHECK(plan_batch(v, r, &p) == 0 && p.path == Gen7BatchPath::Scanned && !p.sol_reset && p.bias == 0);
  CHECK(p.parser == (v.hsw() ? im::ParserEngine::HaswellRender : im::ParserEngine::IvyBridgeRender));
  r.length = 0;
  CHECK(plan_batch(v, r, &p) == 0 && p.path == Gen7BatchPath::Unscanned);
  // SECURE: DRM master and CAP_SYS_ADMIN, both.
  r.flags = kExecSecure;
  CHECK(plan_batch(v, r, &p) == -1);
  r.drm_master = true;
  CHECK(plan_batch(v, r, &p) == -1);
  r.sys_admin = true;
  r.length = 64;
  CHECK(plan_batch(v, r, &p) == 0 && p.path == Gen7BatchPath::Secure);
  // SOL reset: render only.
  r = {};
  r.flags = kExecSolReset;
  r.length = 8;
  CHECK(plan_batch(v, r, &p) == 0 && p.sol_reset);
  r.engine = Engine::Blitter;
  CHECK(plan_batch(v, r, &p) == -22);
  r.engine = Engine::Video;
  CHECK(plan_batch(v, r, &p) == -22);
  // Alignment of the start offset and the length.
  r = {};
  r.length = 12;
  CHECK(plan_batch(v, r, &p) == -22);
  r.length = 16;
  r.start_offset = 4;
  CHECK(plan_batch(v, r, &p) == -22);
  // The 256 KiB bias: relocated and not pinned.
  r.start_offset = 8;
  r.relocations = true;
  CHECK(plan_batch(v, r, &p) == 0 && p.bias == 256 * 1024);
  r.pinned = true;
  CHECK(plan_batch(v, r, &p) == 0 && p.bias == 0);
  // Every engine of the chip has a parser; the video enhancement engine exists only on Haswell.
  r = {};
  r.length = 8;
  for (Engine e : {Engine::Video, Engine::Blitter}) {
    r.engine = e;
    CHECK(plan_batch(v, r, &p) == 0 && p.path == Gen7BatchPath::Scanned && p.parser != im::ParserEngine::None);
  }
  r.engine = Engine::VideoEnhance;
  CHECK(plan_batch(v, r, &p) == (v.hsw() ? 0 : -22));
  CHECK(plan_batch(v, r, nullptr) == -22);
}

void test_scan(const Gen7Variant& v) {
  Gen7BatchRequest r;
  Gen7BatchPlan p;
  constexpr uint32_t kAddress = 0x00040000;
  // Clean: privileged, the trampoline ends.
  {
    const uint32_t batch[] = {kLri1, 0x2300, 5, kEnd};
    r.length = sizeof(batch);
    CHECK(plan_batch(v, r, &p) == 0);
    std::vector<uint32_t> shadow(shadow_dwords(r.length), 0xdead);
    im::ParseResult result;
    CHECK(scan_batch(v, p, ArrayView<const uint32_t>(batch), kAddress, ArrayView<uint32_t>(shadow.data(), shadow.size()), &result) == 0);
    CHECK(result.verdict == im::ParseVerdict::Privileged);
    for (uint32_t i = 0; i < 4; ++i) CHECK(shadow[i] == batch[i]);
    CHECK(shadow[4] == kEnd);
  }
  // A violation (a rejected command, a register outside the whitelist): shadow[0] ends, the trampoline jumps to the user's batch
  // non-secure (bit 8 on Ivy Bridge and Bay Trail, bit 13 alone on Haswell).
  const uint32_t violations[2][4] = {{kNoop, kUserInterrupt, kNoop, kEnd}, {kLri1, 0x2000, 1, kEnd}};
  for (const auto& batch : violations) {
    r.length = 16;
    CHECK(plan_batch(v, r, &p) == 0);
    std::vector<uint32_t> shadow(shadow_dwords(r.length), 0xdead);
    im::ParseResult result;
    CHECK(scan_batch(v, p, ArrayView<const uint32_t>(batch, 4), kAddress, ArrayView<uint32_t>(shadow.data(), shadow.size()), &result) == 0);
    CHECK(result.verdict == im::ParseVerdict::Unprivileged);
    CHECK(shadow[0] == kEnd);
    CHECK((shadow[4] & 0xff800000u) == 0x18800000u);
    CHECK(((shadow[4] >> 13) & 1u) == (v.hsw() ? 1u : 0u));
    CHECK(((shadow[4] >> 8) & 1u) == (v.hsw() ? 0u : 1u));
    CHECK(shadow[5] == kAddress);
  }
  // Structural errors: no MI_BATCH_BUFFER_END, a command past the end, an unknown client.
  const uint32_t structural[3][2] = {{kNoop, kNoop}, {kNoop, kLri1}, {0x40000000, kEnd}};
  for (const auto& batch : structural) {
    r.length = 8;
    CHECK(plan_batch(v, r, &p) == 0);
    std::vector<uint32_t> shadow(shadow_dwords(8));
    im::ParseResult result;
    CHECK(scan_batch(v, p, ArrayView<const uint32_t>(batch, 2), kAddress, ArrayView<uint32_t>(shadow.data(), shadow.size()), &result) ==
          -22);
  }
  // Bad arguments: a shadow of the wrong size, an unscanned plan, no result.
  {
    const uint32_t batch[] = {kNoop, kEnd};
    r.length = 8;
    CHECK(plan_batch(v, r, &p) == 0);
    std::vector<uint32_t> shadow(shadow_dwords(8));
    im::ParseResult result;
    CHECK(scan_batch(v, p, ArrayView<const uint32_t>(batch), kAddress, ArrayView<uint32_t>(shadow.data(), 3), &result) == -22);
    CHECK(scan_batch(v, p, ArrayView<const uint32_t>(batch), kAddress, ArrayView<uint32_t>(shadow.data(), shadow.size()), nullptr) == -22);
    CHECK(scan_batch(v, p, ArrayView<const uint32_t>(batch), kAddress + 4, ArrayView<uint32_t>(shadow.data(), shadow.size()), &result) ==
          -22);
    Gen7BatchPlan unscanned = p;
    unscanned.path = Gen7BatchPath::Unscanned;
    CHECK(scan_batch(v, unscanned, ArrayView<const uint32_t>(batch), kAddress, ArrayView<uint32_t>(shadow.data(), shadow.size()),
                     &result) == -22);
  }
}

// Truncation and bit flips: whatever the input, the scan returns a verdict and never writes outside the shadow.
void test_fuzz(const Gen7Variant& v) {
  const uint32_t base[] = {kLri1, 0x2300, 5, 0x7a000003, 0x00100000, 0, 0, 0, kNoop, kEnd};
  Gen7BatchRequest r;
  Gen7BatchPlan p;
  uint32_t seed = 0x1234567u;
  for (uint32_t round = 0; round < 4000; ++round) {
    std::vector<uint32_t> batch(base, base + 10);
    seed = seed * 1664525u + 1013904223u;
    batch[(seed >> 8) % batch.size()] ^= 1u << ((seed >> 20) & 31u);
    const uint32_t keep = round % 2 == 0 ? 10u : 2u * (1u + (seed >> 4) % 5u);
    batch.resize(keep);
    r.length = keep * 4;
    if (plan_batch(v, r, &p) != 0) continue;
    std::vector<uint32_t> shadow(shadow_dwords(r.length) + 1, 0xabcd);
    im::ParseResult result;
    const int32_t st = scan_batch(v, p, ArrayView<const uint32_t>(batch.data(), batch.size()), 0x10000,
                                  ArrayView<uint32_t>(shadow.data(), shadow.size() - 1), &result);
    CHECK(st == 0 || st == -22);
    CHECK(shadow.back() == 0xabcd);
  }
}

void test_emit(const Gen7Variant& v) {
  IntelGen7Commands commands(v, 0x1000);
  Gen7BatchPlan p;
  Gen7BatchAddresses a{0x00200000, 0x00800000, 0x00300000, 64};
  uint32_t ring[32] = {};
  const uint32_t user_bits = 0x18800000u | (1u << 8) | (v.hsw() ? (1u << 13) : 0u);
  // Scanned with SOL reset: LRI of the four SO_WRITE_OFFSET registers, MI_NOOP, the shadow privileged, the trampoline non-secure.
  p.path = Gen7BatchPath::Scanned;
  p.sol_reset = true;
  {
    im::IntelMemCommandWriter w(ArrayView<uint32_t>(ring, 32));
    CHECK(emit_batch(commands, p, a, w) == MemStatus::Ok);
    CHECK(w.count() == emit_batch_dwords(p) && w.count() == 14);
    CHECK(ring[0] == (0x11000000u | 7u) && ring[1] == 0x5280 && ring[2] == 0 && ring[7] == 0x528c && ring[9] == kNoop);
    CHECK(ring[10] == 0x18800000u && ring[11] == 0x00800000u);
    CHECK(ring[12] == user_bits && ring[13] == 0x00300000u + 64);
  }
  // Secure: one privileged start of the batch; unscanned: one non-secure start.
  p.sol_reset = false;
  p.path = Gen7BatchPath::Secure;
  {
    im::IntelMemCommandWriter w(ArrayView<uint32_t>(ring, 32));
    CHECK(emit_batch(commands, p, a, w) == MemStatus::Ok && w.count() == 2 && ring[0] == 0x18800000u && ring[1] == a.batch);
  }
  p.path = Gen7BatchPath::Unscanned;
  {
    im::IntelMemCommandWriter w(ArrayView<uint32_t>(ring, 32));
    CHECK(emit_batch(commands, p, a, w) == MemStatus::Ok && w.count() == 2 && ring[0] == user_bits && ring[1] == a.batch);
  }
  // No room: nothing written. Bad trampoline offsets.
  p.path = Gen7BatchPath::Scanned;
  p.sol_reset = true;
  for (uint32_t room = 0; room < 14; ++room) {
    uint32_t small[16];
    for (uint32_t& d : small) d = 0x77;
    im::IntelMemCommandWriter w(ArrayView<uint32_t>(small, room));
    CHECK(emit_batch(commands, p, a, w) == MemStatus::NoSpace && w.count() == 0);
    CHECK(small[0] == 0x77);
  }
  im::IntelMemCommandWriter w(ArrayView<uint32_t>(ring, 32));
  Gen7BatchAddresses bad = a;
  bad.length = 12;
  CHECK(emit_batch(commands, p, bad, w) == MemStatus::BadArgument);
  bad.length = 0;
  CHECK(emit_batch(commands, p, bad, w) == MemStatus::BadArgument);
  bad = a;
  bad.shadow_ppgtt = 0xfffffff8u;
  CHECK(emit_batch(commands, p, bad, w) == MemStatus::BadArgument);
  CHECK(w.count() == 0);
}

}  // namespace

int main() {
  const char* first = nullptr;
  const uint32_t mismatches = parser_table_mismatches(&first);
  if (mismatches != 0) printf("parser tables differ: %u, first %s\n", mismatches, first ? first : "?");
  CHECK(mismatches == 0);
  for (const Gen7Variant& v : {kIvb, kByt, kHsw}) {
    test_plan(v);
    test_scan(v);
    test_fuzz(v);
    test_emit(v);
  }
  if (g_failed) {
    printf("IntelGen7BatchScanTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7BatchScanTest: all passed\n");
  return 0;
}
