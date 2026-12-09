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

// The system's SSH authentication agent: it keeps decrypted private keys (SshKey.hpp) in memory and signs with them, so that a key file's
// passphrase is typed once and no program that logs in ever holds the key. It speaks the ssh-agent protocol (draft-miller-ssh-agent, as
// OpenSSH's ssh-agent does) through handle() - one message in, one answer out - and SshAgentStream, which cuts a byte stream into messages;
// the kernel's own logins (SshSession, SftpFileSystem::set_agent) call it directly, Linux programs reach it at $SSH_AUTH_SOCK
// (Agent/SshAgentSocketServer.hpp).
//
// Keys. A key is known by its public key blob; adding one that is there already replaces its comment and constraints (as OpenSSH does).
// A key may be given a lifetime, after which it is gone (looked at whenever the agent is used: there is no timer), and may ask for
// confirmation: then the ISshAgentConfirmer is asked before every signature, and without one such a signature is refused.
//
// Locking (SSH_AGENTC_LOCK): a locked agent lists no keys and refuses everything but the unlock with the passphrase it was locked with (kept
// as a salted bcrypt_pbkdf hash, compared in constant time). Every wrong passphrase makes the agent refuse further unlocks for 100 ms more,
// up to 10 seconds (OpenSSH's agent sleeps for that time; this one must not hold up its callers, so it says no instead: Throttled).
//
// Not there, each answered the way OpenSSH's agent answers what it does not have: smartcard (PKCS #11) and security keys - this system has
// no token layer -, the constraints "restrict-destination-v00@openssh.com" and "associated-certs-v00@openssh.com" (a key that comes with a
// constraint the agent cannot keep is NOT added: the agent never holds a key more freely than asked), and the "session-bind@openssh.com"
// extension. Agent forwarding is no part of the SSH client.
//
// Safe from any thread. One mutex guards the list; signing, and asking the confirmer, happen outside it, so a slow RSA signature or an open
// question holds up nobody else. The confirmer is asked for one signature at a time.
#pragma once
#include "Crypto/Random.hpp"
#include "Kernel/Sync.hpp"
#include "Network/Ssh/SshKey.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace network {

// What a key is held under (SSH_AGENTC_ADD_ID_CONSTRAINED).
struct SshAgentConstraints {
  uint32_t lifetime_seconds = 0;   // 0: until it is removed
  bool confirm = false;            // ask the confirmer before each signature
};

// One key the agent holds, as a list shows it. Made once and never changed (a key added again gets a new one): share it, do not write to it.
struct SshAgentIdentity {
  explicit SshAgentIdentity(allocators::IAllocator& allocator) : public_blob(allocator), comment(allocator), algorithm(allocator), fingerprint_text(allocator) {}
  ByteBuffer public_blob;       // the public key as the protocol sends it: what remove() and sign() name the key by
  String comment;               // as given when it was added; any bytes (it may come from a program: do not trust it to be text)
  String algorithm;             // the key's type: "ssh-ed25519", "ssh-rsa", "ecdsa-sha2-nistp256", ...
  String fingerprint_text;      // "SHA256:" and the base64 of `fingerprint` without padding, as `ssh-add -l` prints it
  uint8_t fingerprint[32] = {}; // SHA-256 of public_blob
  uint64_t expires_ms = 0;      // the agent's clock (SshAgent::now_ms()) at which the key goes; 0: never
  bool confirm = false;
};

// Whoever can ask the user whether a key may sign. Called on the thread that asked for the signature (a login's, or the agent socket's), with
// no lock of the agent held except the one that makes these calls come one at a time; it may block for as long as the user takes.
class ISshAgentConfirmer {
 public:
  // `fingerprint` is the key's "SHA256:..." text, `comment` what it was added with. False: the signature is refused.
  virtual bool confirm(StringView fingerprint, StringView comment) = 0;

 protected:
  ISshAgentConfirmer() = default;
  ~ISshAgentConfirmer() = default;
};

enum class SshAgentResult : uint8_t {
  Ok,
  Locked,           // the agent is locked: nothing but unlock() works
  NotFound,         // no key with that public key blob (or it has expired, or was removed while the user was asked)
  Refused,          // a key that asks for confirmation, and the confirmer said no or there is none
  Unsupported,      // the key cannot make a signature of the kind asked for
  Full,             // kMaxIdentities keys are held
  Invalid,          // a null key, or an empty passphrase
  WrongPassphrase,  // unlock(): not the passphrase the agent was locked with
  Throttled,        // unlock(): too soon after a wrong passphrase (see above); nothing was compared
  NotLocked,        // unlock() of an agent that is not locked
  Failed,           // no memory, or the random source failed
};

