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

// A DTLS 1.2 server written from RFC 6347 for the tests (tests/DtlsTest.cpp, tests/RdpMultitransportTest.cpp): ECDHE_ECDSA with
// AES-128-GCM or ChaCha20-Poly1305 over X25519, extended master secret, a HelloVerifyRequest cookie, its flight in small fragments.
#pragma once
#include <algorithm>
#include <string>
#include <vector>
#include "Crypto/Aead.hpp"
#include "Crypto/Crypto.hpp"
#include "Network/Tls/TlsKeys.hpp"

namespace dtlstest {

using Bytes = std::vector<uint8_t>;

inline void put16(Bytes& b, uint32_t v) { b.push_back(uint8_t(v >> 8)), b.push_back(uint8_t(v)); }
inline void put24(Bytes& b, uint32_t v) { b.push_back(uint8_t(v >> 16)), put16(b, v); }
inline uint32_t get16(const Bytes& b, size_t at) { return uint32_t(b[at]) << 8 | b[at + 1]; }
inline uint32_t get24(const Bytes& b, size_t at) { return uint32_t(b[at]) << 16 | get16(b, at + 1); }

struct DtlsServer {
  const vpntest::TestPki* pki = nullptr;
  crypto::IRandom* random = nullptr;
  uint16_t suite = 0xC02B;
  bool cookie = true;
  bool bad_finished = false;
  uint32_t fragment = 120;             // the largest handshake fragment it sends
  bool reverse_fragments = true;
  std::vector<Bytes> out;              // datagrams to the client

  // state
  int client_hellos = 0;
  bool done = false, client_finished_ok = false, closed_by_client = false;
  uint16_t next_message_seq = 0, expected_client_seq = 0;
  uint64_t write_seq[2] = {0, 0};
  uint16_t read_epoch = 0;
  Bytes transcript, client_random, server_random, master;
  uint8_t x_private[32] = {}, x_public[32] = {};
  crypto::AesGcm gcm_write, gcm_read;
  crypto::ChaCha20Poly1305 chacha_write, chacha_read;
  uint8_t iv_write[12] = {}, iv_read[12] = {};
  bool keys = false;
  std::vector<Bytes> last_flight;      // the records of the last flight, as (kind, bytes)
  std::vector<int> last_flight_epoch;
  std::vector<uint8_t> last_flight_type;
  std::vector<Bytes> received_app;
  std::vector<std::pair<uint16_t, Bytes>> pending;   // client handshake fragments (whole messages here: the client's are small)

  bool chacha() const { return suite == 0xCCA9; }

  Bytes record(uint8_t type, uint16_t epoch, const Bytes& plain) {
    Bytes r = {type, 0xFE, 0xFD, uint8_t(epoch >> 8), uint8_t(epoch)};
    const uint64_t seq = write_seq[epoch]++;
    for (int i = 5; i >= 0; --i) r.push_back(uint8_t(seq >> (8 * i)));
    if (epoch == 0) {
      put16(r, uint32_t(plain.size()));
      r.insert(r.end(), plain.begin(), plain.end());
      return r;
    }
    uint8_t aad[13];
    for (int i = 0; i < 8; ++i) aad[i] = r[3 + i];
    aad[8] = type, aad[9] = 0xFE, aad[10] = 0xFD, aad[11] = uint8_t(plain.size() >> 8), aad[12] = uint8_t(plain.size());
    uint8_t nonce[12];
    Bytes data = plain;
    uint8_t tag[16];
    if (chacha()) {
      for (int i = 0; i < 12; ++i) nonce[i] = uint8_t(iv_write[i] ^ (i >= 4 ? aad[i - 4] : 0));
      chacha_write.seal(nonce, ConstByteView(aad, 13), ByteView(data.data(), data.size()), tag);
      put16(r, uint32_t(data.size() + 16));
    } else {
      for (int i = 0; i < 4; ++i) nonce[i] = iv_write[i];
      for (int i = 0; i < 8; ++i) nonce[4 + i] = aad[i];
      gcm_write.seal(nonce, ConstByteView(aad, 13), ByteView(data.data(), data.size()), tag);
      put16(r, uint32_t(8 + data.size() + 16));
      r.insert(r.end(), aad, aad + 8);
    }
    r.insert(r.end(), data.begin(), data.end());
    r.insert(r.end(), tag, tag + 16);
    return r;
  }

