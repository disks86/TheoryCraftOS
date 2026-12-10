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

// Host-side tests for src/Crypto/Sha3 and src/Crypto/MlKem: SHA3-256, SHA3-512, SHAKE128 and SHAKE256 against FIPS 202's examples and
// Python's hashlib, incremental absorbing and squeezing, and ML-KEM-512/768/1024 against OpenSSL 3.5 (tests/MlKemVectors.inc: key
// generation from a seed, encapsulation with fixed randomness, decapsulation and implicit rejection), round trips, and the input checks
// of FIPS 203 7.2 and 7.3 (every truncation, the modulus check, the hash check).
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "Crypto/MlKem.hpp"
#include "Crypto/Sha3.hpp"

using namespace crypto;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

#include "MlKemVectors.inc"

static std::vector<uint8_t> unhex(const char* s) {
  std::vector<uint8_t> v;
  for (size_t i = 0; s[i] && s[i + 1]; i += 2) {
    auto nib = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    v.push_back(static_cast<uint8_t>(nib(s[i]) * 16 + nib(s[i + 1])));
  }
  return v;
}
static std::string hex(const uint8_t* p, size_t n) {
  std::string s;
  for (size_t i = 0; i < n; ++i) { char b[3]; snprintf(b, sizeof b, "%02x", p[i]); s += b; }
  return s;
}
static std::string hex(const std::vector<uint8_t>& v) { return hex(v.data(), v.size()); }
static ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }
static ByteView mut(std::vector<uint8_t>& v) { return ByteView(v.data(), v.size()); }
static ConstByteView text(const char* s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s), strlen(s)); }
static std::string sha3_256_hex(const std::vector<uint8_t>& v) {
  uint8_t d[32];
  sha3_256(view(v), ByteView(d));
  return hex(d, 32);
}

// A deterministic stand-in for the system's random source (xorshift64*), and one that always fails.
class TestRandom final : public IRandom {
 public:
  explicit TestRandom(uint64_t seed) : state_(seed | 1) {}
  bool fill(ByteView out) override {
    for (uint8_t& b : out) {
      state_ ^= state_ >> 12;
      state_ ^= state_ << 25;
      state_ ^= state_ >> 27;
      b = static_cast<uint8_t>((state_ * 0x2545F4914F6CDD1Dull) >> 56);
    }
    return true;
  }

 private:
  uint64_t state_;
};
class FailingRandom final : public IRandom {
 public:
  bool fill(ByteView) override { return false; }
};

// ---------------------------------------------------------------------------------------------------------------- SHA-3

struct Sha3Vector {
  const char* name;
  std::vector<uint8_t> message;
  const char *sha3_256, *sha3_512, *shake128_32, *shake256_64;
};

