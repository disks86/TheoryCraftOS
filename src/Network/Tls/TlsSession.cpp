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

#include "Network/Tls/TlsSession.hpp"
#include "Network/Tls/TlsKeys.hpp"
#include "Network/Tls/TlsWire.hpp"

namespace network {

using namespace crypto;
using namespace tlswire;

namespace {

void lower_name(char* out, StringView name) {
  uint64_t n = 0;
  for (; n < name.size() && n + 1 < 256; ++n) out[n] = name[n] >= 'A' && name[n] <= 'Z' ? static_cast<char>(name[n] + 32) : name[n];
  out[n] = 0;
}

bool same_name(const TlsTicket& t, const char* lower) {
  for (uint32_t i = 0; i < sizeof t.server_name; ++i) {
    if (t.server_name[i] != lower[i]) return false;
    if (!lower[i]) return true;
  }
  return false;
}

bool same_server(const TlsTicket& t, const char* lower, bool quic, uint16_t version) { return t.quic == quic && t.version == version && same_name(t, lower); }

bool expired(const TlsTicket& t, uint64_t now_ms) { return now_ms < t.received_ms || (now_ms - t.received_ms) / 1000 >= t.lifetime_s; }

}  // namespace

void TlsTicket::copy_from(const TlsTicket& from) {
  if (&from == this) return;
  for (uint32_t i = 0; i < sizeof server_name; ++i) server_name[i] = from.server_name[i];
  server_name[sizeof server_name - 1] = 0;
  quic = from.quic;
  version = from.version;
  suite_id = from.suite_id;
  certificate_verified = from.certificate_verified;
  extended_master_secret = from.extended_master_secret;
  encrypt_then_mac = from.encrypt_then_mac;
  session_id_length = from.session_id_length < sizeof session_id ? from.session_id_length : static_cast<uint8_t>(sizeof session_id);
  for (uint32_t i = 0; i < session_id_length; ++i) session_id[i] = from.session_id[i];
  lifetime_s = from.lifetime_s;
  age_add = from.age_add;
  received_ms = from.received_ms;
  ticket_length = from.ticket_length < kMaxTicketBytes ? from.ticket_length : static_cast<uint16_t>(kMaxTicketBytes);
  for (uint32_t i = 0; i < ticket_length; ++i) ticket[i] = from.ticket[i];
  wipe();
  psk_length = from.psk_length < sizeof psk ? from.psk_length : static_cast<uint8_t>(sizeof psk);
  for (uint32_t i = 0; i < psk_length; ++i) psk[i] = from.psk[i];
}

bool TlsSessionCache::store(const TlsTicket& ticket) {
  // A ticket must fit the fixed arrays in TlsTicket (ticket/psk are not growable). Refuse a malformed one.
  if (ticket.ticket_length > kMaxTicketBytes || ticket.psk_length > sizeof(ticket.psk) || ticket.session_id_length > sizeof(ticket.session_id)) [[unlikely]] return false;
  if (ticket.version != kTlsTicketVersion13 && ticket.version != kTlsTicketVersion12) [[unlikely]] return false;
  UniquePointer<TlsTicket> copy = UniquePointer<TlsTicket>::make(allocator_);
  if (!copy) [[unlikely]] return false;
  copy->copy_from(ticket);
  kernel::ScopedMutex lock(mutex_);
  // too many for this server: the oldest go (a TLS 1.2 server keeps one session: the new one replaces it)
  const uint32_t limit = ticket.version == kTlsTicketVersion12 ? 1 : kPerServer;
  uint32_t same = 0;
  for (uint64_t i = 0; i < tickets_.count(); ++i)
    if (same_server(*tickets_[i], copy->server_name, ticket.quic, ticket.version)) ++same;
  while (same >= limit) {
    for (uint64_t i = 0; i < tickets_.count(); ++i)
      if (same_server(*tickets_[i], copy->server_name, ticket.quic, ticket.version)) {
        tickets_.remove_at(i);
        break;
      }
    --same;
  }
  if (tickets_.count() >= kMaxTickets) tickets_.remove_at(0);
  return tickets_.push_back(static_cast<UniquePointer<TlsTicket>&&>(copy));
}

bool TlsSessionCache::take(StringView server_name, bool quic, uint64_t now_ms, TlsTicket* out) {
  char lower[256];
  lower_name(lower, server_name);
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t i = tickets_.count(); i > 0; --i) {   // newest first
    const TlsTicket& t = *tickets_[i - 1];
    if (!same_server(t, lower, quic, kTlsTicketVersion13)) continue;
    const bool gone = expired(t, now_ms);
    if (!gone) out->copy_from(t);
    tickets_.remove_at(i - 1);   // (an expired one is of no use to anyone, a good one is used up)
    if (!gone) return true;
  }
  return false;
}

bool TlsSessionCache::take_tls12(StringView server_name, uint64_t now_ms, TlsTicket* out) {
  char lower[256];
  lower_name(lower, server_name);
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t i = tickets_.count(); i > 0; --i) {
    const TlsTicket& t = *tickets_[i - 1];
    if (!same_server(t, lower, false, kTlsTicketVersion12)) continue;
    if (expired(t, now_ms)) {
      tickets_.remove_at(i - 1);
      continue;
    }
    out->copy_from(t);
    if (t.ticket_length) tickets_.remove_at(i - 1);   // a ticket is used once; a session ID is kept
    return true;
  }
  return false;
}