  // A handshake message: into the transcript (unless HelloVerifyRequest) and the flight, cut into fragments.
  void message(uint8_t type, const Bytes& body, uint16_t epoch, bool in_transcript = true) {
    const uint16_t seq = next_message_seq++;
    Bytes whole = {type};
    put24(whole, uint32_t(body.size()));
    put16(whole, seq);
    put24(whole, 0);
    put24(whole, uint32_t(body.size()));
    whole.insert(whole.end(), body.begin(), body.end());
    if (in_transcript) transcript.insert(transcript.end(), whole.begin(), whole.end());
    std::vector<Bytes> fragments;
    size_t offset = 0;
    do {
      const size_t n = std::min<size_t>(fragment, body.size() - offset);
      Bytes f = {type};
      put24(f, uint32_t(body.size()));
      put16(f, seq);
      put24(f, uint32_t(offset));
      put24(f, uint32_t(n));
      f.insert(f.end(), body.begin() + long(offset), body.begin() + long(offset + n));
      fragments.push_back(f);
      offset += n;
    } while (offset < body.size());
    if (reverse_fragments) std::reverse(fragments.begin(), fragments.end());
    for (Bytes& f : fragments) last_flight.push_back(f), last_flight_epoch.push_back(epoch), last_flight_type.push_back(22);
  }
  void send_flight() {
    for (size_t i = 0; i < last_flight.size(); ++i) out.push_back(record(last_flight_type[i], uint16_t(last_flight_epoch[i]), last_flight[i]));
  }

  Bytes prf(const Bytes& secret, const char* label, const Bytes& seed1, const Bytes& seed2, size_t n) {
    Bytes o(n);
    tls::tls12_prf(crypto::HashKind::Sha256, ConstByteView(secret.data(), secret.size()), label, ConstByteView(seed1.data(), seed1.size()),
                   ConstByteView(seed2.data(), seed2.size()), ByteView(o.data(), o.size()));
    return o;
  }
  Bytes transcript_hash() {
    Bytes h(32);
    crypto::hash(crypto::HashKind::Sha256, ConstByteView(transcript.data(), transcript.size()), h.data());
    return h;
  }