static void test_sha3_vectors() {
  std::vector<uint8_t> seq(1000);
  for (size_t i = 0; i < seq.size(); ++i) seq[i] = static_cast<uint8_t>(i);
  // The empty message, "abc" and 1600 bits of 0xA3 are FIPS 202's examples (NIST's "SHA3-256_Msg0", "_1600" and so on); the 1000-byte
  // message (seven SHAKE128 blocks and more) and the SHAKE outputs are from Python's hashlib.
  const Sha3Vector vectors[] = {
      {"empty", {}, "a7ffc6f8bf1ed76651c14756a061d662f580ff4de43b49fa82d80a4b80f8434a",
       "a69f73cca23a9ac5c8b567dc185a756e97c982164fe25859e0d1dcc1475c80a615b2123af1f5f94c11e3e9402c3ac558f500199d95b6d3e301758586281dcd26",
       "7f9c2ba4e88f827d616045507605853ed73b8093f6efbc88eb1a6eacfa66ef26",
       "46b9dd2b0ba88d13233b3feb743eeb243fcd52ea62b81b82b50c27646ed5762fd75dc4ddd8c0f200cb05019d67b592f6fc821c49479ab48640292eacb3b7c4be"},
      {"abc", {'a', 'b', 'c'}, "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532",
       "b751850b1a57168a5693cd924b6b096e08f621827444f70d884f5d0240d2712e10e116e9192af3c91a7ec57647e3934057340b4cf408d5a56592f8274eec53f0",
       "5881092dd818bf5cf8a3ddb793fbcba74097d5c526a6d35f97b83351940f2cc8",
       "483366601360a8771c6863080cc4114d8db44530f8f1e1ee4f94ea37e78b5739d5a15bef186a5386c75744c0527e1faa9f8726e462a12a4feb06bd8801e751e4"},
      {"a3x200", std::vector<uint8_t>(200, 0xA3), "79f38adec5c20307a98ef76e8324afbfd46cfd81b22e3973c65fa1bd9de31787",
       "e76dfad22084a8b1467fcf2ffa58361bec7628edf5f3fdc0e4805dc48caeeca81b7c13c30adf52a3659584739a2df46be589c51ca1a4a8416df6545a1ce8ba00",
       "131ab8d2b594946b9c81333f9bb6e0ce75c3b93104fa3469d3917457385da037",
       "cd8a920ed141aa0407a22d59288652e9d9f1a7ee0c1e7c1ca699424da84a904d2d700caae7396ece96604440577da4f3aa22aeb8857f961c4cd8e06f0ae6610b"},
      {"seq1000", seq, "14e5de35911194ddad95ac1572e2b6ce054ed2146cd0562280fcab04ccfecbd8",
       "0a96e7c099e956287a7d6c2516befb5089714c38f7c01ab158bcd131b50dd10c80a71ee8fe850a301fea39e88f9b3f58822b47925700c44efcd5a3ed333f5947",
       "39414e9af7fae8cafe10e160cbfadd54e883fdab9a5686e1330451a277359edd",
       "7ea3adcc3e3b46adcdc481d1309cf131c8703d484e33dcb78d13363324e2972d02757344f0dbc9f5ae978a684044efde4d5b8d609584f9ffb7fba6401da7b02e"},
  };
  for (const Sha3Vector& v : vectors) {
    uint8_t d256[32], d512[64], s128[32], s256[64];
    sha3_256(view(v.message), ByteView(d256));
    sha3_512(view(v.message), ByteView(d512));
    shake128(view(v.message), ByteView(s128));
    shake256(view(v.message), ByteView(s256));
    CHECK(hex(d256, 32) == v.sha3_256);
    CHECK(hex(d512, 64) == v.sha3_512);
    CHECK(hex(s128, 32) == v.shake128_32);
    CHECK(hex(s256, 64) == v.shake256_64);
    if (hex(d256, 32) != v.sha3_256) printf("  (%s)\n", v.name);
    // The same in pieces of every size from 1 to 200 bytes: the result does not depend on where the input was split.
    for (size_t piece = 1; piece <= 200; piece += piece < 10 ? 1 : 37) {
      Sha3_256 h256;
      Sha3_512 h512;
      Shake128 x128;
      for (size_t at = 0; at < v.message.size(); at += piece) {
        const size_t n = std::min(piece, v.message.size() - at);
        h256.update(ConstByteView(v.message.data() + at, n));
        h512.update(ConstByteView(v.message.data() + at, n));
        CHECK(x128.absorb(ConstByteView(v.message.data() + at, n)));
      }
      h256.finish(ByteView(d256));
      h512.finish(ByteView(d512));
      x128.squeeze(ByteView(s128));
      CHECK(hex(d256, 32) == v.sha3_256);
      CHECK(hex(d512, 64) == v.sha3_512);
      CHECK(hex(s128, 32) == v.shake128_32);
      // finish() resets: the object hashes the next message from the start.
      h256.update(text("abc"));
      h256.finish(ByteView(d256));
      CHECK(hex(d256, 32) == "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532");
    }
  }
}

