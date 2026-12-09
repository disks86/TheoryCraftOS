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

#include "Network/Vpn/MsChapV2.hpp"
#include "Crypto/Crypto.hpp"

namespace network::vpn::mschapv2 {

namespace {

// Overwrites memory that held a password or a key, in a way the compiler may not drop.
void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}

// The password as UTF-16LE (surrogate pairs past the BMP), at most 256 UTF-16 units. Returns the byte count, 0 if not valid UTF-8 or too long
// (an empty password has 0 bytes too: *ok says which).
uint32_t utf16le(StringView text, uint8_t (&out)[512], bool* ok) {
  uint32_t n = 0;
  *ok = false;
  for (uint64_t i = 0; i < text.size();) {
    const uint8_t c = static_cast<uint8_t>(text[i]);
    uint32_t code = 0, extra = 0;
    if (c < 0x80) code = c;
    else if ((c & 0xE0) == 0xC0) code = c & 0x1F, extra = 1;
    else if ((c & 0xF0) == 0xE0) code = c & 0x0F, extra = 2;
    else if ((c & 0xF8) == 0xF0) code = c & 0x07, extra = 3;
    else return 0;
    if (text.size() - i <= extra) return 0;
    for (uint32_t k = 1; k <= extra; ++k) {
      const uint8_t d = static_cast<uint8_t>(text[i + k]);
      if ((d & 0xC0) != 0x80) return 0;
      code = (code << 6) | (d & 0x3F);
    }
    static constexpr uint32_t kMin[4] = {0, 0x80, 0x800, 0x10000};
    if (code < kMin[extra] || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) return 0;   // overlong, out of range, a surrogate
    i += extra + 1;
    if (code >= 0x10000) {
      if (n + 4 > sizeof out) return 0;
      const uint32_t v = code - 0x10000;
      const uint16_t high = static_cast<uint16_t>(0xD800 | (v >> 10)), low = static_cast<uint16_t>(0xDC00 | (v & 0x3FF));
      out[n++] = static_cast<uint8_t>(high);
      out[n++] = static_cast<uint8_t>(high >> 8);
      out[n++] = static_cast<uint8_t>(low);
      out[n++] = static_cast<uint8_t>(low >> 8);
    } else {
      if (n + 2 > sizeof out) return 0;
      out[n++] = static_cast<uint8_t>(code);
      out[n++] = static_cast<uint8_t>(code >> 8);
    }
  }
  *ok = true;
  return n;
}

// A 56-bit key (7 bytes) spread over 8 bytes, a parity bit's room in each (DES ignores it).
void des_key_from_7(const uint8_t* in, uint8_t (&key)[8]) {
  key[0] = in[0];
  key[1] = static_cast<uint8_t>((in[0] << 7) | (in[1] >> 1));
  key[2] = static_cast<uint8_t>((in[1] << 6) | (in[2] >> 2));
  key[3] = static_cast<uint8_t>((in[2] << 5) | (in[3] >> 3));
  key[4] = static_cast<uint8_t>((in[3] << 4) | (in[4] >> 4));
  key[5] = static_cast<uint8_t>((in[4] << 3) | (in[5] >> 5));
  key[6] = static_cast<uint8_t>((in[5] << 2) | (in[6] >> 6));
  key[7] = static_cast<uint8_t>(in[6] << 1);
}

// The constants of RFC 2759 8.7 and RFC 3079 3.4.
constexpr uint8_t kMagic1[39] = {0x4D, 0x61, 0x67, 0x69, 0x63, 0x20, 0x73, 0x65, 0x72, 0x76, 0x65, 0x72, 0x20, 0x74, 0x6F, 0x20, 0x63, 0x6C, 0x69, 0x65,
                                 0x6E, 0x74, 0x20, 0x73, 0x69, 0x67, 0x6E, 0x69, 0x6E, 0x67, 0x20, 0x63, 0x6F, 0x6E, 0x73, 0x74, 0x61, 0x6E, 0x74};
constexpr uint8_t kMagic2[41] = {0x50, 0x61, 0x64, 0x20, 0x74, 0x6F, 0x20, 0x6D, 0x61, 0x6B, 0x65, 0x20, 0x69, 0x74, 0x20, 0x64, 0x6F, 0x20, 0x6D, 0x6F, 0x72,
                                 0x65, 0x20, 0x74, 0x68, 0x61, 0x6E, 0x20, 0x6F, 0x6E, 0x65, 0x20, 0x69, 0x74, 0x65, 0x72, 0x61, 0x74, 0x69, 0x6F, 0x6E};
// "This is the MPPE Master Key"
constexpr uint8_t kMasterMagic[27] = {0x54, 0x68, 0x69, 0x73, 0x20, 0x69, 0x73, 0x20, 0x74, 0x68, 0x65, 0x20, 0x4d, 0x50,
                                      0x50, 0x45, 0x20, 0x4d, 0x61, 0x73, 0x74, 0x65, 0x72, 0x20, 0x4b, 0x65, 0x79};
// "On the client side, this is the send key; on the server side, it is the receive key."
constexpr char kSendMagic[] = "On the client side, this is the send key; on the server side, it is the receive key.";
// "On the client side, this is the receive key; on the server side, it is the send key."
constexpr char kReceiveMagic[] = "On the client side, this is the receive key; on the server side, it is the send key.";
constexpr uint8_t kShsPad1[40] = {};
constexpr uint8_t kShsPad2[40] = {0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2,
                                  0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2};

int hex_value(char c) {
  if (static_cast<uint32_t>(c - '0') < 10) return c - '0';
  if (static_cast<uint32_t>(c - 'A') < 6) return c - 'A' + 10;
  if (static_cast<uint32_t>(c - 'a') < 6) return c - 'a' + 10;
  return -1;
}

}  // namespace