  void on_client_hello(const Bytes& body) {
    ++client_hellos;
    // client_version, random, session_id, cookie, suites, compression, extensions
    size_t at = 2;
    const Bytes hello_random(body.begin() + 2, body.begin() + 34);
    at = 34;
    at += 1 + body[at];
    const size_t cookie_length = body[at];
    const Bytes got_cookie(body.begin() + long(at) + 1, body.begin() + long(at + 1 + cookie_length));
    at += 1 + cookie_length;
    const size_t suites_length = get16(body, at);
    bool has_suite = false;
    for (size_t i = 0; i < suites_length; i += 2) has_suite |= get16(body, at + 2 + i) == suite;
    if (!has_suite) return;
    const Bytes expected_cookie = {0xC0, 0x0C, 0x1E, uint8_t(hello_random[0])};
    if (cookie && got_cookie != expected_cookie) {
      // HelloVerifyRequest (4.2.1): not in the transcript, the flight is just it.
      last_flight.clear(), last_flight_epoch.clear(), last_flight_type.clear();
      Bytes hvr = {0xFE, 0xFF, uint8_t(expected_cookie.size())};
      hvr.insert(hvr.end(), expected_cookie.begin(), expected_cookie.end());
      message(3, hvr, 0, false);
      send_flight();
      return;
    }
    if (!server_random.empty()) {   // (the same ClientHello again: our flight was lost)
      send_flight();
      return;
    }
    client_random = hello_random;
    server_random.resize(32);
    for (int i = 0; i < 32; ++i) server_random[size_t(i)] = uint8_t(0x50 + i);
    last_flight.clear(), last_flight_epoch.clear(), last_flight_type.clear();
    // ServerHello with extended_master_secret and renegotiation_info.
    Bytes sh = {0xFE, 0xFD};
    sh.insert(sh.end(), server_random.begin(), server_random.end());
    sh.push_back(0);
    put16(sh, suite);
    sh.push_back(0);
    Bytes ext;
    put16(ext, 0x0017), put16(ext, 0);
    put16(ext, 0xFF01), put16(ext, 1), ext.push_back(0);
    put16(sh, uint32_t(ext.size()));
    sh.insert(sh.end(), ext.begin(), ext.end());
    message(2, sh, 0);
    Bytes certs;
    Bytes list;
    put24(list, uint32_t(pki->server_der.size()));
    list.insert(list.end(), pki->server_der.begin(), pki->server_der.end());
    put24(certs, uint32_t(list.size()));
    certs.insert(certs.end(), list.begin(), list.end());
    message(11, certs, 0);
    // ServerKeyExchange: X25519, signed with ECDSA P-256 / SHA-256.
    for (int i = 0; i < 32; ++i) x_private[i] = uint8_t(i * 7 + 3);
    crypto::x25519_public_key(x_private, x_public);
    Bytes params = {3};
    put16(params, 0x001D);
    params.push_back(32);
    params.insert(params.end(), x_public, x_public + 32);
    Bytes signed_content = client_random;
    signed_content.insert(signed_content.end(), server_random.begin(), server_random.end());
    signed_content.insert(signed_content.end(), params.begin(), params.end());
    const Bytes signature = pki->server_key.sign(ConstByteView(signed_content.data(), signed_content.size()), *random);
    Bytes ske = params;
    put16(ske, 0x0403);
    put16(ske, uint32_t(signature.size()));
    ske.insert(ske.end(), signature.begin(), signature.end());
    message(12, ske, 0);
    message(14, {}, 0);
    send_flight();
  }

  void on_client_key_exchange(const Bytes& body) {
    uint8_t shared[32];
    if (body.size() != 33 || body[0] != 32 || !crypto::x25519_shared_secret(x_private, body.data() + 1, shared)) return;
    const Bytes premaster(shared, shared + 32);
    master = prf(premaster, "extended master secret", transcript_hash(), {}, 48);
    const size_t key_length = chacha() ? 32 : 16, iv_length = chacha() ? 12 : 4;
    const Bytes block = prf(master, "key expansion", server_random, client_random, 2 * key_length + 2 * iv_length);
    const ConstByteView client_key(block.data(), key_length), server_key(block.data() + key_length, key_length);
    for (size_t i = 0; i < iv_length; ++i) iv_read[i] = block[2 * key_length + i], iv_write[i] = block[2 * key_length + iv_length + i];
    if (chacha()) (void)chacha_read.set_key(client_key), (void)chacha_write.set_key(server_key);
    else (void)gcm_read.set_key(client_key), (void)gcm_write.set_key(server_key);
    keys = true;
  }

  void on_client_finished(const Bytes& whole, const Bytes& body) {
    const Bytes expected = prf(master, "client finished", transcript_hash(), {}, 12);
    client_finished_ok = body == expected;
    if (!client_finished_ok) return;
    transcript.insert(transcript.end(), whole.begin(), whole.end());
    Bytes verify = prf(master, "server finished", transcript_hash(), {}, 12);
    if (bad_finished) verify[0] ^= 1;
    last_flight.clear(), last_flight_epoch.clear(), last_flight_type.clear();
    last_flight.push_back({1}), last_flight_epoch.push_back(0), last_flight_type.push_back(20);
    message(20, verify, 1);
    send_flight();
    done = true;
  }

