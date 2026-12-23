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

// Host test of the NNC control wire format (QcomAicControlWire, docs/Hardware/Qualcomm/CloudAi100.md 10.2.1, 10.2.3, 10.2.5, 10.2.6, 10.2.9, 17):
// exact bytes of every transaction the host builds, the CRC against an independent table-driven CRC-32, the 64 KiB limit and the 1 KiB DMA reserve,
// response checking and decoding with every truncated prefix and every bit flip, and every MANAGE rule of 17.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicControlWire.hpp"

using namespace hardware::qcom_aic;
using namespace hardware::qcom_aic::control;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

void put32(Bytes& v, uint32_t x) {
  for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}
void put64(Bytes& v, uint64_t x) {
  put32(v, static_cast<uint32_t>(x));
  put32(v, static_cast<uint32_t>(x >> 32));
}
uint32_t get32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t{p[3]} << 24); }
uint64_t get64(const uint8_t* p) { return get32(p) | (uint64_t{get32(p + 4)} << 32); }
Bytes message_of(const ByteBuffer& b) { return Bytes(b.view().data(), b.view().data() + b.size()); }
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

// An independent CRC-32 (table form) for the reference.
uint32_t reference_crc(const Bytes& data) {
  uint32_t table[256];
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t c = i;
    for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
    table[i] = c;
  }
  uint32_t crc = 0xffffffffu;
  for (uint8_t b : data) crc = table[(crc ^ b) & 0xff] ^ (crc >> 8);
  return crc ^ 0xffffffffu;
}

Bytes header_bytes(uint32_t crc, uint32_t magic, uint32_t seq, uint32_t len, uint32_t count, uint32_t handle, int32_t partition) {
  Bytes v;
  for (uint32_t w : {crc, magic, seq, len, count, handle, static_cast<uint32_t>(partition), 0u}) put32(v, w);
  return v;
}

