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

#include "Network/Ssh/SshAgent.hpp"
#include "Crypto/BcryptPbkdf.hpp"
#include "Crypto/Crypto.hpp"
#include "Network/Ssh/SshWire.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace network {

using filesystem::Status;

namespace {

// The name of the signature `key` makes for a request with `flags` (draft-miller-ssh-agent 4.5.1: the flags choose an RSA key's hash and
// mean nothing to other keys; with both set OpenSSH's agent takes SHA-256, and so does this one).
StringView signature_name(const SshPrivateKey& key, uint32_t flags) {
  if (key.kind() != SshPrivateKey::Kind::Rsa) return key.plain_algorithm();   // (a certificate's signature is its key's plain one)
  return (flags & SshAgent::kRsaSha256) ? StringView("rsa-sha2-256") : (flags & SshAgent::kRsaSha512) ? StringView("rsa-sha2-512") : StringView("ssh-rsa");
}

// What a list shows of `key`. Null without memory.
SharedPointer<SshAgentIdentity> describe(allocators::IAllocator& allocator, const SshPrivateKey& key, StringView comment, const SshAgentConstraints& constraints,
                                         uint64_t now_ms) {
  SharedPointer<SshAgentIdentity> identity = SharedPointer<SshAgentIdentity>::make(allocator, allocator);
  // (the fingerprint is the plain key's, with a certificate too: what `ssh-add -l` shows)
  if (!identity || !key.public_blob(&identity->public_blob) || !key.fingerprint(identity->fingerprint)) [[unlikely]] return SharedPointer<SshAgentIdentity>();
  // The key's type is the first string of its public key blob (for a certificate, the certificate's type).
  SshReader blob(identity->public_blob.view());
  const StringView type = blob.text(256);
  const StringView algorithm = blob.ok() ? type : key.algorithm();
  if (!identity->algorithm.assign(algorithm) || !identity->comment.assign(comment) ||
      !SshAgent::fingerprint_text(identity->fingerprint, &identity->fingerprint_text)) [[unlikely]]
    return SharedPointer<SshAgentIdentity>();
  identity->expires_ms = constraints.lifetime_seconds ? now_ms + uint64_t{constraints.lifetime_seconds} * 1000 : 0;
  identity->confirm = constraints.confirm;
  return identity;
}

bool same_bytes(ConstByteView a, ConstByteView b) {
  if (a.size() != b.size()) return false;
  // (public keys: nothing secret in the comparison, but the constant-time one is as cheap)
  return a.empty() || crypto::equal_constant_time(a.data(), b.data(), static_cast<uint32_t>(a.size()));
}

void wipe(ByteView bytes) {
  bytes.fill(0);
  // (the compiler must not drop the stores as dead: the memory is about to be freed or reused)
  __asm__ __volatile__("" : : "r"(bytes.data()) : "memory");
}

[[nodiscard]] bool answer_byte(ByteBuffer* reply, uint8_t code) {
  reply->clear();
  return reply->put8(code);
}

}  // namespace

bool SshAgent::fingerprint_text(const uint8_t sha256[32], String* out) {
  static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  char text[7 + 43];
  ArrayView<char> view(text, sizeof text);
  view.first(7).copy_from(ArrayView<const char>("SHA256:", 7));
  const ConstByteView hash(sha256, 32);
  uint32_t at = 7;
  for (uint32_t i = 0; i < 32; i += 3) {   // 32 bytes: ten groups of three and one of two, 43 characters, no padding
    const uint32_t b0 = hash[i], b1 = i + 1 < 32 ? hash[i + 1] : 0, b2 = i + 2 < 32 ? hash[i + 2] : 0;
    const uint32_t group = (b0 << 16) | (b1 << 8) | b2;
    view[at++] = kAlphabet[group >> 18];
    view[at++] = kAlphabet[(group >> 12) & 63];
    if (i + 1 < 32) view[at++] = kAlphabet[(group >> 6) & 63];
    if (i + 2 < 32) view[at++] = kAlphabet[group & 63];
  }
  return out->append(StringView(text, at));
}

