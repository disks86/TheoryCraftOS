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

#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace crypto {

// bcrypt_pbkdf, the key derivation OpenSSH protects private key files with (OpenBSD's bcrypt_pbkdf(3): PBKDF2 with a bcrypt-like hash built
// on Blowfish's expensive key schedule in place of HMAC, the output bytes interleaved). Fills `key` (1 to 1024 bytes) from the password and
// salt with `rounds` (at least 1) iterations. False - `key` untouched - for an empty password or salt, a salt over 1 MiB, a key size out of
// range, or no rounds. The time depends on the rounds and the key size only; Blowfish's S-box lookups are indexed by secret data, as in
// every implementation of it.
[[nodiscard]] bool bcrypt_pbkdf(ConstByteView password, ConstByteView salt, uint32_t rounds, ByteView key);

}  // namespace crypto