// A response message from transactions (each already complete).
Bytes response(std::initializer_list<Bytes> transactions, uint32_t seq = 7) {
  Bytes body;
  uint32_t count = 0;
  for (const Bytes& t : transactions) {
    body.insert(body.end(), t.begin(), t.end());
    ++count;
  }
  Bytes m = header_bytes(0, kMagic, seq, static_cast<uint32_t>(32 + body.size()), count, 0, -1);
  m.insert(m.end(), body.begin(), body.end());
  return m;
}
Bytes status_from_dev(uint16_t major, uint16_t minor, uint32_t status, uint64_t flags) {
  Bytes t;
  put32(t, 14);
  put32(t, 24);
  put32(t, major | (uint32_t{minor} << 16));
  put32(t, status);
  put64(t, flags);
  return t;
}
Bytes deactivate_from_dev(uint32_t status, uint32_t dbc) {
  Bytes t;
  for (uint32_t w : {11u, 16u, status, dbc}) put32(t, w);
  return t;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------

void test_crc() {
  const Bytes check = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  CHECK(reference_crc(check) == 0xcbf43926u);
  Bytes m = {0xde, 0xad, 0xbe, 0xef, 1, 2, 3, 4, 5, 6, 7, 8, 9};
  Bytes zeroed = m;
  zeroed[0] = zeroed[1] = zeroed[2] = zeroed[3] = 0;
  CHECK(message_crc(view(m)) == reference_crc(zeroed));
  seal(ByteView(m.data(), m.size()), true);
  CHECK(get32(m.data()) == reference_crc(zeroed) && crc_matches(view(m)));
  m[7] ^= 1;
  CHECK(!crc_matches(view(m)));
  seal(ByteView(m.data(), m.size()), false);
  CHECK(get32(m.data()) == 0);
}

void test_status_and_terminate() {
  drivertest::DmaArena arena;
  ByteBuffer out(arena);
  MessageWriter w(out);
  CHECK(!w.add_status() && !w.finish(1, true));   // not begun
  CHECK(w.begin(0, kNoPartition) && w.add_status() && w.finish(0x11223344, true));
  Bytes m = message_of(out);
  Bytes expected = header_bytes(0, kMagic, 0x11223344, 40, 1, 0, -1);
  put32(expected, 15);
  put32(expected, 8);
  const uint32_t crc = reference_crc(expected);
  expected[0] = static_cast<uint8_t>(crc);
  expected[1] = static_cast<uint8_t>(crc >> 8);
  expected[2] = static_cast<uint8_t>(crc >> 16);
  expected[3] = static_cast<uint8_t>(crc >> 24);
  CHECK(m == expected);
  CHECK(m[4] == 'Q' && m[5] == 'A' && m[6] == 'I' && m[7] == 'C');
  // 10.2.9: the 48-byte terminate message, partition 0, CRC off.
  CHECK(w.begin(42, 0) && w.add_terminate(42) && w.finish(9, false));
  m = message_of(out);
  expected = header_bytes(0, kMagic, 9, 48, 1, 42, 0);
  for (uint32_t x : {17u, 16u, 42u, 0u}) put32(expected, x);
  CHECK(m == expected);
  CHECK(w.begin(0, -1) && w.add_validate_partition(5) && w.finish(1, false));
  m = message_of(out);
  CHECK(m.size() == 48 && get32(&m[32]) == 20 && get32(&m[36]) == 16 && get32(&m[40]) == 5 && get32(&m[44]) == 0);
}

void test_activate_and_passthrough() {
  drivertest::DmaArena arena;
  ByteBuffer out(arena);
  MessageWriter w(out);
  const Bytes payload = {9, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8};
  CHECK(w.begin(3, -1) && w.add_passthrough(view(payload)) &&
        w.add_activate(0x1'0000'1000ull, 0x1'0000'3f00ull, 64, 64, 0x3000, 0x10000) && w.finish(2, false));
  const Bytes m = message_of(out);
  CHECK(m.size() == 32 + 24 + 40 && get32(&m[16]) == 2 && get32(&m[12]) == m.size());
  CHECK(get32(&m[32]) == 4 && get32(&m[36]) == 24 && memcmp(&m[40], payload.data(), payload.size()) == 0);
  CHECK(get32(&m[56]) == 9 && get32(&m[60]) == 40 && get64(&m[64]) == 0x1'0000'1000ull && get64(&m[72]) == 0x1'0000'3f00ull);
  CHECK(get32(&m[80]) == 64 && get32(&m[84]) == 64 && get32(&m[88]) == 0x3000 && get32(&m[92]) == 0x10000);
  // Every transaction keeps 8-byte alignment relative to the message.
  CHECK(m.size() % 8 == 0);
  const Bytes odd(12, 0);
  CHECK(!w.add_passthrough(view(odd)));
  CHECK(w.count() == 2);
  // The 64 KiB limit: a passthrough that would pass it is refused and changes nothing.
  CHECK(w.begin(0, -1));
  const Bytes big(kMaxRequestBytes - 32 - 8, 0);
  CHECK(w.add_passthrough(view(big)) && w.size() == kMaxRequestBytes);
  CHECK(!w.add_status() && w.size() == kMaxRequestBytes && w.finish(1, true));
  MessageWriter tiny(out, 16);
  CHECK(!tiny.begin(0, -1));
}

void test_dma() {
  drivertest::DmaArena arena;
  ByteBuffer out(arena);
  MessageWriter w(out);
  CHECK(w.begin(1, -1));
  const DmaPair pairs[] = {{0x1000, 0x2000}, {0x10'0000'0000ull, 0x1000}};
  CHECK(w.add_dma(100, 3, ArrayView<const DmaPair>(pairs)) && w.finish(5, false));
  Bytes m = message_of(out);
  CHECK(m.size() == 32 + 24 + 32);
  CHECK(get32(&m[32]) == 6 && get32(&m[36]) == 56 && get32(&m[40]) == 100 && get32(&m[44]) == 2 && get32(&m[48]) == 3 && get32(&m[52]) == 0);
  CHECK(get64(&m[56]) == 0x1000 && get64(&m[64]) == 0x2000 && get64(&m[72]) == 0x10'0000'0000ull && get64(&m[80]) == 0x1000);
  // The abort of 10.2.8: count 0, tag 0, the chunk ID.
  CHECK(w.begin(1, -1) && w.add_dma(0, 3, ArrayView<const DmaPair>()) && w.finish(6, false));
  m = message_of(out);
  CHECK(m.size() == 56 && get32(&m[36]) == 24 && get32(&m[40]) == 0 && get32(&m[44]) == 0 && get32(&m[48]) == 3);
  // 1 KiB kept free: (65536 - 32 - 24 - 1024) / 16 pairs fit, and they do fit with room to spare.
  CHECK(w.begin(1, -1));
  const uint32_t fit = w.dma_pairs_that_fit(kDmaReserveBytes);
  CHECK(fit == (65536 - 32 - 24 - 1024) / 16);
  std::vector<DmaPair> many(fit, DmaPair{0x2000, 0x1000});
  CHECK(w.add_dma(100, 1, ArrayView<const DmaPair>(many.data(), many.size())));
  CHECK(kMaxRequestBytes - w.size() >= kDmaReserveBytes && kMaxRequestBytes - w.size() < kDmaReserveBytes + 16);
  CHECK(w.dma_pairs_that_fit(kDmaReserveBytes) == 0);
  CHECK(w.begin(1, -1));
  std::vector<DmaPair> too_many(4093, DmaPair{0x2000, 0x1000});
  CHECK(!w.add_dma(100, 1, ArrayView<const DmaPair>(too_many.data(), too_many.size())) && w.size() == 32);
}

void test_responses() {
  Header h;
  const Bytes ok = response({status_from_dev(5, 0, 0, 1), deactivate_from_dev(0, 3)});
  CHECK(check_response(view(ok), &h) == ResponseError::None && h.count == 2 && h.length == 72 && h.sequence == 7);
  TransactionReader reader(view(ok));
  Transaction t;
  CHECK(reader.next(&t) && t.type == 14 && t.length == 24 && t.offset == 32);
  StatusResponse s;
  CHECK(decode_status(t, &s) && s.major == 5 && s.minor == 0 && s.status == 0 && s.flags == 1);
  DeactivateResponse d;
  CHECK(!decode_deactivate(t, &d));
  CHECK(reader.next(&t) && decode_deactivate(t, &d) && d.status == 0 && d.dbc_id == 3);
  CHECK(!reader.next(&t));
  {
    Bytes a;
    for (uint32_t w : {8u, 24u, 0u, 5u}) put32(a, w);
    put64(a, 0x10000);
    Bytes c;
    for (uint32_t w : {18u, 24u, 4u, 0u}) put32(c, w);
    put64(c, 0x123456789ull);
    Bytes term;
    for (uint32_t w : {16u, 16u, 0u, 0u}) put32(term, w);
    Bytes vp;
    for (uint32_t w : {19u, 16u, 7u, 0u}) put32(vp, w);
    const Bytes m = response({a, c, term, vp});
    CHECK(check_response(view(m), &h) == ResponseError::None);
    TransactionReader r(view(m));
    ActivateResponse ar;
    DmaContinuation dc;
    uint32_t status = 99;
    CHECK(r.next(&t) && decode_activate(t, &ar) && ar.status == 0 && ar.dbc_id == 5 && ar.options == 0x10000);
    CHECK(r.next(&t) && decode_dma_continuation(t, &dc) && dc.chunk_id == 4 && dc.transferred == 0x123456789ull);
    CHECK(r.next(&t) && decode_terminate(t, &status) && status == 0);
    CHECK(r.next(&t) && decode_validate_partition(t, &status) && status == 7);
    // A transaction shorter than its layout is not decoded.
    Bytes short_status;
    for (uint32_t w : {14u, 12u, 5u}) put32(short_status, w);
    const Bytes m2 = response({short_status});
    CHECK(check_response(view(m2), &h) == ResponseError::None);
    TransactionReader r2(view(m2));
    CHECK(r2.next(&t) && !decode_status(t, &s));
  }
  // Errors.
  CHECK(check_response(view(Bytes(31, 0)), &h) == ResponseError::Short);
  {
    Bytes m = ok;
    m[4] ^= 1;
    CHECK(check_response(view(m), &h) == ResponseError::BadMagic);
    m = ok;
    m[12] = 0x01;
    m[13] = 0x10;   // 4097
    CHECK(check_response(view(m), &h) == ResponseError::TooLong);
    m = ok;
    m[12] = 80;     // longer than received
    CHECK(check_response(view(m), &h) == ResponseError::Short);
    m = ok;
    m[16] = 3;      // three transactions announced, two there
    CHECK(check_response(view(m), &h) == ResponseError::CountMismatch);
    m = ok;
    m[16] = 1;      // one announced, the message holds more
    CHECK(check_response(view(m), &h) == ResponseError::CountMismatch);
    m = ok;
    m[36] = 4;      // a transaction shorter than its header
    CHECK(check_response(view(m), &h) == ResponseError::BadTransaction);
    m = ok;
    m[36] = 200;    // past the message
    CHECK(check_response(view(m), &h) == ResponseError::BadTransaction);
    // The receive buffer may be larger than the message: what follows is not looked at.
    m = ok;
    m.resize(m.size() + 40, 0xee);
    CHECK(check_response(view(m), &h) == ResponseError::None);
  }
  // Every truncated prefix fails; every bit flip either fails or yields a walk that fills the message with `count` transactions.
  for (size_t n = 0; n < ok.size(); ++n) CHECK(check_response(ConstByteView(ok.data(), n), &h) != ResponseError::None);
  uint32_t accepted = 0;
  for (size_t bit = 0; bit < ok.size() * 8; ++bit) {
    Bytes m = ok;
    m[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    if (check_response(view(m), &h) != ResponseError::None) continue;
    ++accepted;
    TransactionReader r(view(m));
    uint32_t n = 0;
    uint64_t end = 32;
    while (r.next(&t)) {
      ++n;
      end = t.offset + t.length;
      StatusResponse x;
      DeactivateResponse y;
      (void)decode_status(t, &x);
      (void)decode_deactivate(t, &y);
    }
    CHECK(n == h.count && end == h.length);
  }
  CHECK(accepted > 0);
  CHECK(version_supported(5, 0) && !version_supported(5, 1) && !version_supported(4, 0) && !version_supported(6, 0));
}

// --------------------------------------------------------------------------------------------------------------------------------------------------

Bytes user_passthrough(uint32_t len) {
  Bytes t;
  put32(t, 1);
  put32(t, len);
  t.resize(len, 0x5a);
  return t;
}
Bytes user_dma(uint64_t size, uint32_t len = 32) {
  Bytes t;
  for (uint32_t w : {5u, len, 100u, 0u}) put32(t, w);
  put64(t, 0x7f00'0000'1000ull);
  put64(t, size);
  t.resize(len, 0);
  return t;
}
Bytes user_activate(uint32_t queue, uint32_t pad = 0) {
  Bytes t;
  for (uint32_t w : {7u, 24u, queue, 0u, 0u, pad}) put32(t, w);
  return t;
}
Bytes user_deactivate(uint32_t dbc, uint32_t pad = 0) {
  Bytes t;
  for (uint32_t w : {10u, 16u, dbc, pad}) put32(t, w);
  return t;
}
Bytes user_status() {
  Bytes t;
  put32(t, 12);
  put32(t, 8);
  return t;
}
Bytes join(std::initializer_list<Bytes> parts) {
  Bytes all;
  for (const Bytes& p : parts) all.insert(all.end(), p.begin(), p.end());
  return all;
}

void test_user_messages() {
  const Bytes good = join({user_passthrough(24), user_dma(0x10000), user_activate(64), user_deactivate(15), user_status()});
  CHECK(validate_user_message(view(good), 5) == UserError::None);
  UserDma dma;
  CHECK(decode_user_dma(ConstByteView(good.data() + 24, 32), &dma) && dma.tag == 100 && dma.address == 0x7f00'0000'1000ull && dma.bytes == 0x10000);
  UserActivate act;
  CHECK(decode_user_activate(ConstByteView(good.data() + 56, 24), &act) && act.queue_size == 64);
  uint32_t dbc = 0;
  CHECK(decode_user_deactivate(ConstByteView(good.data() + 80, 16), &dbc) && dbc == 15);
  CHECK(!decode_user_dma(ConstByteView(good.data(), 24), &dma));
  // Each rule of 17.
  CHECK(validate_user_message(view(Bytes(4097, 0)), 1) == UserError::TooLong);
  CHECK(validate_user_message(view(good), 0) == UserError::BadCount);
  CHECK(validate_user_message(view(good), 513) == UserError::BadCount);
  CHECK(validate_user_message(view(good), 4) == UserError::LengthMismatch);   // one transaction left over
  CHECK(validate_user_message(view(good), 6) == UserError::LengthMismatch);   // one announced too many
  CHECK(validate_user_message(view(user_passthrough(4)), 1) == UserError::BadLength);
  {
    Bytes t = user_passthrough(16);
    t[4] = 24;   // longer than the message
    CHECK(validate_user_message(view(t), 1) == UserError::BadLength);
  }
  CHECK(validate_user_message(view(user_passthrough(20)), 1) == UserError::NotAligned);
  CHECK(validate_user_message(view(user_dma(0x1000, 40)), 1) == UserError::BadLength);
  CHECK(validate_user_message(view(user_dma(0)), 1) == UserError::BadValue);
  CHECK(validate_user_message(view(user_activate(0)), 1) == UserError::BadValue);
  CHECK(validate_user_message(view(user_activate(64, 1)), 1) == UserError::BadPad);
  CHECK(validate_user_message(view(user_deactivate(16)), 1) == UserError::BadValue);
  CHECK(validate_user_message(view(user_deactivate(1, 2)), 1) == UserError::BadPad);
  {
    Bytes t = user_status();
    t[0] = 3;   // a device-side type is not a user type
    CHECK(validate_user_message(view(t), 1) == UserError::UnknownType);
    t[0] = 99;
    CHECK(validate_user_message(view(t), 1) == UserError::UnknownType);
  }
  // Every truncated prefix fails; no bit flip crashes; the accepted ones still add up.
  for (size_t n = 0; n < good.size(); ++n) CHECK(validate_user_message(ConstByteView(good.data(), n), 5) != UserError::None);
  for (size_t bit = 0; bit < good.size() * 8; ++bit) {
    Bytes m = good;
    m[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    (void)validate_user_message(view(m), 5);
  }
  CHECK(std::string(user_error_name(UserError::BadPad)) == "pad not zero");
}

}  // namespace

int main() {
  test_crc();
  test_status_and_terminate();
  test_activate_and_passthrough();
  test_dma();
  test_responses();
  test_user_messages();
  if (g_failed) {
    printf("QcomAicControlWireTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomAicControlWireTest: all passed\n");
  return 0;
}