// Long outputs: 600 bytes of SHAKE128 (four blocks of 168 bytes, the last partial) and 500 of SHAKE256 (four of 136), squeezed at once and
// in uneven pieces, and absorbing refused once squeezing has begun.
static void test_shake_squeeze() {
  std::vector<uint8_t> whole128(600), whole256(500);
  shake128(text("abc"), mut(whole128));
  shake256(text("abc"), mut(whole256));
  CHECK(sha3_256_hex(whole128) == "ca980fc4984758a0aa441b0c614746758eebc7b1b25fe1af0167af7ac21e2582");
  CHECK(hex(whole128.data() + 568, 32) == "da3fca753353cdb7053c02e11ac787fc575314ce37661adaef6b7e4419dcfef9");
  CHECK(sha3_256_hex(whole256) == "995132a6ddd8d8c2435c4bd09bd37e81d9afebd5c2e8af28358dcb8935b12e0f");
  CHECK(hex(whole256.data() + 468, 32) == "b4d4916f886dd0b6f1a702849440b99d6088e20203aebafa8e9dffa94ed35ef1");
  for (size_t piece : {1u, 3u, 7u, 136u, 167u, 168u, 169u, 300u}) {
    Shake128 x128;
    Shake256 x256;
    CHECK(x128.absorb(text("a")) && x128.absorb(text("bc")));
    CHECK(x256.absorb(text("ab")) && x256.absorb(text("")) && x256.absorb(text("c")));
    std::vector<uint8_t> pieces128(600), pieces256(500);
    for (size_t at = 0; at < 600; at += piece) x128.squeeze(ByteView(pieces128.data() + at, std::min(piece, 600 - at)));
    for (size_t at = 0; at < 500; at += piece) x256.squeeze(ByteView(pieces256.data() + at, std::min(piece, 500 - at)));
    CHECK(pieces128 == whole128);
    CHECK(pieces256 == whole256);
    CHECK(!x128.absorb(text("more")));
    x128.reset();
    CHECK(x128.absorb(text("abc")));
    uint8_t again[32];
    x128.squeeze(ByteView(again));
    CHECK(hex(again, 32) == hex(whole128.data(), 32));
  }
  // The permutation alone: Keccak-f[1600] on the zero state (the first lane of the well-known result).
  uint64_t state[25] = {};
  keccak_f1600(state);
  CHECK(state[0] == 0xF1258F7940E1DDE7ull && state[24] == 0xEAF1FF7B5CECA249ull);
}

// ---------------------------------------------------------------------------------------------------------------- ML-KEM

static constexpr MlKemParameterSet kSets[3] = {MlKemParameterSet::MlKem512, MlKemParameterSet::MlKem768, MlKemParameterSet::MlKem1024};
static const char* const kSetNames[3] = {"ML-KEM-512", "ML-KEM-768", "ML-KEM-1024"};

struct KeyPair {
  std::vector<uint8_t> ek, dk;
};
static KeyPair keygen_from(MlKemParameterSet set, const MlKemVector& v) {
  KeyPair keys{std::vector<uint8_t>(mlkem_encapsulation_key_size(set)), std::vector<uint8_t>(mlkem_decapsulation_key_size(set))};
  CHECK(mlkem_keygen_internal(set, view(unhex(v.d)), view(unhex(v.z)), mut(keys.ek), mut(keys.dk)));
  return keys;
}