  bool open(uint8_t type, const uint8_t* header, Bytes& fragment) {
    uint8_t aad[13];
    for (int i = 0; i < 8; ++i) aad[i] = header[3 + i];
    aad[8] = type, aad[9] = 0xFE, aad[10] = 0xFD;
    uint8_t nonce[12];
    size_t explicit_bytes = chacha() ? 0 : 8;
    if (fragment.size() < explicit_bytes + 16) return false;
    const size_t n = fragment.size() - explicit_bytes - 16;
    aad[11] = uint8_t(n >> 8), aad[12] = uint8_t(n);
    if (chacha()) {
      for (int i = 0; i < 12; ++i) nonce[i] = uint8_t(iv_read[i] ^ (i >= 4 ? aad[i - 4] : 0));
    } else {
      for (int i = 0; i < 4; ++i) nonce[i] = iv_read[i];
      for (int i = 0; i < 8; ++i) nonce[4 + i] = fragment[size_t(i)];
    }
    Bytes data(fragment.begin() + long(explicit_bytes), fragment.begin() + long(explicit_bytes + n));
    const bool ok = chacha() ? chacha_read.open(nonce, ConstByteView(aad, 13), ByteView(data.data(), data.size()), fragment.data() + explicit_bytes + n)
                             : gcm_read.open(nonce, ConstByteView(aad, 13), ByteView(data.data(), data.size()), fragment.data() + explicit_bytes + n);
    if (!ok) return false;
    fragment = data;
    return true;
  }

  void handshake(const Bytes& data) {
    for (size_t at = 0; at + 12 <= data.size();) {
      const uint8_t type = data[at];
      const uint32_t length = get24(data, at + 1), seq = get16(data, at + 4), offset = get24(data, at + 6), n = get24(data, at + 9);
      if (at + 12 + n > data.size() || offset != 0 || n != length) return;   // (the client's messages fit one fragment here)
      const Bytes body(data.begin() + long(at) + 12, data.begin() + long(at + 12 + n));
      const Bytes whole(data.begin() + long(at), data.begin() + long(at + 12 + n));
      at += 12 + n;
      if (type == 1) {
        if (seq == 0 && cookie && server_random.empty()) {
          on_client_hello(body);   // (the first ClientHello is not in the transcript)
          continue;
        }
        if (!server_random.empty()) {
          send_flight();
          continue;
        }
        transcript = whole;
        expected_client_seq = uint16_t(seq + 1);
        on_client_hello(body);
        continue;
      }
      if (seq < expected_client_seq) continue;
      expected_client_seq = uint16_t(seq + 1);
      if (type == 16) {
        transcript.insert(transcript.end(), whole.begin(), whole.end());
        on_client_key_exchange(body);
      } else if (type == 20 && read_epoch == 1) {
        on_client_finished(whole, body);
      }
    }
  }

  void from_client(const Bytes& datagram) {
    for (size_t at = 0; at + 13 <= datagram.size();) {
      const uint8_t type = datagram[at];
      const uint16_t epoch = uint16_t(get16(datagram, at + 3));
      const size_t length = get16(datagram, at + 11);
      if (at + 13 + length > datagram.size()) return;
      Bytes fragment(datagram.begin() + long(at) + 13, datagram.begin() + long(at + 13 + length));
      const uint8_t* header = datagram.data() + at;
      at += 13 + length;
      if (epoch == 0 && done && type == 22) {   // (the client's flight again: our last flight was lost)
        send_flight();
        continue;
      }
      if (epoch != read_epoch) continue;
      if (epoch == 1 && !open(type, header, fragment)) continue;
      if (type == 22) handshake(fragment);
      else if (type == 20 && keys) read_epoch = 1;
      else if (type == 23 && done) received_app.push_back(fragment);
      else if (type == 21 && fragment.size() == 2 && fragment[1] == 0) closed_by_client = true;
    }
  }
};

}  // namespace dtlstest