SshAgent::SshAgent(allocators::IAllocator& allocator, crypto::IRandom& random, Clock clock, void* clock_context)
    : allocator_(allocator), random_(random), clock_(clock), clock_context_(clock_context), entries_(allocator) {}

SshAgent::~SshAgent() {
  wipe(ByteView(lock_hash_, sizeof lock_hash_));
  wipe(ByteView(lock_salt_, sizeof lock_salt_));
}

void SshAgent::reap_locked() {
  const uint64_t now = now_ms();
  for (uint64_t i = 0; i < entries_.count();) {
    const uint64_t expires = entries_[i].identity->expires_ms;
    if (expires != 0 && now >= expires) {
      entries_.remove_at(i);
      bump();
    } else {
      ++i;
    }
  }
}

uint64_t SshAgent::find_locked(ConstByteView public_blob) const {
  uint64_t i = 0;
  for (const Entry& e : entries_.view()) {
    if (same_bytes(e.identity->public_blob.view(), public_blob)) break;
    ++i;
  }
  return i;
}

SshAgentResult SshAgent::add(SharedPointer<SshPrivateKey> key, StringView comment, const SshAgentConstraints& constraints) {
  if (!key) [[unlikely]] return SshAgentResult::Invalid;
  Entry entry;
  entry.identity = describe(allocator_, *key, comment, constraints, now_ms());
  if (!entry.identity) [[unlikely]] return SshAgentResult::Failed;
  entry.key = util::move(key);
  Entry replaced;   // (let go of after the lock: a key's destructor overwrites it, which is nobody else's wait)
  {
    kernel::ScopedMutex lock(mutex_);
    if (locked_) return SshAgentResult::Locked;
    reap_locked();
    const uint64_t at = find_locked(entry.identity->public_blob.view());
    if (at < entries_.count()) {
      replaced = util::move(entries_[at]);
      entries_[at] = util::move(entry);
    } else {
      if (entries_.count() >= kMaxIdentities) return SshAgentResult::Full;
      if (!entries_.push_back(util::move(entry))) [[unlikely]] return SshAgentResult::Failed;
    }
    bump();
  }
  return SshAgentResult::Ok;
}

SshAgentResult SshAgent::remove(ConstByteView public_blob) {
  Entry removed;
  {
    kernel::ScopedMutex lock(mutex_);
    if (locked_) return SshAgentResult::Locked;
    reap_locked();
    const uint64_t at = find_locked(public_blob);
    if (at == entries_.count()) return SshAgentResult::NotFound;
    removed = util::move(entries_[at]);
    entries_.remove_at(at);
    bump();
  }
  return SshAgentResult::Ok;
}

SshAgentResult SshAgent::remove_all() {
  List<Entry> removed(allocator_);
  {
    kernel::ScopedMutex lock(mutex_);
    if (locked_) return SshAgentResult::Locked;
    if (entries_.count() != 0) {
      // The keys are let go of after the lock where the list for that can be had; under it otherwise.
      if (removed.reserve(entries_.count())) {
        for (Entry& e : entries_.view()) (void)removed.push_back(util::move(e));
      }
      entries_.clear();
      bump();
    }
  }
  return SshAgentResult::Ok;
}

SshAgentResult SshAgent::identities(List<SharedPointer<SshAgentIdentity>>* out) {
  kernel::ScopedMutex lock(mutex_);
  if (locked_) return SshAgentResult::Locked;
  reap_locked();
  for (const Entry& e : entries_.view()) {
    if (!out->push_back(e.identity)) [[unlikely]] return SshAgentResult::Failed;
  }
  return SshAgentResult::Ok;
}

uint32_t SshAgent::flags_for(StringView signature_algorithm) {
  if (signature_algorithm.equals("rsa-sha2-512") || signature_algorithm.equals("rsa-sha2-512-cert-v01@openssh.com")) return kRsaSha512;
  if (signature_algorithm.equals("rsa-sha2-256") || signature_algorithm.equals("rsa-sha2-256-cert-v01@openssh.com")) return kRsaSha256;
  return 0;
}