class SshAgent {
 public:
  // The message numbers of the protocol.
  enum : uint8_t {
    kFailure = 5, kSuccess = 6, kRequestIdentities = 11, kIdentitiesAnswer = 12, kSignRequest = 13, kSignResponse = 14, kAddIdentity = 17,
    kRemoveIdentity = 18, kRemoveAllIdentities = 19, kAddSmartcardKey = 20, kRemoveSmartcardKey = 21, kLock = 22, kUnlock = 23,
    kAddIdConstrained = 25, kAddSmartcardKeyConstrained = 26, kExtension = 27, kExtensionFailure = 28, kExtensionResponse = 29,
  };
  enum : uint8_t { kConstrainLifetime = 1, kConstrainConfirm = 2, kConstrainMaxSign = 3, kConstrainExtension = 255 };
  // SSH_AGENTC_SIGN_REQUEST's flags: which hash an RSA key signs with (neither: "ssh-rsa", SHA-1). Other keys ignore them.
  static constexpr uint32_t kRsaSha256 = 2, kRsaSha512 = 4;
  static constexpr uint32_t kMaxIdentities = 1024;
  static constexpr uint32_t kMaxUnlockFailures = 100;         // the delay stops growing there: 100 * 100 ms
  static constexpr uint64_t kUnlockDelayStepMs = 100;

  // A clock that never goes back, in milliseconds (lifetimes and the unlock delay are measured with it).
  using Clock = uint64_t (*)(void* context);

  // `random` is used for signatures and the lock's salt, one fill() at a time. It, and the clock's context, must outlive the agent.
  SshAgent(allocators::IAllocator& allocator, crypto::IRandom& random, Clock clock, void* clock_context);
  ~SshAgent();
  SshAgent(const SshAgent&) = delete;
  SshAgent& operator=(const SshAgent&) = delete;

  // --- for the kernel's own code and a user interface
  // Holds `key` (the agent shares it: the caller may let go of its pointer) under `comment`. A key that is there already keeps its place and
  // gets the new comment and constraints. Ok, Locked, Full, Invalid (null), Failed (no memory).
  [[nodiscard]] SshAgentResult add(SharedPointer<SshPrivateKey> key, StringView comment, const SshAgentConstraints& constraints = SshAgentConstraints());
  // Ok, Locked, NotFound.
  [[nodiscard]] SshAgentResult remove(ConstByteView public_blob);
  // Ok, Locked.
  [[nodiscard]] SshAgentResult remove_all();
  // The keys held, oldest first, appended to *out. Ok, Locked (nothing appended), Failed (no memory; *out may have some).
  [[nodiscard]] SshAgentResult identities(List<SharedPointer<SshAgentIdentity>>* out);
  // Signs `data` with the key `public_blob` names; the signature as the protocol sends it (the algorithm's name, then its bytes) is
  // appended to *signature. `flags`: kRsaSha256 / kRsaSha512 (see above; with both, SHA-256, as OpenSSH). A key that wants confirmation has
  // the confirmer asked first. Ok, Locked, NotFound, Refused, Unsupported, Failed.
  [[nodiscard]] SshAgentResult sign(ConstByteView public_blob, ConstByteView data, uint32_t flags, ByteBuffer* signature);
  // The flags that make sign() use `signature_algorithm` ("rsa-sha2-512": kRsaSha512, "rsa-sha2-256": kRsaSha256, anything else: 0).
  static uint32_t flags_for(StringView signature_algorithm);
  // Locks the agent with `passphrase`. Ok, Locked (it is locked already), Invalid (an empty passphrase), Failed.
  [[nodiscard]] SshAgentResult lock(StringView passphrase);
  // Ok, NotLocked, WrongPassphrase, Throttled.
  [[nodiscard]] SshAgentResult unlock(StringView passphrase);
  bool locked() const;
  // The keys held now (also while locked; expired ones are not counted).
  uint32_t count();
  // Changes whenever the list or the lock does (a key added, replaced, removed or expired - expiry is noticed when the agent is next
  // used, count() included -, locked, unlocked): a user interface polls it and lists again when it moved.
  uint64_t version() const { return __atomic_load_n(&version_, __ATOMIC_RELAXED); }
  // The agent's clock, to compare an identity's expires_ms with.
  uint64_t now_ms() const { return clock_(clock_context_); }
  // Who is asked about keys that want confirmation (null: nobody - their signatures are refused). Waits for a question that is being asked,
  // so the old confirmer is not called after this returns; do not call it from inside confirm().
  void set_confirmer(ISshAgentConfirmer* confirmer);

