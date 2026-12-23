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

// PMPEG and PCRYPT against docs/Hardware/Nvidia/NV50Tesla.md 13.2, 13.4 and 10.8: the exact init writes in the document's order, the
// busy wait with its timeout and a dead device, the context image words, the PMPEG first-bind case and a real error, the PCRYPT
// interrupt with its channel decode, QUERY as an event, and the acknowledges.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNv50Check.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Media.hpp"

using namespace hardware::nv_nv50;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

namespace {

void mpeg_init() {
  RegisterModel bar0("bar0", 0x1000000);
  FakeDriverTime time;
  bar0.poke(kMpegEnable, 0x10);   // whatever was there: written 0 first, so bit 0 is all that is set at the end
  bar0.define(kMpegStatus).script({1, 1, 0});
  CHECK(nv50_mpeg_init(bar0, time) == Nv50MediaStatus::Ok);
  CHECK(bar0.wrote_exactly({{kMpegEnable, 0},
                            {kMpegUnk314, 0x100},
                            {kMpegCtxswAck, 0x1a},
                            {kMpegUnk220, 0x44},
                            {kMpegConfig, 0x00801ec1},
                            {kMpegUnk390, 0},
                            {kMpegUnk394, 0},
                            {kMpegUnk398, 0},
                            {kMpegEnable, 1},
                            {kMpegIntr, 0xffffffffu},
                            {kMpegIntrEn, 0xffffffffu}}));
  CHECK(bar0.read_count(kMpegStatus) >= 3);
  // Never idle: Timeout after 2 s.
  RegisterModel busy("busy", 0x1000000);
  busy.poke(kMpegStatus, 1);
  FakeDriverTime t2;
  const uint64_t start = t2.now_us();
  CHECK(nv50_mpeg_init(busy, t2) == Nv50MediaStatus::Timeout);
  CHECK(t2.now_us() - start >= kMediaIdleTimeoutUs);
  // Dead device: refused at the read-back, before the interrupt registers.
  RegisterModel dead("dead", 0x1000000);
  dead.set_dead(true);
  CHECK(nv50_mpeg_init(dead, time) == Nv50MediaStatus::NoDevice);
  // Fini.
  bar0.clear_log();
  nv50_mpeg_fini(bar0);
  CHECK(bar0.wrote_exactly({{kMpegIntrEn, 0}}));
  CHECK(bar0.violations().empty());
}

uint32_t word(const std::vector<uint8_t>& b, size_t at) {
  return uint32_t{b[at]} | uint32_t{b[at + 1]} << 8 | uint32_t{b[at + 2]} << 16 | uint32_t{b[at + 3]} << 24;
}

void mpeg_context() {
  std::vector<uint8_t> image(kMpegContextBytes, 0);
  CHECK(nv50_mpeg_context_fill(ByteView(image.data(), image.size())) == Nv50MediaStatus::Ok);
  for (size_t at = 0; at < image.size(); at += 4) {
    const uint32_t expected = at == 0x70 ? 0x00801ec1u : at == 0x7c ? 0x0000037cu : 0u;
    CHECK(word(image, at) == expected);
  }
  // Little-endian in memory.
  CHECK(image[0x70] == 0xc1 && image[0x73] == 0x00 && image[0x7c] == 0x7c && image[0x7d] == 0x03);
  // Too small: refused, nothing written.
  std::vector<uint8_t> small(kMpegContextBytes - 4, 0);
  CHECK(nv50_mpeg_context_fill(ByteView(small.data(), small.size())) == Nv50MediaStatus::BadArgument);
  for (uint8_t b : small) CHECK(b == 0);
  CHECK(nv50_mpeg_context_fill(ByteView()) == Nv50MediaStatus::BadArgument);
}

void mpeg_interrupt() {
  RegisterModel bar0("bar0", 0x1000000);
  bar0.define(kMpegIntr).write_one_to_clear();
  // Nothing pending (GT215: INTR_0 bit 0 may be MSPPP's): no writes.
  Nv50MpegInterrupt r;
  CHECK(!nv50_mpeg_intr(bar0, &r) && bar0.write_count() == 0);
  // The first bind: 0xb308 = 0x100, then the acknowledge; no error left.
  bar0.poke(kMpegIntr, kMpegIntrBind);
  bar0.poke(kMpegType, 0x20);
  bar0.poke(kMpegMethod, 0);
  CHECK(nv50_mpeg_intr(bar0, &r));
  CHECK(r.bind && r.unhandled == 0 && r.status == kMpegIntrBind && r.type == 0x20);
  CHECK(bar0.wrote_exactly({{kMpegBindAck, 0x100}, {kMpegIntr, kMpegIntrBind}, {kMpegType, 1}}));
  CHECK(bar0.peek(kMpegIntr) == 0);
  // Bit 24 with another method: an error, not the bind case.
  bar0.clear_log();
  bar0.poke(kMpegIntr, kMpegIntrBind | 0x1);
  bar0.poke(kMpegType, 0x20);
  bar0.poke(kMpegMethod, 0x104);
  bar0.poke(kMpegData, 0xdead);
  CHECK(nv50_mpeg_intr(bar0, &r));
  CHECK(!r.bind && r.unhandled == (kMpegIntrBind | 1u) && r.method == 0x104 && r.data == 0xdead);
  CHECK(bar0.wrote_exactly({{kMpegIntr, kMpegIntrBind | 1u}, {kMpegType, 1}}));
  // Type 0x20 and method 0 without bit 24: an error too.
  bar0.clear_log();
  bar0.poke(kMpegIntr, 0x2);
  bar0.poke(kMpegMethod, 0);
  CHECK(nv50_mpeg_intr(bar0, &r) && !r.bind && r.unhandled == 0x2);
  CHECK(bar0.writes_to(kMpegBindAck).empty());
  // A dead device: not handled, nothing written.
  RegisterModel dead("dead", 0x1000000);
  dead.set_dead(true);
  CHECK(!nv50_mpeg_intr(dead, &r) && dead.write_count() == 0);
  CHECK(!nv50_mpeg_intr(bar0, nullptr));
}

void crypt() {
  RegisterModel bar0("bar0", 0x1000000);
  bar0.define(kCryptIntr).write_one_to_clear().reset_value(0x5);
  nv50_crypt_init(bar0);
  CHECK(bar0.wrote_exactly({{kCryptIntr, 0xffffffffu}, {kCryptIntrEn, 0xffffffbfu}, {kCryptUnk00c, 0x10}}));
  CHECK(bar0.peek(kCryptIntr) == 0);
  bar0.clear_log();
  Nv50CryptInterrupt r;
  CHECK(!nv50_crypt_intr(bar0, &r) && bar0.write_count() == 0);
  // ILLEGAL_MTHD on the channel whose instance block is at 0x0123_4000 (bit 31 of 0x102188 is not part of it).
  bar0.poke(kCryptIntr, kCryptIllegalMethod);
  bar0.poke(kCryptMethod, 0x2fc);
  bar0.poke(kCryptData, 0x77);
  bar0.poke(kCryptChannel, 0x80001234u);
  CHECK(nv50_crypt_intr(bar0, &r));
  CHECK(r.status == kCryptIllegalMethod && r.errors == kCryptIllegalMethod && !r.query && r.method == 0x2fc && r.data == 0x77);
  CHECK(r.instance == 0x1234000ull);
  CHECK(bar0.wrote_exactly({{kCryptIntr, kCryptIllegalMethod}, {kCryptUnk00c, 0x10}}));
  CHECK(bar0.peek(kCryptIntr) == 0);
  CHECK(nv50_crypt_error_name(r.errors)[0] == 'I');
  // QUERY alone: an event, no error.
  bar0.clear_log();
  bar0.poke(kCryptIntr, kCryptQuery);
  CHECK(nv50_crypt_intr(bar0, &r) && r.query && r.errors == 0);
  // FAULT with QUERY, and an unknown bit.
  bar0.poke(kCryptIntr, kCryptQuery | kCryptFault | (1u << 5));
  CHECK(nv50_crypt_intr(bar0, &r) && r.query && r.errors == (kCryptFault | (1u << 5)));
  CHECK(nv50_crypt_error_name(kCryptFault) != nv50_crypt_error_name(kCryptInvalidState));
  CHECK(nv50_crypt_error_name(1u << 5)[0] == 'u' && nv50_crypt_error_name(0)[0] == 'n');
  // Dead: nothing written.
  RegisterModel dead("dead", 0x1000000);
  dead.set_dead(true);
  CHECK(!nv50_crypt_intr(dead, &r) && dead.write_count() == 0);
  bar0.clear_log();
  nv50_crypt_fini(bar0);
  CHECK(bar0.wrote_exactly({{kCryptIntrEn, 0}}));
  for (Nv50MediaStatus s : {Nv50MediaStatus::Ok, Nv50MediaStatus::Timeout, Nv50MediaStatus::NoDevice, Nv50MediaStatus::BadArgument}) {
    CHECK(nv50_media_status_name(s)[0] != '?');
  }
}

}  // namespace

int main() {
  mpeg_init();
  mpeg_context();
  mpeg_interrupt();
  crypt();
  return nv50test::report("Nv50MediaTest");
}