SshAgentResult SshAgent::sign(ConstByteView public_blob, ConstByteView data, uint32_t flags, ByteBuffer* signature) {
  Entry entry;
  {
    kernel::ScopedMutex lock(mutex_);
    if (locked_) return SshAgentResult::Locked;
    reap_locked();
    const uint64_t at = find_locked(public_blob);
    if (at == entries_.count()) return SshAgentResult::NotFound;
    entry = entries_[at];
  }
  const StringView algorithm = signature_name(*entry.key, flags);
  if (!entry.key->can_sign(algorithm)) return SshAgentResult::Unsupported;
  if (entry.identity->confirm) {
    {
      kernel::ScopedMutex asking(confirm_mutex_);
      ISshAgentConfirmer* confirmer;
      {
        kernel::ScopedMutex lock(mutex_);
        confirmer = confirmer_;
      }
      // Nobody to ask: a key that must not sign unseen does not sign.
      if (!confirmer || !confirmer->confirm(entry.identity->fingerprint_text.view(), entry.identity->comment.view())) return SshAgentResult::Refused;
    }
    // The user may have taken a while: the key signs only if it is still the one held (not removed, replaced or expired, the agent not locked).
    kernel::ScopedMutex lock(mutex_);
    if (locked_) return SshAgentResult::Locked;
    reap_locked();
    const uint64_t at = find_locked(public_blob);
    if (at == entries_.count() || entries_[at].identity.get() != entry.identity.get()) return SshAgentResult::NotFound;
  }
  if (!entry.key->sign(algorithm, data, random_, signature)) [[unlikely]] return SshAgentResult::Failed;
  return SshAgentResult::Ok;
}

bool SshAgent::hash_passphrase(StringView passphrase, uint8_t out[32]) const {
  // As OpenSSH's agent keeps its lock: bcrypt_pbkdf over the passphrase and a random salt, one round (the passphrase is typed by a user who
  // is at the machine; the hash only keeps the passphrase itself out of memory).
  return crypto::bcrypt_pbkdf(passphrase.bytes(), ConstByteView(lock_salt_, sizeof lock_salt_), 1, ByteView(out, 32));
}

SshAgentResult SshAgent::lock(StringView passphrase) {
  if (passphrase.empty()) return SshAgentResult::Invalid;
  kernel::ScopedMutex lock(mutex_);
  if (locked_) return SshAgentResult::Locked;
  if (!random_.fill(ByteView(lock_salt_, sizeof lock_salt_)) || !hash_passphrase(passphrase, lock_hash_)) [[unlikely]] {
    wipe(ByteView(lock_hash_, sizeof lock_hash_));
    return SshAgentResult::Failed;
  }
  locked_ = true;
  unlock_failures_ = 0;
  unlock_not_before_ms_ = 0;
  bump();
  return SshAgentResult::Ok;
}

SshAgentResult SshAgent::unlock(StringView passphrase) {
  kernel::ScopedMutex lock(mutex_);
  if (!locked_) return SshAgentResult::NotLocked;
  const uint64_t now = now_ms();
  if (now < unlock_not_before_ms_) return SshAgentResult::Throttled;
  uint8_t given[32] = {};
  // (an empty passphrase cannot be hashed and cannot be what the agent was locked with: it is a wrong one)
  const bool hashed = hash_passphrase(passphrase, given);
  const bool same = crypto::equal_constant_time(given, lock_hash_, sizeof given);
  wipe(ByteView(given, sizeof given));
  if (hashed & same) {
    locked_ = false;
    unlock_failures_ = 0;
    unlock_not_before_ms_ = 0;
    wipe(ByteView(lock_hash_, sizeof lock_hash_));
    wipe(ByteView(lock_salt_, sizeof lock_salt_));
    bump();
    return SshAgentResult::Ok;
  }
  unlock_failures_ += unlock_failures_ < kMaxUnlockFailures;
  unlock_not_before_ms_ = now + kUnlockDelayStepMs * unlock_failures_;
  return SshAgentResult::WrongPassphrase;
}

bool SshAgent::locked() const {
  kernel::ScopedMutex lock(mutex_);
  return locked_;
}

uint32_t SshAgent::count() {
  kernel::ScopedMutex lock(mutex_);
  reap_locked();
  return static_cast<uint32_t>(entries_.count());
}