  // --- the protocol
  // One message of the protocol (`request`: its type byte and what follows, without the four bytes of length) and the answer to it, written
  // to *reply (cleared first) in the same form. Anything unknown, cut short or malformed is answered with SSH_AGENT_FAILURE. False only when
  // there is no memory for the answer (*reply is then empty): the caller closes the connection.
  [[nodiscard]] bool handle(ConstByteView request, ByteBuffer* reply);

  // "SHA256:" and the unpadded base64 of the hash, appended to *out.
  [[nodiscard]] static bool fingerprint_text(const uint8_t sha256[32], String* out);

 private:
  struct Entry {
    SharedPointer<SshPrivateKey> key;
    SharedPointer<SshAgentIdentity> identity;
  };
  // The caller's random source, one fill() at a time (signatures are made outside the agent's mutex, by several threads).
  class LockedRandom final : public crypto::IRandom {
   public:
    explicit LockedRandom(crypto::IRandom& inner) : inner_(inner) {}
    bool fill(ByteView out) override {
      kernel::ScopedMutex lock(mutex_);
      return inner_.fill(out);
    }

   private:
    crypto::IRandom& inner_;
    kernel::Mutex mutex_;
  };

  void bump() { __atomic_store_n(&version_, version_ + 1, __ATOMIC_RELAXED); }   // (mutex_ held: one writer)
  void reap_locked();
  // The index of the key in entries_, or entries_.count().
  uint64_t find_locked(ConstByteView public_blob) const;
  [[nodiscard]] bool hash_passphrase(StringView passphrase, uint8_t out[32]) const;
  void handle_add(ConstByteView body, bool constrained, ByteBuffer* reply);
  void handle_sign(ConstByteView body, ByteBuffer* reply);
  void handle_extension(ConstByteView body, ByteBuffer* reply);

  allocators::IAllocator& allocator_;
  mutable LockedRandom random_;
  Clock clock_;
  void* clock_context_;
  // Guards entries_, the lock's state and confirmer_. Never held while signing or asking.
  mutable kernel::Mutex mutex_;
  List<Entry> entries_;
  bool locked_ = false;
  uint8_t lock_salt_[16] = {};
  uint8_t lock_hash_[32] = {};
  uint32_t unlock_failures_ = 0;
  uint64_t unlock_not_before_ms_ = 0;
  uint64_t version_ = 0;
  // Held while the confirmer is asked, and to change it.
  kernel::Mutex confirm_mutex_;
  ISshAgentConfirmer* confirmer_ = nullptr;
};

// The protocol over a byte stream (a socket, a pipe): every message is four bytes of length, big endian, and then the message. One of these
// per connection; whatever carries the bytes feeds what arrives and sends what comes out. Not for several threads at once (the agent
// behind it is).
class SshAgentStream {
 public:
  static constexpr uint32_t kMaxMessage = 256 * 1024;   // OpenSSH's AGENT_MAX_LEN: a longer message ends the connection

  SshAgentStream(SshAgent& agent, allocators::IAllocator& allocator);
  ~SshAgentStream();   // (what is left of the input - it may hold a private key that was being added - is overwritten)
  SshAgentStream(const SshAgentStream&) = delete;
  SshAgentStream& operator=(const SshAgentStream&) = delete;

  // Takes the next bytes of the stream, in pieces of any size. Every message that is complete is handled, and its answer (length and all)
  // appended to *out, in order. False: the connection is to be closed - a message of no bytes or of more than kMaxMessage (as OpenSSH's
  // agent closes it), or no memory; what was appended to *out before that may still be sent.
  [[nodiscard]] bool feed(ConstByteView bytes, ByteBuffer* out);
  // Bytes of a message that is not complete yet.
  uint64_t pending() const { return inbox_.size(); }

 private:
  SshAgent& agent_;
  ByteBuffer inbox_;
  ByteBuffer reply_;
  bool broken_ = false;
};

}  // namespace network