// Key generation, encapsulation and decapsulation give what OpenSSL gives for the same inputs.
static void test_mlkem_openssl_vectors() {
  for (int s = 0; s < 3; ++s) {
    const MlKemParameterSet set = kSets[s];
    const MlKemVector& v = kMlKemVectors[s];
    const KeyPair keys = keygen_from(set, v);
    CHECK(sha3_256_hex(keys.ek) == v.ek_sha3);
    CHECK(sha3_256_hex(keys.dk) == v.dk_sha3);
    if (sha3_256_hex(keys.dk) != v.dk_sha3) printf("  (%s key generation)\n", kSetNames[s]);
    CHECK(mlkem_check_encapsulation_key(set, view(keys.ek)));
    CHECK(mlkem_check_decapsulation_key(set, view(keys.dk)));
    // OpenSSL's ciphertext decapsulates to OpenSSL's secret.
    const std::vector<uint8_t> ct = unhex(v.ciphertext);
    CHECK(ct.size() == mlkem_ciphertext_size(set));
    uint8_t secret[32];
    CHECK(mlkem_decaps(set, view(keys.dk), view(ct), ByteView(secret)));
    CHECK(hex(secret, 32) == v.shared_secret);
    // Encapsulating with OpenSSL's randomness makes OpenSSL's ciphertext and secret (so OpenSSL decapsulates ours to the same secret).
    std::vector<uint8_t> ours(mlkem_ciphertext_size(set));
    uint8_t our_secret[32];
    CHECK(mlkem_encaps_internal(set, view(keys.ek), view(unhex(v.m)), ByteView(our_secret), mut(ours)));
    CHECK(hex(ours) == hex(ct));
    CHECK(hex(our_secret, 32) == v.shared_secret);
    // Implicit rejection: the tampered ciphertext gives the J(z || c) secret OpenSSL gave, not a failure.
    std::vector<uint8_t> bad = ct;
    bad[17] ^= 0x04;
    CHECK(mlkem_decaps(set, view(keys.dk), view(bad), ByteView(secret)));
    CHECK(hex(secret, 32) == v.rejected_secret);
  }
}

// Every way a ciphertext can be corrupted that we try (one bit flipped every 37 bytes, in u and in v) gives J(z || c'), and an
// untouched one still gives K.
static void test_mlkem_bit_flips() {
  for (int s = 0; s < 3; ++s) {
    const MlKemParameterSet set = kSets[s];
    const MlKemVector& v = kMlKemVectors[s];
    const KeyPair keys = keygen_from(set, v);
    const std::vector<uint8_t> z = unhex(v.z);
    std::vector<uint8_t> ct = unhex(v.ciphertext);
    for (size_t at = 0; at < ct.size(); at += 37) {
      const uint8_t bit = static_cast<uint8_t>(1u << (at % 8));
      ct[at] ^= bit;
      uint8_t secret[32], expected[32];
      Shake256 j;
      CHECK(j.absorb(view(z)) && j.absorb(view(ct)));
      j.squeeze(ByteView(expected));
      CHECK(mlkem_decaps(set, view(keys.dk), view(ct), ByteView(secret)));
      CHECK(hex(secret, 32) == hex(expected, 32));
      CHECK(hex(secret, 32) != v.shared_secret);
      ct[at] ^= bit;
    }
    uint8_t secret[32];
    CHECK(mlkem_decaps(set, view(keys.dk), view(ct), ByteView(secret)) && hex(secret, 32) == v.shared_secret);
  }
}