void SshAgent::set_confirmer(ISshAgentConfirmer* confirmer) {
  kernel::ScopedMutex asking(confirm_mutex_);
  kernel::ScopedMutex lock(mutex_);
  confirmer_ = confirmer;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- the protocol

// SSH_AGENTC_ADD_IDENTITY / SSH_AGENTC_ADD_ID_CONSTRAINED: the key (its type and private fields: SshPrivateKey::parse_agent), a comment and,
// for the second, constraints up to the end of the message. Leaves *reply empty for anything that is not to be answered with success.
void SshAgent::handle_add(ConstByteView body, bool constrained, ByteBuffer* reply) {
  ByteReader in(body);
  SharedPointer<SshPrivateKey> key;
  if (SshPrivateKey::parse_agent(in, allocator_, &key) != Status::Ok || !key || !in.ok()) return;
  const uint32_t comment_size = in.be32();
  const ConstByteView comment = in.take(comment_size);
  if (!in.ok()) return;
  SshAgentConstraints constraints;
  if (constrained) {
    bool have_lifetime = false;
    while (!in.at_end()) {
      const uint8_t type = in.u8();
      switch (type) {
        case kConstrainLifetime: {
          const uint32_t seconds = in.be32();
          if (!in.ok() || have_lifetime) return;   // (cut short, or given twice: OpenSSH refuses both)
          have_lifetime = true;
          constraints.lifetime_seconds = seconds;
          break;
        }
        case kConstrainConfirm:
          if (constraints.confirm) return;
          constraints.confirm = true;
          break;
        // A limit on the number of signatures exists for XMSS keys only, which are not read: refused, as OpenSSH's agent refuses it for
        // every other key.
        case kConstrainMaxSign:
        // An extension constraint - "restrict-destination-v00@openssh.com", "associated-certs-v00@openssh.com", or one nobody knows: the
        // agent cannot keep to it, and to hold the key without it would be to hold it more freely than asked. The key is not added (what
        // OpenSSH's agent answers to an extension it does not know).
        case kConstrainExtension:
        default: return;
      }
    }
  }
  const StringView comment_text(reinterpret_cast<const char*>(comment.data()), comment.size());   // (bytes as characters: char and uint8_t share their representation)
  if (add(util::move(key), comment_text, constraints) != SshAgentResult::Ok) return;
  (void)reply->put8(kSuccess);
}

// SSH_AGENTC_SIGN_REQUEST: the key's public blob, the data, the flags.
void SshAgent::handle_sign(ConstByteView body, ByteBuffer* reply) {
  SshReader r(body);
  const ConstByteView blob = r.string(SshAgentStream::kMaxMessage);
  const ConstByteView data = r.string(SshAgentStream::kMaxMessage);
  const uint32_t flags = r.u32();
  if (!r.ok()) return;
  ByteBuffer signature(allocator_);
  if (sign(blob, data, flags, &signature) != SshAgentResult::Ok) return;
  SshWriter w(reply);
  w.u8(kSignResponse);
  w.string(signature.view());
  if (!w.ok()) [[unlikely]] reply->clear();
}

// SSH_AGENTC_EXTENSION: a name and whatever belongs to it. "query" lists the extensions there are - itself; everything else, OpenSSH's
// "session-bind@openssh.com" included (it serves the destination constraints, which are not kept here), is not supported.
void SshAgent::handle_extension(ConstByteView body, ByteBuffer* reply) {
  SshReader r(body);
  const StringView name = r.text(1024);
  if (!r.ok()) return;   // (not even a name: a malformed message, SSH_AGENT_FAILURE)
  if (name.equals("query")) {
    SshWriter w(reply);
    w.u8(kExtensionResponse);
    w.string("query");
    w.string("query");
    if (!w.ok()) [[unlikely]] reply->clear();
    return;
  }
  (void)reply->put8(kExtensionFailure);
}

bool SshAgent::handle(ConstByteView request, ByteBuffer* reply) {
  reply->clear();
  if (request.empty()) return answer_byte(reply, kFailure);
  const uint8_t type = request[0];
  const ConstByteView body = request.subview(1);
  // A locked agent (as OpenSSH's): no keys to list, and no to everything but the unlock.
  if (type != kUnlock && locked()) {
    if (type != kRequestIdentities) return answer_byte(reply, kFailure);
    SshWriter w(reply);
    w.u8(kIdentitiesAnswer);
    w.u32(0);
    return w.ok() || answer_byte(reply, kFailure);
  }
  switch (type) {
    case kRequestIdentities: {
      List<SharedPointer<SshAgentIdentity>> list(allocator_);
      const SshAgentResult result = identities(&list);
      if (result == SshAgentResult::Failed) [[unlikely]] break;
      SshWriter w(reply);   // (Locked - it was locked a moment ago by another thread - is the empty list)
      w.u8(kIdentitiesAnswer);
      w.u32(static_cast<uint32_t>(list.count()));
      for (const SharedPointer<SshAgentIdentity>& identity : list.view()) {
        w.string(identity->public_blob.view());
        w.string(identity->comment.view());
      }
      if (!w.ok()) [[unlikely]] reply->clear();
      break;
    }
    case kSignRequest: handle_sign(body, reply); break;
    case kAddIdentity: handle_add(body, false, reply); break;
    case kAddIdConstrained: handle_add(body, true, reply); break;
    case kRemoveIdentity: {
      SshReader r(body);
      const ConstByteView blob = r.string(SshAgentStream::kMaxMessage);
      if (r.ok() && remove(blob) == SshAgentResult::Ok) (void)reply->put8(kSuccess);
      break;
    }
    case kRemoveAllIdentities:
      if (remove_all() == SshAgentResult::Ok) (void)reply->put8(kSuccess);
      break;
    case kLock:
    case kUnlock: {
      SshReader r(body);
      const StringView passphrase = r.text(SshAgentStream::kMaxMessage);
      if (!r.ok()) break;
      const SshAgentResult result = type == kLock ? lock(passphrase) : unlock(passphrase);
      if (result == SshAgentResult::Ok) (void)reply->put8(kSuccess);
      break;
    }
    case kExtension: handle_extension(body, reply); break;
    // Keys on a smartcard (PKCS #11 tokens) or held by its reader: this system has no token layer and no smartcard driver the agent could
    // hand the request to, so there is nothing to add or remove. SSH_AGENT_FAILURE is what an OpenSSH agent built without PKCS #11 says.
    case kAddSmartcardKey:
    case kRemoveSmartcardKey:
    case kAddSmartcardKeyConstrained:
    default: break;   // (and everything else: the SSH 1 messages, numbers nobody has given a meaning)
  }
  if (reply->size() == 0) return answer_byte(reply, kFailure);
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- the stream

SshAgentStream::SshAgentStream(SshAgent& agent, allocators::IAllocator& allocator) : agent_(agent), inbox_(allocator), reply_(allocator) {}

SshAgentStream::~SshAgentStream() { wipe(inbox_.writable_view()); }

bool SshAgentStream::feed(ConstByteView bytes, ByteBuffer* out) {
  if (broken_) return false;
  if (!inbox_.append(bytes)) [[unlikely]] {
    broken_ = true;
    return false;
  }
  uint64_t at = 0;
  while (inbox_.size() - at >= 4) {
    SshReader head(inbox_.view().subview(at, 4));
    const uint32_t length = head.u32();
    if (length == 0 || length > kMaxMessage) {
      broken_ = true;
      break;
    }
    if (inbox_.size() - at - 4 < length) break;   // (the rest has not come yet)
    if (!agent_.handle(inbox_.view().subview(at + 4, length), &reply_)) [[unlikely]] {
      broken_ = true;
      break;
    }
    SshWriter w(out);
    w.string(reply_.view());
    if (!w.ok()) [[unlikely]] {
      broken_ = true;
      break;
    }
    at += 4 + uint64_t{length};
  }
  // What was handled goes - overwritten first: a message may have carried a private key - and what is left moves to the front.
  const uint64_t rest = broken_ ? 0 : inbox_.size() - at;
  const ByteView all = inbox_.writable_view();
  if (rest != 0 && at != 0) all.first(rest).copy_from(ConstByteView(all).subview(at, rest));
  wipe(all.subview(rest));
  inbox_.truncate(rest);
  return !broken_;
}

}  // namespace network
