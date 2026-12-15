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

// How a MySQL client proves it knows the password. The server names a "plugin" and sends random bytes (the nonce); every plugin makes something else of them:
//   mysql_native_password   SHA-1 of the password mixed with the nonce (the old default, and still MariaDB's)
//   caching_sha2_password   the same idea with SHA-256 (MySQL 8 and later). A server that has not seen the password since it started wants the password itself:
//                           inside TLS, or else encrypted with the RSA key the server sends
//   sha256_password         always the password itself, in the same two ways
//   mysql_clear_password    the password itself, for servers that check it elsewhere (PAM, LDAP): only ever sent inside TLS
//   client_ed25519          MariaDB's: an Ed25519 signature over the nonce with a key made from the password
// An RSA key that comes over an unencrypted line could come from someone in the middle: it keeps the password from those who listen, not from someone who
// can change the traffic. TlsMode::Require is the answer to that.
#pragma once
#include "Crypto/Random.hpp"
#include "Database/DatabaseTypes.hpp"
#include "Utility/ByteBuffer.hpp"

namespace database::mysql {

enum class AuthMethod : uint8_t { Unknown, Native, CachingSha2, Sha256, ClearText, Ed25519 };
AuthMethod auth_method(StringView plugin);
const char* auth_plugin_name(AuthMethod method);

constexpr uint32_t kNonceSize = 20, kEd25519NonceSize = 32;

// SHA1(password) xor SHA1(nonce + SHA1(SHA1(password)))
void native_password_proof(StringView password, ConstByteView nonce, uint8_t (&out)[20]);
// SHA256(password) xor SHA256(SHA256(SHA256(password)) + nonce)
void caching_sha2_proof(StringView password, ConstByteView nonce, uint8_t (&out)[32]);
// MariaDB's form of Ed25519: as RFC 8032, but the secret that is hashed into the key is the password, however long it is.
void ed25519_password_signature(StringView password, ConstByteView nonce, uint8_t (&out)[64]);
// The public key that belongs to a password (what the server keeps).
void ed25519_password_key(StringView password, uint8_t (&out)[32]);

// The password with its zero byte, xored with the nonce and encrypted (RSA, OAEP with SHA-1) with the public key in `pem`. Protocol: that is no RSA public
// key. InvalidArgument: the password is too long for the key. NotSupported: no random numbers.
[[nodiscard]] DbStatus encrypt_password(StringView password, ConstByteView nonce, StringView pem, crypto::IRandom& random, ByteBuffer* out);

}  // namespace database::mysql