// Key generation and encapsulation from a random source, for every set: both sides agree, and a key pair made from other randomness does not.
static void test_mlkem_round_trip() {
  TestRandom random(0x1234'5678'9abc'def0ull);
  for (int s = 0; s < 3; ++s) {
    const MlKemParameterSet set = kSets[s];
    for (int round = 0; round < 8; ++round) {
      std::vector<uint8_t> ek(mlkem_encapsulation_key_size(set)), dk(mlkem_decapsulation_key_size(set)), ct(mlkem_ciphertext_size(set));
      CHECK(mlkem_keygen(set, random, mut(ek), mut(dk)));
      uint8_t sent[32], received[32];
      CHECK(mlkem_encaps(set, random, view(ek), ByteView(sent), mut(ct)));
      CHECK(mlkem_decaps(set, view(dk), view(ct), ByteView(received)));
      CHECK(hex(sent, 32) == hex(received, 32));
      std::vector<uint8_t> ek2(ek.size()), dk2(dk.size());
      CHECK(mlkem_keygen(set, random, mut(ek2), mut(dk2)));
      CHECK(ek2 != ek);
      CHECK(mlkem_decaps(set, view(dk2), view(ct), ByteView(received)));
      CHECK(hex(sent, 32) != hex(received, 32));
    }
  }
  // A random source that fails: no key, no secret.
  FailingRandom broken;
  const MlKemParameterSet set = MlKemParameterSet::MlKem768;
  std::vector<uint8_t> ek(mlkem_encapsulation_key_size(set)), dk(mlkem_decapsulation_key_size(set)), ct(mlkem_ciphertext_size(set));
  CHECK(!mlkem_keygen(set, broken, mut(ek), mut(dk)));
  CHECK(mlkem_keygen(set, random, mut(ek), mut(dk)));
  uint8_t secret[32];
  memset(secret, 0x55, sizeof secret);
  CHECK(!mlkem_encaps(set, broken, view(ek), ByteView(secret), mut(ct)));
  CHECK(hex(secret, 32) == std::string(64, '0'));
}

static bool all_zero(const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n; ++i) if (p[i]) return false;
  return true;
}