StringView strip_domain(StringView user_name) {
  const uint64_t slash = user_name.rfind('\\');
  return slash == StringView::npos ? user_name : user_name.substr(slash + 1);
}

bool nt_password_hash(StringView password, uint8_t (&hash)[16]) {
  uint8_t unicode[512];
  bool ok = false;
  const uint32_t n = utf16le(password, unicode, &ok);
  if (!ok) return false;
  crypto::md4(ConstByteView(unicode, n), hash);
  wipe(ByteView(unicode, sizeof unicode));
  return true;
}

void hash_nt_password_hash(const uint8_t (&hash)[16], uint8_t (&hash_hash)[16]) { crypto::md4(ConstByteView(hash, 16), hash_hash); }

void challenge_hash(const uint8_t (&peer_challenge)[16], const uint8_t (&authenticator_challenge)[16], StringView user_name, uint8_t (&challenge)[8]) {
  crypto::Hasher sha1(crypto::HashKind::Sha1);
  sha1.update(ConstByteView(peer_challenge, 16));
  sha1.update(ConstByteView(authenticator_challenge, 16));
  sha1.update(strip_domain(user_name).bytes());
  uint8_t digest[20];
  sha1.finish(digest);
  for (uint32_t i = 0; i < 8; ++i) challenge[i] = digest[i];
}

void challenge_response(const uint8_t (&challenge)[8], const uint8_t (&password_hash)[16], uint8_t (&response)[24]) {
  uint8_t z[21] = {};
  for (uint32_t i = 0; i < 16; ++i) z[i] = password_hash[i];
  for (uint32_t third = 0; third < 3; ++third) {
    uint8_t key[8];
    des_key_from_7(z + 7 * third, key);
    crypto::Des des;
    des.set_key(key);
    des.encrypt_block(challenge, response + 8 * third);
    wipe(ByteView(key, sizeof key));
  }
  wipe(ByteView(z, sizeof z));
}

bool generate_nt_response(const uint8_t (&authenticator_challenge)[16], const uint8_t (&peer_challenge)[16], StringView user_name, StringView password,
                          uint8_t (&response)[24]) {
  uint8_t challenge[8], hash[16];
  challenge_hash(peer_challenge, authenticator_challenge, user_name, challenge);
  if (!nt_password_hash(password, hash)) return false;
  challenge_response(challenge, hash, response);
  wipe(ByteView(hash, sizeof hash));
  return true;
}

