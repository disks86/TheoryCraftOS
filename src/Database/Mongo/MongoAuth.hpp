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
// How a MongoDB client proves it knows the password: SCRAM (RFC 5802) with SHA-256 (RFC 7677) or, for users from before MongoDB 4.0, with SHA-1.
#pragma once
#include "Crypto/Crypto.hpp"
#include "Database/DatabaseTypes.hpp"

namespace database::mongo {

enum class Mechanism : uint8_t { ScramSha256, ScramSha1 };
const char* mechanism_name(Mechanism mechanism);   // "SCRAM-SHA-256"

// Prepares a password the way SCRAM-SHA-256 wants it (SASLprep, RFC 4013): characters that only look different become the same ones, so that it does not matter on
// what keyboard it was typed. False for bytes that are not UTF-8, for characters a password cannot have, and when memory ran out.
[[nodiscard]] bool prepare_password(StringView password, String* out);

// The client's side of a SCRAM conversation. start() gives the first message; the server's reply goes to handle_server_first(), which gives the final message; the
// server's last message goes to verify_server_final(), which is how the client knows that the server knew the password too.
class ScramConversation {
 public:
  static constexpr uint32_t kMinIterations = 4096, kMaxIterations = 1000000;

  explicit ScramConversation(allocators::IAllocator& allocator) : first_bare_(allocator), nonce_(allocator), password_(allocator), expected_(allocator) {}
  ~ScramConversation() { password_.wipe(); }
  ScramConversation(const ScramConversation&) = delete;
  ScramConversation& operator=(const ScramConversation&) = delete;

  // `nonce` is the client's random text (printable characters without commas).
  [[nodiscard]] bool start(Mechanism mechanism, StringView user, StringView password, StringView nonce, String* client_first);
  // Reads "r=...,s=...,i=..." and writes "c=biws,r=...,p=...". False if the message is not valid, does not go on from the client's nonce, or wants too few or too many rounds.
  [[nodiscard]] bool handle_server_first(StringView server_first, String* client_final);
  // Checks "v=..." against the signature only someone who knows the password can make.
  [[nodiscard]] bool verify_server_final(StringView server_final) const;

 private:
  crypto::HashKind hash_ = crypto::HashKind::Sha256;
  String first_bare_, nonce_, password_;
  String expected_;   // the signature the server must send back, in Base64
};

}  // namespace database::mongo