// The input checks of FIPS 203 7.2 and 7.3, and the sizes of the outputs.
static void test_mlkem_input_checks() {
  for (int s = 0; s < 3; ++s) {
    const MlKemParameterSet set = kSets[s];
    const MlKemVector& v = kMlKemVectors[s];
    const uint32_t k = mlkem_rank(set);
    KeyPair keys = keygen_from(set, v);
    const std::vector<uint8_t> m = unhex(v.m), ct = unhex(v.ciphertext);
    std::vector<uint8_t> out_ct(mlkem_ciphertext_size(set));
    uint8_t secret[32];

    // Every truncation (and one byte too many) of ek, dk and c is refused, and the secret is zeroed.
    for (size_t n = 0; n <= keys.ek.size() + 1; ++n) {
      if (n == keys.ek.size()) continue;
      std::vector<uint8_t> ek(n, 0);
      std::copy(keys.ek.begin(), keys.ek.begin() + std::min(n, keys.ek.size()), ek.begin());
      memset(secret, 0x55, sizeof secret);
      CHECK(!mlkem_check_encapsulation_key(set, view(ek)));
      CHECK(!mlkem_encaps_internal(set, view(ek), view(m), ByteView(secret), mut(out_ct)));
      CHECK(all_zero(secret, 32));
    }
    for (size_t n = 0; n <= keys.dk.size() + 1; ++n) {
      if (n == keys.dk.size()) continue;
      std::vector<uint8_t> dk(n, 0);
      std::copy(keys.dk.begin(), keys.dk.begin() + std::min(n, keys.dk.size()), dk.begin());
      memset(secret, 0x55, sizeof secret);
      CHECK(!mlkem_check_decapsulation_key(set, view(dk)));
      CHECK(!mlkem_decaps(set, view(dk), view(ct), ByteView(secret)));
      CHECK(all_zero(secret, 32));
    }
    for (size_t n = 0; n <= ct.size() + 1; ++n) {
      if (n == ct.size()) continue;
      std::vector<uint8_t> c(n, 0);
      std::copy(ct.begin(), ct.begin() + std::min(n, ct.size()), c.begin());
      memset(secret, 0x55, sizeof secret);
      CHECK(!mlkem_decaps(set, view(keys.dk), view(c), ByteView(secret)));
      CHECK(all_zero(secret, 32));
    }
    // Outputs of the wrong size, and inputs of the wrong size to the deterministic functions.
    std::vector<uint8_t> short_ct(out_ct.size() - 1), short_ek(keys.ek.size() - 1), long_dk(keys.dk.size() + 1);
    CHECK(!mlkem_encaps_internal(set, view(keys.ek), view(m), ByteView(secret), mut(short_ct)));
    CHECK(!mlkem_encaps_internal(set, view(keys.ek), view(m), ByteView(secret).first(31), mut(out_ct)));
    CHECK(!mlkem_encaps_internal(set, view(keys.ek), view(m).first(31), ByteView(secret), mut(out_ct)));
    CHECK(!mlkem_decaps(set, view(keys.dk), view(ct), ByteView(secret).first(16)));
    CHECK(!mlkem_keygen_internal(set, view(unhex(v.d)).first(31), view(unhex(v.z)), mut(keys.ek), mut(keys.dk)));
    CHECK(!mlkem_keygen_internal(set, view(unhex(v.d)), view(unhex(v.z)), mut(short_ek), mut(keys.dk)));
    CHECK(!mlkem_keygen_internal(set, view(unhex(v.d)), view(unhex(v.z)), mut(keys.ek), mut(long_dk)));
    CHECK(!mlkem_encaps_internal(static_cast<MlKemParameterSet>(7), view(keys.ek), view(m), ByteView(secret), mut(out_ct)));
    CHECK(sha3_256_hex(keys.ek) == v.ek_sha3);  // (the refused calls left the key alone)

    // The modulus check (7.2): a coefficient of q or more anywhere in t-hat is refused; q - 1 is a valid coefficient.
    for (const size_t triple : {size_t{0}, size_t{1}, size_t{128 * k - 1}}) {
      for (const int second : {0, 1}) {
        for (const uint32_t value : {3328u, 3329u, 4095u}) {
          std::vector<uint8_t> ek = keys.ek;
          uint8_t* p = ek.data() + 3 * triple;
          if (!second) {
            p[0] = static_cast<uint8_t>(value);
            p[1] = static_cast<uint8_t>((p[1] & 0xF0) | (value >> 8));
          } else {
            p[1] = static_cast<uint8_t>((p[1] & 0x0F) | ((value & 0x0F) << 4));
            p[2] = static_cast<uint8_t>(value >> 4);
          }
          const bool valid = value < 3329;
          memset(secret, 0x55, sizeof secret);
          CHECK(mlkem_check_encapsulation_key(set, view(ek)) == valid);
          CHECK(mlkem_encaps_internal(set, view(ek), view(m), ByteView(secret), mut(out_ct)) == valid);
          if (!valid) CHECK(all_zero(secret, 32));
        }
      }
    }
    // rho is not checked (any 32 bytes are a seed): changing it still gives a usable key.
    {
      std::vector<uint8_t> ek = keys.ek;
      ek[384 * k] ^= 1;
      CHECK(mlkem_check_encapsulation_key(set, view(ek)));
    }

    // The hash check (7.3): a dk whose H(ek) does not match its ek is refused, whichever of the two was altered.
    for (const size_t at : {size_t{768 * k + 32}, size_t{768 * k + 63}, size_t{384 * k}, size_t{768 * k + 31}}) {
      std::vector<uint8_t> dk = keys.dk;
      dk[at] ^= 0x80;
      memset(secret, 0x55, sizeof secret);
      CHECK(!mlkem_check_decapsulation_key(set, view(dk)));
      CHECK(!mlkem_decaps(set, view(dk), view(ct), ByteView(secret)));
      CHECK(all_zero(secret, 32));
    }
    // A changed z is not caught by any check (it only matters for rejected ciphertexts): a valid ciphertext still gives K.
    {
      std::vector<uint8_t> dk = keys.dk;
      dk[768 * k + 64] ^= 1;
      CHECK(mlkem_decaps(set, view(dk), view(ct), ByteView(secret)) && hex(secret, 32) == v.shared_secret);
    }
  }
}

int main() {
  test_sha3_vectors();
  test_shake_squeeze();
  test_mlkem_openssl_vectors();
  test_mlkem_bit_flips();
  test_mlkem_round_trip();
  test_mlkem_input_checks();
  if (g_failed) {
    printf("MlKemTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MlKemTest: all checks passed\n");
  return 0;
}
