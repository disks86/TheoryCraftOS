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

// The DTLS 1.2 client (Tls/DtlsClient.hpp) against a DTLS 1.2 server written here from RFC 6347 (ECDHE_ECDSA with AES-128-GCM or
// ChaCha20-Poly1305 over X25519, extended master secret, a TestPki certificate):
//   * the handshake with a HelloVerifyRequest cookie, the server's flight cut into small fragments sent out of order;
//   * lost flights both ways: the client's timer, and the server's retransmitted flight answered with the client's last flight;
//   * application data both ways; a replayed record taken once; a record with a flipped bit dropped silently; close_notify;
//   * failures: an untrusted certificate, a wrong Finished, a server that never answers (the retransmission limit);
//   * every server datagram of the handshake cut short and with bits flipped: never out of bounds.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>
#include "Network/Tls/DtlsClient.hpp"
#include "TlsDeterministic.hpp"
using namespace network;   // (VpnTlsServer.hpp names network types unqualified)
#include "VpnTlsServer.hpp"
#include "DtlsTestServer.hpp"

using Bytes = std::vector<uint8_t>;
using vpntest::TestPki;
using dtlstest::DtlsServer;

namespace {

struct HeapAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return size ? malloc(size) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    return size ? aligned_alloc(alignment < 16 ? 16 : alignment, (size + alignment - 1) / alignment * alignment) : nullptr;
  }
  void deallocate(void* p) override { free(p); }
};

int g_failed = 0;
#define CHECK(...)                                            \
  do {                                                        \
    if (!(__VA_ARGS__)) {                                     \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); \
      ++g_failed;                                             \
    }                                                         \
  } while (0)

struct Pipe final : IDtlsTransport {
  std::vector<Bytes> sent;
  bool dtls_send(ConstByteView d) override {
    sent.emplace_back(d.data(), d.data() + d.size());
    return true;
  }
};

struct Fixture {
  HeapAllocator a;
  SeededEntropy entropy{7};
  crypto::DrbgRandom rng{entropy};
  TestPki pki;
  crypto::TrustStore trust{a};
  TlsConfig config;
  Pipe pipe;
  DtlsServer server;
  std::unique_ptr<DtlsClient> client;
  uint64_t now = 1000;

  explicit Fixture(uint32_t max_datagram = 1200, bool trusted = true) {
    rng.initialize();
    pki.make("rdp.example.test", rng);
    if (trusted) trust.add_pem(pki.ca_pem.c_str(), pki.ca_pem.size());
    config.random = &rng;
    config.server_name = "rdp.example.test";
    config.trust = &trust;
    server.pki = &pki;
    server.random = &rng;
    client = std::make_unique<DtlsClient>(a, config, pipe, max_datagram);
  }
  // Moves datagrams both ways; `drop_up`/`drop_down` drop the next that many datagrams of each direction.
  int drop_up = 0, drop_down = 0;
  void step(uint64_t ms = 10) {
    std::vector<Bytes> up;
    up.swap(pipe.sent);
    for (Bytes& d : up) {
      if (drop_up > 0) {
        --drop_up;
        continue;
      }
      server.from_client(d);
    }
    std::vector<Bytes> down;
    down.swap(server.out);
    for (Bytes& d : down) {
      if (drop_down > 0) {
        --drop_down;
        continue;
      }
      (void)client->receive(ConstByteView(d.data(), d.size()), now);
    }
    now += ms;
    (void)client->poll(now);
  }
  bool handshake(int steps = 400, uint64_t ms = 50) {
    for (int i = 0; i < steps && !client->handshake_complete() && !client->failed(); ++i) step(ms);
    return client->handshake_complete();
  }
};

void test_handshake_and_data(uint16_t suite) {
  Fixture f;
  f.server.suite = suite;
  CHECK(f.client->start(f.now));
  CHECK(f.pipe.sent.size() == 1);
  CHECK(f.handshake());
  CHECK(f.server.client_hellos == 2 && f.server.client_finished_ok && f.client->extended_master_secret());
  CHECK(f.client->server_certificate().size() == f.pki.server_der.size());
  CHECK(f.client->retransmissions() == 0);
  // Data both ways.
  const Bytes hello = {'h', 'e', 'l', 'l', 'o'};
  CHECK(f.client->send(ConstByteView(hello.data(), hello.size())));
  f.step();
  CHECK(f.server.received_app.size() == 1 && f.server.received_app[0] == hello);
  const Bytes reply(900, 0x5A);
  f.server.out.push_back(f.server.record(23, 1, reply));
  const Bytes replayed = f.server.out.back();
  f.server.out.push_back(replayed);   // (the same record again: taken once)
  Bytes flipped = f.server.record(23, 1, reply);
  flipped[flipped.size() - 3] ^= 0x10;   // (fails to authenticate: dropped)
  f.server.out.push_back(flipped);
  f.step();
  ByteBuffer got(f.a);
  CHECK(f.client->take(&got) && got.size() == reply.size() && got.view()[0] == 0x5A);
  ByteBuffer more(f.a);
  CHECK(!f.client->take(&more));
  CHECK(f.client->handshake_complete());
  // Too large for one record: refused.
  const Bytes big(f.client->max_application_data() + 1, 1);
  CHECK(!f.client->send(ConstByteView(big.data(), big.size())));
  f.client->close();
  f.step();
  CHECK(f.server.closed_by_client && f.client->closed());
}