void TlsSessionCache::forget_tls12(StringView server_name) {
  char lower[256];
  lower_name(lower, server_name);
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t i = tickets_.count(); i > 0; --i)
    if (same_server(*tickets_[i - 1], lower, false, kTlsTicketVersion12)) tickets_.remove_at(i - 1);
}

void TlsSessionCache::forget(StringView server_name) {
  char lower[256];
  lower_name(lower, server_name);
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t i = tickets_.count(); i > 0; --i)
    if (same_name(*tickets_[i - 1], lower)) tickets_.remove_at(i - 1);
}

namespace tls {

bool make_ticket(HashKind hash, uint16_t suite_id, ConstByteView resumption_master, ConstByteView body, StringView server_name, bool quic, uint64_t now_ms, TlsTicket* out) {
  Reader r(body);
  const uint32_t lifetime = (static_cast<uint32_t>(r.u16()) << 16) | r.u16();
  const uint32_t age_add = (static_cast<uint32_t>(r.u16()) << 16) | r.u16();
  const uint8_t nonce_length = r.u8();
  const ConstByteView nonce = r.take(nonce_length);
  const uint16_t ticket_length = r.u16();
  const ConstByteView ticket = r.take(ticket_length);
  const uint16_t extensions_length = r.u16();
  r.take(extensions_length);
  if (!r.done() || ticket_length == 0 || lifetime == 0 || ticket_length > kMaxTicketBytes || server_name.empty()) return false;
  out->quic = quic;
  out->version = kTlsTicketVersion13;
  lower_name(out->server_name, server_name);
  out->suite_id = suite_id;
  out->lifetime_s = lifetime > 604800 ? 604800 : lifetime;
  out->age_add = age_add;
  out->received_ms = now_ms;
  out->ticket_length = ticket_length;
  for (uint32_t i = 0; i < ticket_length; ++i) out->ticket[i] = ticket[i];
  const uint32_t hl = hash_size(hash);
  out->psk_length = static_cast<uint8_t>(hl);
  return hkdf_expand_label(hash, resumption_master, "resumption", nonce, ByteView(out->psk, hl));
}

uint32_t write_psk_modes(uint8_t* out, uint32_t capacity) {
  Writer w(out, capacity);
  w.u16(kExtPskModes);
  w.u16(2);
  w.u8(1);   // one mode:
  w.u8(1);   // psk_dhe_ke
  return w.ok ? w.n : 0;
}

uint32_t write_pre_shared_key(const TlsTicket& ticket, HashKind ticket_hash, uint64_t now_ms, uint8_t* out, uint32_t capacity) {
  const uint32_t hl = hash_size(ticket_hash);
  Writer w(out, capacity);
  w.u16(kExtPreSharedKey);
  const uint32_t length_mark = w.mark16();
  const uint32_t identities_mark = w.mark16();
  w.u16(ticket.ticket_length);
  w.bytes(ticket.ticket, ticket.ticket_length);
  const uint32_t age_ms = static_cast<uint32_t>(now_ms - ticket.received_ms);   // (modulo 2^32, as the RFC wants)
  const uint32_t obfuscated = age_ms + ticket.age_add;
  w.u16(obfuscated >> 16);
  w.u16(obfuscated & 0xffff);
  w.end16(identities_mark);
  const uint32_t binders_mark = w.mark16();
  w.u8(hl);
  for (uint32_t i = 0; i < hl; ++i) w.u8(0);
  w.end16(binders_mark);
  w.end16(length_mark);
  return w.ok ? w.n : 0;
}

void early_secret(HashKind hash, ConstByteView psk, uint8_t* out) {
  hkdf_extract(hash, ConstByteView(), psk, out);   // (no salt is a salt of zeros)
}

bool psk_binder(HashKind hash, ConstByteView psk, ConstByteView truncated, uint8_t* out) {
  const uint32_t hl = hash_size(hash);
  uint8_t early[kMaxHashSize], empty[kMaxHashSize], binder_key[kMaxHashSize], finished_key[kMaxHashSize], digest[kMaxHashSize];
  early_secret(hash, psk, early);
  crypto::hash(hash, ConstByteView(), empty);
  if (!derive_secret(hash, ConstByteView(early, hl), "res binder", ConstByteView(empty, hl), binder_key)) return false;
  if (!hkdf_expand_label(hash, ConstByteView(binder_key, hl), "finished", ConstByteView(), ByteView(finished_key, hl))) return false;
  crypto::hash(hash, truncated, digest);
  crypto::hmac(hash, ConstByteView(finished_key, hl), ConstByteView(digest, hl), out);
  return true;
}

bool resumption_master_secret(HashKind hash, ConstByteView master_secret, ConstByteView transcript_hash, uint8_t* out) {
  return derive_secret(hash, master_secret, "res master", transcript_hash, out);
}

}  // namespace tls
}  // namespace network
