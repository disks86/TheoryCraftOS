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

// ML-KEM (FIPS 203, the final standard of August 2024; not CRYSTALS-Kyber round 3, whose hashing differs): the module-lattice key
// encapsulation mechanism with the parameter sets ML-KEM-512, ML-KEM-768 and ML-KEM-1024, as IKEv2's additional key exchanges use it
// (RFC 9370, draft-ietf-ipsecme-ikev2-mlkem) and TLS's hybrid groups. Keys and ciphertexts are the byte strings of FIPS 203.
//
// Constant time: nothing branches on or indexes by secret data (the rejection sampling of the matrix only sees public bytes), the
// re-encryption check of decapsulation compares in constant time and picks K or the implicit-rejection key without a branch.
// Secret intermediates are wiped before returning. The work is done on the stack: decapsulation's frame is about 5.7 KiB (four
// polynomials of 512 bytes for y-hat, three working polynomials and a 1568-byte buffer for the re-encrypted ciphertext) and the deepest
// path through the sampling and Keccak is about 7 KiB (GCC -O1, x86-64); key generation and encapsulation need about 5 KiB. The matrix
// A-hat is never held: each entry is sampled when it is used.
#pragma once
#include <stdint.h>
#include "Crypto/Random.hpp"
#include "Utility/ArrayView.hpp"

namespace crypto {

enum class MlKemParameterSet : uint8_t { MlKem512, MlKem768, MlKem1024 };

// The module rank k (FIPS 203 table 2): 2, 3 or 4.
constexpr uint32_t mlkem_rank(MlKemParameterSet set) {
  return set == MlKemParameterSet::MlKem512 ? 2 : set == MlKemParameterSet::MlKem768 ? 3 : 4;
}
// The sizes of FIPS 203 table 3: the encapsulation key 384k + 32 bytes (800, 1184, 1568), the decapsulation key 768k + 96 (1632, 2400,
// 3168) and the ciphertext 32 (du k + dv) (768, 1088, 1568).
constexpr uint32_t mlkem_encapsulation_key_size(MlKemParameterSet set) { return 384 * mlkem_rank(set) + 32; }
constexpr uint32_t mlkem_decapsulation_key_size(MlKemParameterSet set) { return 768 * mlkem_rank(set) + 96; }
constexpr uint32_t mlkem_ciphertext_size(MlKemParameterSet set) {
  return set == MlKemParameterSet::MlKem1024 ? 32 * (11 * 4 + 5) : 32 * (10 * mlkem_rank(set) + 4);
}
constexpr uint32_t kMlKemSharedSecretSize = 32;
// The random inputs: d and z of key generation, m of encapsulation.
constexpr uint32_t kMlKemSeedSize = 32;
constexpr uint32_t kMlKemMaxEncapsulationKeySize = 1568, kMlKemMaxDecapsulationKeySize = 3168, kMlKemMaxCiphertextSize = 1568;

static_assert(mlkem_encapsulation_key_size(MlKemParameterSet::MlKem512) == 800 && mlkem_encapsulation_key_size(MlKemParameterSet::MlKem768) == 1184 &&
              mlkem_encapsulation_key_size(MlKemParameterSet::MlKem1024) == 1568);
static_assert(mlkem_decapsulation_key_size(MlKemParameterSet::MlKem512) == 1632 && mlkem_decapsulation_key_size(MlKemParameterSet::MlKem768) == 2400 &&
              mlkem_decapsulation_key_size(MlKemParameterSet::MlKem1024) == 3168);
static_assert(mlkem_ciphertext_size(MlKemParameterSet::MlKem512) == 768 && mlkem_ciphertext_size(MlKemParameterSet::MlKem768) == 1088 &&
              mlkem_ciphertext_size(MlKemParameterSet::MlKem1024) == 1568);

// Every function below takes its outputs as views of exactly the size of the parameter set and is false, writing nothing that could be
// mistaken for a result (an output secret is zeroed), when a size is wrong, a check fails or the random source fails.

// ML-KEM.KeyGen (FIPS 203 algorithm 19): d and z from `random`, then the key pair as mlkem_keygen_internal() makes it.
[[nodiscard]] bool mlkem_keygen(MlKemParameterSet set, IRandom& random, ByteView encapsulation_key, ByteView decapsulation_key);
// ML-KEM.KeyGen_internal (FIPS 203 algorithm 16): the key pair for the 32-byte seeds `d` and `z`, deterministically.
[[nodiscard]] bool mlkem_keygen_internal(MlKemParameterSet set, ConstByteView d, ConstByteView z, ByteView encapsulation_key,
                                         ByteView decapsulation_key);

// ML-KEM.Encaps (FIPS 203 algorithm 20): m from `random`, then as mlkem_encaps_internal(). The encapsulation key is checked first (7.2).
[[nodiscard]] bool mlkem_encaps(MlKemParameterSet set, IRandom& random, ConstByteView encapsulation_key, ByteView shared_secret,
                                ByteView ciphertext);
// ML-KEM.Encaps_internal (FIPS 203 algorithm 17) for the 32-byte `m`: the shared secret K and the ciphertext. The encapsulation key is
// checked first (FIPS 203 7.2: its length, and that every coefficient of t-hat is below q).
[[nodiscard]] bool mlkem_encaps_internal(MlKemParameterSet set, ConstByteView encapsulation_key, ConstByteView m, ByteView shared_secret,
                                         ByteView ciphertext);

// ML-KEM.Decaps (FIPS 203 algorithms 18 and 21): the shared secret of `ciphertext`. The ciphertext and the decapsulation key are checked
// first (FIPS 203 7.3: their lengths, and that the copy of H(ek) in the key is the hash of the key's ek). A ciphertext that was not made
// for this key gives the implicit-rejection secret J(z || c), not a failure: only the checks of 7.3 make this false.
[[nodiscard]] bool mlkem_decaps(MlKemParameterSet set, ConstByteView decapsulation_key, ConstByteView ciphertext, ByteView shared_secret);

// The input checks alone. FIPS 203 7.2: the length and the modulus check of an encapsulation key. 7.3: the length and the hash check of a
// decapsulation key.
[[nodiscard]] bool mlkem_check_encapsulation_key(MlKemParameterSet set, ConstByteView encapsulation_key);
[[nodiscard]] bool mlkem_check_decapsulation_key(MlKemParameterSet set, ConstByteView decapsulation_key);

}  // namespace crypto