void test_losses() {
  // The server's first flight (after the cookie) lost entirely: the client's timer sends the ClientHello again.
  {
    Fixture f;
    CHECK(f.client->start(f.now));
    f.step();          // ClientHello -> HelloVerifyRequest -> ClientHello with the cookie
    f.drop_down = 100;
    f.step();          // the server's flight: all lost
    f.drop_down = 0;
    CHECK(f.handshake(400, 200));
    CHECK(f.client->retransmissions() >= 1);
  }
  // The client's last flight lost: the server's flight comes again (as its timer would send it), the client answers with its flight.
  {
    Fixture f;
    CHECK(f.client->start(f.now));
    f.step();
    f.step();
    CHECK(!f.pipe.sent.empty());
    f.pipe.sent.clear();   // (ClientKeyExchange, ChangeCipherSpec, Finished: lost)
    f.server.send_flight();
    f.step(1000);
    CHECK(f.handshake());
    CHECK(f.server.client_finished_ok);
  }
  // The server's final flight lost: the client's timer sends its last flight again, the server answers with its last flight.
  {
    Fixture f;
    CHECK(f.client->start(f.now));
    f.step();
    f.step();
    for (const Bytes& d : f.pipe.sent) f.server.from_client(d);
    f.pipe.sent.clear();
    CHECK(f.server.done);
    f.server.out.clear();
    CHECK(!f.client->handshake_complete());
    CHECK(f.handshake(400, 300));
  }
}

void test_fragments() {
  // Tiny fragments, in reverse order, in a small MTU: the client reassembles; its own records fit 256 bytes.
  Fixture f(256);
  f.server.fragment = 37;
  CHECK(f.client->start(f.now));
  CHECK(f.handshake());
  for (const Bytes& d : f.pipe.sent) CHECK(d.size() <= 256);
  Fixture g;
  g.server.fragment = 64;
  g.server.reverse_fragments = false;
  g.server.cookie = false;
  g.server.suite = 0xCCA9;
  CHECK(g.client->start(g.now));
  CHECK(g.handshake());
}

void test_failures() {
  {
    Fixture f(1200, false);   // the CA not trusted
    CHECK(f.client->start(f.now));
    CHECK(!f.handshake());
    CHECK(f.client->failed() && f.client->error() == TlsError::Certificate);
  }
  {
    Fixture f;
    f.server.bad_finished = true;
    CHECK(f.client->start(f.now));
    CHECK(!f.handshake());
    CHECK(f.client->failed());
  }
  {
    Fixture f;   // nobody answers
    CHECK(f.client->start(f.now));
    int sent = 0;
    for (int i = 0; i < 1000 && !f.client->failed(); ++i) {
      sent += int(f.pipe.sent.size());
      f.pipe.sent.clear();
      f.now += 1000;
      (void)f.client->poll(f.now);
    }
    CHECK(f.client->failed() && f.client->error() == TlsError::Timeout && sent == int(DtlsClient::kMaxRetransmits) + 1);
  }
}

void test_damage() {
  // Each server datagram of a handshake cut short or with bits flipped, delivered before the good one.
  Fixture reference;
  CHECK(reference.client->start(reference.now));
  std::vector<Bytes> datagrams;
  for (int i = 0; i < 10 && !reference.client->handshake_complete(); ++i) {
    std::vector<Bytes> up;
    up.swap(reference.pipe.sent);
    for (Bytes& d : up) reference.server.from_client(d);
    for (Bytes& d : reference.server.out) datagrams.push_back(d);
    std::vector<Bytes> down;
    down.swap(reference.server.out);
    for (Bytes& d : down) (void)reference.client->receive(ConstByteView(d.data(), d.size()), reference.now);
  }
  CHECK(reference.client->handshake_complete());
  uint32_t seed = 99;
  for (const Bytes& d : datagrams) {
    for (int variant = 0; variant < 24; ++variant) {
      HeapAllocator a;
      SeededEntropy entropy{3};
      crypto::DrbgRandom rng{entropy};
      rng.initialize();
      TlsConfig config = reference.config;
      config.random = &rng;
      Pipe pipe;
      DtlsClient client(a, config, pipe, 1200);
      (void)client.start(1000);
      Bytes bad = d;
      if (variant < 12) {
        bad.resize(size_t(variant) * bad.size() / 12);
      } else {
        seed = seed * 1103515245 + 12345;
        bad[(seed >> 8) % bad.size()] ^= uint8_t(1 << (seed % 8));
      }
      (void)client.receive(ConstByteView(bad.data(), bad.size()), 1000);
      for (const Bytes& rest : datagrams) (void)client.receive(ConstByteView(rest.data(), rest.size()), 1001);
      (void)client.poll(5000);
    }
  }
}

}  // namespace

int main() {
  printf("handshake and data (AES-128-GCM)\n");
  test_handshake_and_data(0xC02B);
  printf("handshake and data (ChaCha20-Poly1305)\n");
  test_handshake_and_data(0xCCA9);
  printf("losses\n");
  test_losses();
  printf("fragments\n");
  test_fragments();
  printf("failures\n");
  test_failures();
  printf("damage\n");
  test_damage();
  if (g_failed) {
    printf("DtlsTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("DtlsTest: all passed\n");
  return 0;
}