bool generate_authenticator_response(StringView password, const uint8_t (&nt_response)[24], const uint8_t (&peer_challenge)[16],
                                     const uint8_t (&authenticator_challenge)[16], StringView user_name, char (&out)[kAuthenticatorResponseChars]) {
  uint8_t hash[16], hash_hash[16], challenge[8], digest[20];
  if (!nt_password_hash(password, hash)) return false;
  hash_nt_password_hash(hash, hash_hash);
  crypto::Hasher sha1(crypto::HashKind::Sha1);
  sha1.update(ConstByteView(hash_hash, 16));
  sha1.update(ConstByteView(nt_response, 24));
  sha1.update(ConstByteView(kMagic1));
  sha1.finish(digest);
  challenge_hash(peer_challenge, authenticator_challenge, user_name, challenge);
  sha1.update(ConstByteView(digest, 20));
  sha1.update(ConstByteView(challenge, 8));
  sha1.update(ConstByteView(kMagic2));
  sha1.finish(digest);
  static constexpr char kHex[] = "0123456789ABCDEF";
  out[0] = 'S';
  out[1] = '=';
  for (uint32_t i = 0; i < 20; ++i) {
    out[2 + 2 * i] = kHex[digest[i] >> 4];
    out[3 + 2 * i] = kHex[digest[i] & 15];
  }
  wipe(ByteView(hash, sizeof hash));
  wipe(ByteView(hash_hash, sizeof hash_hash));
  return true;
}

bool check_authenticator_response(StringView password, const uint8_t (&nt_response)[24], const uint8_t (&peer_challenge)[16],
                                  const uint8_t (&authenticator_challenge)[16], StringView user_name, StringView received) {
  char expected[kAuthenticatorResponseChars];
  if (received.size() < kAuthenticatorResponseChars || !generate_authenticator_response(password, nt_response, peer_challenge, authenticator_challenge, user_name, expected))
    return false;
  // Compare the bytes the text stands for, in constant time (the case of the hex digits does not matter).
  uint8_t a[20], b[20];
  bool well_formed = received[0] == 'S' && received[1] == '=';
  for (uint32_t i = 0; i < 20; ++i) {
    const int high = hex_value(received[2 + 2 * i]), low = hex_value(received[3 + 2 * i]);
    well_formed &= (high >= 0) & (low >= 0);
    a[i] = static_cast<uint8_t>(((high < 0 ? 0 : high) << 4) | (low < 0 ? 0 : low));
    b[i] = static_cast<uint8_t>((hex_value(expected[2 + 2 * i]) << 4) | hex_value(expected[3 + 2 * i]));
  }
  return crypto::equal_constant_time(a, b, 20) & well_formed;
}

void master_key(const uint8_t (&password_hash_hash)[16], const uint8_t (&nt_response)[24], uint8_t (&master)[16]) {
  crypto::Hasher sha1(crypto::HashKind::Sha1);
  sha1.update(ConstByteView(password_hash_hash, 16));
  sha1.update(ConstByteView(nt_response, 24));
  sha1.update(ConstByteView(kMasterMagic));
  uint8_t digest[20];
  sha1.finish(digest);
  for (uint32_t i = 0; i < 16; ++i) master[i] = digest[i];
  wipe(ByteView(digest, sizeof digest));
}

bool asymmetric_start_key(const uint8_t (&master)[16], ByteView key, bool send, bool server) {
  if (key.size() != 8 && key.size() != 16) return false;
  // The client's send key is the server's receive key: magic 2 for one of them, magic 3 for the other.
  const bool client_send_magic = send != server;
  const StringView magic = client_send_magic ? StringView(kSendMagic) : StringView(kReceiveMagic);
  crypto::Hasher sha1(crypto::HashKind::Sha1);
  sha1.update(ConstByteView(master, 16));
  sha1.update(ConstByteView(kShsPad1));
  sha1.update(magic.bytes());
  sha1.update(ConstByteView(kShsPad2));
  uint8_t digest[20];
  sha1.finish(digest);
  key.copy_from(ConstByteView(digest, key.size()));
  wipe(ByteView(digest, sizeof digest));
  return true;
}

bool eap_msk(StringView password, const uint8_t (&nt_response)[24], uint8_t (&msk)[64]) {
  uint8_t hash[16], hash_hash[16], master[16];
  if (!nt_password_hash(password, hash)) return false;
  hash_nt_password_hash(hash, hash_hash);
  master_key(hash_hash, nt_response, master);
  ByteView all(msk, 64);
  all.fill(0);
  // MSK = the server's MS-MPPE-Recv-Key then its MS-MPPE-Send-Key, which is the peer's send key then its receive key.
  const bool good = asymmetric_start_key(master, all.subview(0, 16), true, false) &&    // the client's send key
                    asymmetric_start_key(master, all.subview(16, 16), false, false);    // and its receive key
  wipe(ByteView(hash, sizeof hash));
  wipe(ByteView(hash_hash, sizeof hash_hash));
  wipe(ByteView(master, sizeof master));
  return good;
}

}  // namespace network::vpn::mschapv2
