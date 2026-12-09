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

// The SSH agent (src/Network/Ssh/SshAgent.hpp): its own interface, every message of the agent protocol through handle(), constraints and
// lifetimes against a clock the test moves, confirmation, the lock, the RSA signature flags, requests that are cut short at every length or
// have a bit flipped, the framing of a byte stream, and several threads at once. Signatures are checked with the keys' public halves, by the
// fake SSH server's verifier (tests/FakeSshServer.hpp), not by the code that made them. Built with the address sanitizer and again with
// ThreadSanitizer.
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>
#include "FakeSshServer.hpp"
#include "Network/Ssh/SshAgent.hpp"
#include "Network/Ssh/SshKey.hpp"
#include "SshKeyVectors.inc"

using namespace network;
using fakessh::Bytes;
using fakessh::Reader;
using fakessh::Writer;
using filesystem::Status;

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// (Not safe for several threads by itself: the agent has to see to that.)
struct PlainRandom final : crypto::IRandom {
  uint64_t state = 0x9E3779B97F4A7C15ull;
  bool fill(ByteView out) override {
    for (uint8_t& b : out) {
      state ^= state << 13;
      state ^= state >> 7;
      state ^= state << 17;
      b = static_cast<uint8_t>(state >> 24);
    }
    return true;
  }
};

struct FakeClock {
  std::atomic<uint64_t> ms{1000};
  static uint64_t read(void* self) { return static_cast<FakeClock*>(self)->ms.load(); }
};

struct Rig {
  explicit Rig(TestAllocator& a) : agent(a, random, &FakeClock::read, &clock) {}
  PlainRandom random;
  FakeClock clock;
  SshAgent agent;
};

struct TestKey {
  SharedPointer<SshPrivateKey> key;
  Bytes blob;
};

static TestKey vector_key(const char* name, TestAllocator& a) {
  TestKey out;
  for (const SshKeyVector& v : kSshKeyVectors) {
    if (strcmp(v.name, name) != 0) continue;
    if (SshPrivateKey::parse(ConstByteView(reinterpret_cast<const uint8_t*>(v.file), v.file_size), v.passphrase, a, &out.key) != Status::Ok) break;
    out.blob.assign(v.public_blob, v.public_blob + v.public_size);
    return out;
  }
  printf("FAILED: no key vector \"%s\"\n", name);
  ++g_failed;
  return out;
}

static const char* const kKeyNames[] = {"ed25519 openssh", "rsa2048 openssh", "rsa1024 openssh", "rsa3072 e=3 openssh", "p256 openssh", "p384 openssh", "p521 openssh"};

static Bytes bytes_of(ConstByteView v) { return Bytes(v.data(), v.data() + v.size()); }
static StringView sv(const std::string& s) { return StringView(s.data(), s.size()); }
static std::string text_of(StringView v) { return std::string(v.data(), v.size()); }

// The name a signature blob starts with.
static std::string signature_type(const Bytes& signature) {
  Reader r(signature);
  return r.text();
}
static bool signature_good(const Bytes& blob, const Bytes& signature, const Bytes& data, const std::string& expect_type) {
  if (signature_type(signature) != expect_type) return false;
  if (!fakessh::verify_user_signature(expect_type, blob, signature, data)) return false;
  Bytes other = data;
  other.push_back(1);
  return !fakessh::verify_user_signature(expect_type, blob, signature, other);
}

// One message through handle(); the answer.
static Bytes ask(SshAgent& agent, TestAllocator& a, const Bytes& request) {
  ByteBuffer reply(a);
  if (!agent.handle(fakessh::view(request), &reply)) {
    printf("FAILED: handle() gave no answer\n");
    ++g_failed;
    return Bytes();
  }
  return bytes_of(reply.view());
}
static bool is(const Bytes& reply, uint8_t code) { return reply.size() == 1 && reply[0] == code; }
static bool known_answer(const Bytes& reply) {
  if (reply.empty()) return false;
  switch (reply[0]) {
    case SshAgent::kFailure: case SshAgent::kSuccess: case SshAgent::kExtensionFailure: return reply.size() == 1;
    case SshAgent::kIdentitiesAnswer: case SshAgent::kSignResponse: case SshAgent::kExtensionResponse: return reply.size() >= 5;
    default: return false;
  }
}

// SSH_AGENTC_ADD_IDENTITY (or, with constraints, SSH_AGENTC_ADD_ID_CONSTRAINED) for `key`.
static Bytes add_message(const SshPrivateKey& key, TestAllocator& a, const std::string& comment, const Bytes* constraints = nullptr) {
  ByteBuffer encoded(a);
  if (!key.serialize_agent(&encoded)) {
    printf("FAILED: serialize_agent\n");
    ++g_failed;
  }
  Writer w;
  w.u8(constraints ? SshAgent::kAddIdConstrained : SshAgent::kAddIdentity).raw(bytes_of(encoded.view())).str(comment);
  if (constraints) w.raw(*constraints);
  return w.b;
}
static Bytes sign_message(const Bytes& blob, const Bytes& data, uint32_t flags) { return Writer().u8(SshAgent::kSignRequest).str(blob).str(data).u32(flags).b; }

struct Listed {
  Bytes blob;
  std::string comment;
};
// SSH_AGENTC_REQUEST_IDENTITIES; false if the answer is not a well formed list.
static bool list_identities(SshAgent& agent, TestAllocator& a, std::vector<Listed>* out) {
  const Bytes reply = ask(agent, a, Bytes{SshAgent::kRequestIdentities});
  Reader r(reply);
  if (r.u8() != SshAgent::kIdentitiesAnswer) return false;
  const uint32_t n = r.u32();
  for (uint32_t i = 0; i < n && r.ok; ++i) {
    Listed l;
    l.blob = r.str();
    l.comment = r.text();
    out->push_back(l);
  }
  return r.ok && r.at == reply.size() && out->size() == n;
}

struct ScriptedConfirmer final : ISshAgentConfirmer {
  bool say = true;
  std::atomic<int> asked{0};
  std::string fingerprint, comment;
  SshAgent* remove_from = nullptr;   // the key is taken out of the agent while the user "thinks"
  Bytes remove_blob;
  bool confirm(StringView f, StringView c) override {
    ++asked;
    fingerprint = text_of(f);
    comment = text_of(c);
    if (remove_from) CHECK(remove_from->remove(fakessh::view(remove_blob)) == SshAgentResult::Ok);
    return say;
  }
};

// ---------------------------------------------------------------------------------------------------------------------------------------- the agent's own interface

static void test_keys() {
  TestAllocator a;
  {
    Rig rig(a);
    SshAgent& agent = rig.agent;
    CHECK(agent.count() == 0 && !agent.locked() && agent.version() == 0);
    CHECK(agent.add(SharedPointer<SshPrivateKey>(), "nothing") == SshAgentResult::Invalid && agent.version() == 0);
    std::vector<TestKey> keys;
    for (const char* name : kKeyNames) keys.push_back(vector_key(name, a));
    uint64_t version = agent.version();
    for (size_t i = 0; i < keys.size(); ++i) {
      CHECK(agent.add(keys[i].key, sv(std::string("key ") + kKeyNames[i])) == SshAgentResult::Ok);
      CHECK(agent.version() > version && agent.count() == i + 1);
      version = agent.version();
    }
    {
      List<SharedPointer<SshAgentIdentity>> list(a);
      CHECK(agent.identities(&list) == SshAgentResult::Ok && list.count() == keys.size());
      CHECK(agent.version() == version);   // (looking changes nothing)
      for (size_t i = 0; i < keys.size() && i < list.count(); ++i) {
        const SshAgentIdentity& id = *list[i];
        CHECK(bytes_of(id.public_blob.view()) == keys[i].blob);   // in the order they were added
        CHECK(text_of(id.comment.view()) == std::string("key ") + kKeyNames[i]);
        CHECK(id.algorithm.view().equals(keys[i].key->algorithm()));
        CHECK(bytes_of(ConstByteView(id.fingerprint, 32)) == fakessh::sha256(keys[i].blob));
        CHECK(id.fingerprint_text.size() == 50 && id.fingerprint_text.view().first(7).equals("SHA256:"));
        CHECK(id.expires_ms == 0 && !id.confirm);
      }
    }
    {   // the fingerprint's text is what ssh-keygen prints: unpadded base64 (RFC 4648's vectors hold for the alphabet and the tail)
      uint8_t zeros[32] = {};
      String text(a);
      CHECK(SshAgent::fingerprint_text(zeros, &text) && text.view().equals("SHA256:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
      uint8_t ones[32];
      memset(ones, 0xFF, sizeof ones);
      text.clear();
      CHECK(SshAgent::fingerprint_text(ones, &text) && text_of(text.view()) == "SHA256:" + std::string(42, '/') + "8");
      uint8_t counted[32];
      for (int i = 0; i < 32; ++i) counted[i] = static_cast<uint8_t>(i);
      text.clear();
      CHECK(SshAgent::fingerprint_text(counted, &text) && text.view().equals("SHA256:AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8"));
    }
    // A key that is there already keeps its place and takes the new comment and constraints.
    SshAgentConstraints confirm;
    confirm.confirm = true;
    CHECK(agent.add(keys[1].key, "again", confirm) == SshAgentResult::Ok && agent.count() == keys.size() && agent.version() > version);
    {
      List<SharedPointer<SshAgentIdentity>> list(a);
      CHECK(agent.identities(&list) == SshAgentResult::Ok && list.count() == keys.size());
      CHECK(list.count() > 1 && bytes_of(list[1]->public_blob.view()) == keys[1].blob && list[1]->comment.view().equals("again") && list[1]->confirm);
    }
    // The same key parsed a second time is the same key.
    TestKey twin = vector_key(kKeyNames[0], a);
    CHECK(agent.add(twin.key, "twin") == SshAgentResult::Ok && agent.count() == keys.size());
    // Removing.
    version = agent.version();
    Bytes unknown = keys[0].blob;
    unknown.back() ^= 1;
    CHECK(agent.remove(fakessh::view(unknown)) == SshAgentResult::NotFound && agent.version() == version);
    CHECK(agent.remove(ConstByteView()) == SshAgentResult::NotFound);
    CHECK(agent.remove(fakessh::view(keys[2].blob)) == SshAgentResult::Ok && agent.count() == keys.size() - 1 && agent.version() > version);
    CHECK(agent.remove(fakessh::view(keys[2].blob)) == SshAgentResult::NotFound);
    version = agent.version();
    CHECK(agent.remove_all() == SshAgentResult::Ok && agent.count() == 0 && agent.version() > version);
    version = agent.version();
    CHECK(agent.remove_all() == SshAgentResult::Ok && agent.version() == version);   // (nothing there: nothing changed)
  }
  CHECK(a.live == 0);
}

static void test_signing() {
  TestAllocator a;
  {
    Rig rig(a);
    SshAgent& agent = rig.agent;
    const Bytes data = {'s', 'i', 'g', 'n', ' ', 'm', 'e', 0, 1, 2, 3};
    for (const char* name : kKeyNames) {
      const TestKey k = vector_key(name, a);
      CHECK(agent.add(k.key, name) == SshAgentResult::Ok);
      const bool rsa = k.key->kind() == SshPrivateKey::Kind::Rsa;
      // The flags pick an RSA key's hash (both: SHA-256, as OpenSSH's agent); every other key signs the one way it can, whatever they are.
      static const struct { uint32_t flags; const char* rsa; } kFlags[] = {
          {0, "ssh-rsa"}, {SshAgent::kRsaSha256, "rsa-sha2-256"}, {SshAgent::kRsaSha512, "rsa-sha2-512"}, {SshAgent::kRsaSha256 | SshAgent::kRsaSha512, "rsa-sha2-256"},
          {0x80000001u, "ssh-rsa"}, {0xFFFFFFFFu, "rsa-sha2-256"}};
      for (const auto& f : kFlags) {
        ByteBuffer signature(a);
        CHECK(agent.sign(fakessh::view(k.blob), fakessh::view(data), f.flags, &signature) == SshAgentResult::Ok);
        const std::string expect = rsa ? std::string(f.rsa) : text_of(k.key->algorithm());
        if (!signature_good(k.blob, bytes_of(signature.view()), data, expect)) {
          printf("FAILED: \"%s\" with flags %x: a %s signature that verifies was expected, got %s\n", name, f.flags, expect.c_str(), signature_type(bytes_of(signature.view())).c_str());
          ++g_failed;
        }
      }
      ByteBuffer empty(a);   // (nothing to sign is still something to sign)
      CHECK(agent.sign(fakessh::view(k.blob), ConstByteView(), SshAgent::kRsaSha512, &empty) == SshAgentResult::Ok && empty.size() > 0);
    }
    CHECK(SshAgent::flags_for("rsa-sha2-512") == SshAgent::kRsaSha512 && SshAgent::flags_for("rsa-sha2-256") == SshAgent::kRsaSha256);
    CHECK(SshAgent::flags_for("ssh-rsa") == 0 && SshAgent::flags_for("ssh-ed25519") == 0 && SshAgent::flags_for("") == 0);
    // A key the agent does not hold.
    Bytes unknown = vector_key(kKeyNames[0], a).blob;
    unknown[unknown.size() / 2] ^= 0x10;
    ByteBuffer signature(a);
    CHECK(agent.sign(fakessh::view(unknown), fakessh::view(data), 0, &signature) == SshAgentResult::NotFound && signature.size() == 0);
    CHECK(agent.sign(ConstByteView(), fakessh::view(data), 0, &signature) == SshAgentResult::NotFound && signature.size() == 0);
  }
  CHECK(a.live == 0);
}

static void test_lifetimes() {
  TestAllocator a;
  {
    Rig rig(a);
    SshAgent& agent = rig.agent;
    const TestKey forever = vector_key("ed25519 openssh", a), brief = vector_key("p256 openssh", a), longer = vector_key("p384 openssh", a);
    SshAgentConstraints ten, hour;
    ten.lifetime_seconds = 10;
    hour.lifetime_seconds = 3600;
    CHECK(agent.add(forever.key, "forever") == SshAgentResult::Ok);
    CHECK(agent.add(brief.key, "ten seconds", ten) == SshAgentResult::Ok);
    CHECK(agent.add(longer.key, "an hour", hour) == SshAgentResult::Ok);
    {
      List<SharedPointer<SshAgentIdentity>> list(a);
      CHECK(agent.identities(&list) == SshAgentResult::Ok && list.count() == 3);
      CHECK(list.count() == 3 && list[0]->expires_ms == 0 && list[1]->expires_ms == agent.now_ms() + 10000 && list[2]->expires_ms == agent.now_ms() + 3600000);
    }
    const Bytes data = {9, 8, 7};
    ByteBuffer signature(a);
    rig.clock.ms += 9999;   // one millisecond to go
    uint64_t version = agent.version();
    CHECK(agent.count() == 3 && agent.version() == version);
    CHECK(agent.sign(fakessh::view(brief.blob), fakessh::view(data), 0, &signature) == SshAgentResult::Ok);
    rig.clock.ms += 1;      // gone - noticed when the agent is next used
    signature.clear();
    CHECK(agent.sign(fakessh::view(brief.blob), fakessh::view(data), 0, &signature) == SshAgentResult::NotFound && signature.size() == 0);
    CHECK(agent.version() > version && agent.count() == 2);
    CHECK(agent.remove(fakessh::view(brief.blob)) == SshAgentResult::NotFound);
    {
      std::vector<Listed> listed;
      CHECK(list_identities(agent, a, &listed) && listed.size() == 2 && listed[0].blob == forever.blob && listed[1].blob == longer.blob);
    }
    // Added again, a key's time starts again; added without a lifetime, it stays.
    rig.clock.ms += 3000000;
    CHECK(agent.add(longer.key, "an hour, again", hour) == SshAgentResult::Ok);
    rig.clock.ms += 3599999;
    CHECK(agent.count() == 2);
    CHECK(agent.add(longer.key, "for good") == SshAgentResult::Ok);
    rig.clock.ms += 100000000;
    version = agent.version();
    CHECK(agent.count() == 2 && agent.version() == version);
    // count() alone notices an expiry too (a user interface polls it and the version).
    CHECK(agent.add(brief.key, "ten seconds", ten) == SshAgentResult::Ok && agent.count() == 3);
    version = agent.version();
    rig.clock.ms += 10000;
    CHECK(agent.count() == 2 && agent.version() > version);
    // The longest lifetime the protocol can ask for does not wrap.
    SshAgentConstraints longest;
    longest.lifetime_seconds = 0xFFFFFFFFu;
    CHECK(agent.add(brief.key, "136 years", longest) == SshAgentResult::Ok);
    rig.clock.ms += 0xFFFFFFFFull * 1000 - 1;
    CHECK(agent.count() == 3);
    rig.clock.ms += 1;
    CHECK(agent.count() == 2);
  }
  CHECK(a.live == 0);
}

static void test_confirmation() {
  TestAllocator a;
  {
    Rig rig(a);
    SshAgent& agent = rig.agent;
    const TestKey asks = vector_key("ed25519 openssh", a), plain = vector_key("p256 openssh", a);
    SshAgentConstraints confirm;
    confirm.confirm = true;
    CHECK(agent.add(asks.key, "asks first", confirm) == SshAgentResult::Ok && agent.add(plain.key, "plain") == SshAgentResult::Ok);
    const Bytes data = {1, 2, 3, 4};
    ByteBuffer signature(a);
    // Nobody to ask: no signature. The other key is not held up.
    CHECK(agent.sign(fakessh::view(asks.blob), fakessh::view(data), 0, &signature) == SshAgentResult::Refused && signature.size() == 0);
    CHECK(is(ask(agent, a, sign_message(asks.blob, data, 0)), SshAgent::kFailure));
    CHECK(agent.sign(fakessh::view(plain.blob), fakessh::view(data), 0, &signature) == SshAgentResult::Ok);
    signature.clear();
    ScriptedConfirmer user;
    agent.set_confirmer(&user);
    user.say = false;
    CHECK(agent.sign(fakessh::view(asks.blob), fakessh::view(data), 0, &signature) == SshAgentResult::Refused && signature.size() == 0 && user.asked == 1);
    CHECK(is(ask(agent, a, sign_message(asks.blob, data, 0)), SshAgent::kFailure) && user.asked == 2);
    user.say = true;
    CHECK(agent.sign(fakessh::view(asks.blob), fakessh::view(data), 0, &signature) == SshAgentResult::Ok && user.asked == 3);
    CHECK(signature_good(asks.blob, bytes_of(signature.view()), data, "ssh-ed25519"));
    CHECK(user.comment == "asks first" && user.fingerprint.size() == 50 && user.fingerprint.compare(0, 7, "SHA256:") == 0);
    {
      List<SharedPointer<SshAgentIdentity>> list(a);
      CHECK(agent.identities(&list) == SshAgentResult::Ok && list.count() == 2 && list[0]->confirm && !list[1]->confirm);
      CHECK(list.count() == 2 && text_of(list[0]->fingerprint_text.view()) == user.fingerprint);
    }
    // Asked every time; a key that does not ask never is.
    signature.clear();
    CHECK(agent.sign(fakessh::view(asks.blob), fakessh::view(data), 0, &signature) == SshAgentResult::Ok && user.asked == 4);
    CHECK(agent.sign(fakessh::view(plain.blob), fakessh::view(data), 0, &signature) == SshAgentResult::Ok && user.asked == 4);
    // The key goes while the user is asked: yes is too late.
    signature.clear();
    user.remove_from = &agent;
    user.remove_blob = asks.blob;
    CHECK(agent.sign(fakessh::view(asks.blob), fakessh::view(data), 0, &signature) == SshAgentResult::NotFound && signature.size() == 0 && user.asked == 5);
    user.remove_from = nullptr;
    // Without the confirmer again: refused again.
    CHECK(agent.add(asks.key, "asks first", confirm) == SshAgentResult::Ok);
    agent.set_confirmer(nullptr);
    CHECK(agent.sign(fakessh::view(asks.blob), fakessh::view(data), 0, &signature) == SshAgentResult::Refused && user.asked == 5);
    // Added again without the constraint, it signs unasked.
    CHECK(agent.add(asks.key, "asks no more") == SshAgentResult::Ok);
    CHECK(agent.sign(fakessh::view(asks.blob), fakessh::view(data), 0, &signature) == SshAgentResult::Ok);
  }
  CHECK(a.live == 0);
}

static void test_lock() {
  TestAllocator a;
  {
    Rig rig(a);
    SshAgent& agent = rig.agent;
    const TestKey k = vector_key("ed25519 openssh", a), other = vector_key("p256 openssh", a);
    CHECK(agent.add(k.key, "mine") == SshAgentResult::Ok);
    const Bytes data = {5, 5, 5};
    ByteBuffer signature(a);
    CHECK(agent.unlock("anything") == SshAgentResult::NotLocked);
    CHECK(agent.lock("") == SshAgentResult::Invalid && !agent.locked());
    uint64_t version = agent.version();
    CHECK(agent.lock("open sesame") == SshAgentResult::Ok && agent.locked() && agent.version() > version);
    version = agent.version();
    // Locked: nothing but the unlock.
    CHECK(agent.lock("open sesame") == SshAgentResult::Locked && agent.lock("another") == SshAgentResult::Locked);
    CHECK(agent.add(other.key, "no") == SshAgentResult::Locked && agent.remove(fakessh::view(k.blob)) == SshAgentResult::Locked);
    CHECK(agent.remove_all() == SshAgentResult::Locked);
    List<SharedPointer<SshAgentIdentity>> list(a);
    CHECK(agent.identities(&list) == SshAgentResult::Locked && list.count() == 0);
    CHECK(agent.sign(fakessh::view(k.blob), fakessh::view(data), 0, &signature) == SshAgentResult::Locked && signature.size() == 0);
    CHECK(agent.count() == 1 && agent.version() == version);   // (the key is still held)
    // A wrong passphrase, and the wait that follows it: 100 ms more for each one, during which even the right one is not looked at.
    CHECK(agent.unlock("open sesam") == SshAgentResult::WrongPassphrase && agent.locked());
    CHECK(agent.unlock("open sesame") == SshAgentResult::Throttled && agent.locked());
    rig.clock.ms += 99;
    CHECK(agent.unlock("open sesame") == SshAgentResult::Throttled);
    rig.clock.ms += 1;
    CHECK(agent.unlock("") == SshAgentResult::WrongPassphrase);                 // the second miss: 200 ms
    rig.clock.ms += 199;
    CHECK(agent.unlock("open sesame") == SshAgentResult::Throttled);
    rig.clock.ms += 1;
    CHECK(agent.unlock(StringView("open sesame\0", 12)) == SshAgentResult::WrongPassphrase && agent.locked());   // (a NUL more is another passphrase)
    rig.clock.ms += 300;
    CHECK(agent.unlock("OPEN SESAME") == SshAgentResult::WrongPassphrase);
    rig.clock.ms += 400;
    CHECK(agent.version() == version);
    CHECK(agent.unlock("open sesame") == SshAgentResult::Ok && !agent.locked() && agent.version() > version);
    CHECK(agent.sign(fakessh::view(k.blob), fakessh::view(data), 0, &signature) == SshAgentResult::Ok);
    CHECK(agent.unlock("open sesame") == SshAgentResult::NotLocked);
    // Locked again, the count of misses starts again; and the wait stops growing at ten seconds.
    CHECK(agent.lock("second") == SshAgentResult::Ok);
    CHECK(agent.unlock("open sesame") == SshAgentResult::WrongPassphrase);      // (the old passphrase is nothing now)
    rig.clock.ms += 100;
    for (uint32_t miss = 2; miss <= 130; ++miss) {
      CHECK(agent.unlock("wrong") == SshAgentResult::WrongPassphrase);
      const uint64_t wait = (miss < SshAgent::kMaxUnlockFailures ? miss : SshAgent::kMaxUnlockFailures) * SshAgent::kUnlockDelayStepMs;
      rig.clock.ms += wait - 1;
      CHECK(agent.unlock("second") == SshAgentResult::Throttled);
      rig.clock.ms += 1;
    }
    CHECK(agent.unlock("second") == SshAgentResult::Ok && agent.count() == 1);
  }
  CHECK(a.live == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------- the protocol

static void test_messages() {
  TestAllocator a;
  {
    Rig rig(a);
    SshAgent& agent = rig.agent;
    const Bytes data = {'d', 'a', 't', 'a'};
    {
      std::vector<Listed> listed;
      CHECK(list_identities(agent, a, &listed) && listed.empty());
      CHECK(ask(agent, a, Bytes{SshAgent::kRequestIdentities}) == (Bytes{SshAgent::kIdentitiesAnswer, 0, 0, 0, 0}));
    }
    // SSH_AGENTC_ADD_IDENTITY, for every kind of key, as the protocol carries it.
    std::vector<TestKey> keys;
    for (const char* name : kKeyNames) {
      keys.push_back(vector_key(name, a));
      CHECK(is(ask(agent, a, add_message(*keys.back().key, a, std::string("wire ") + name)), SshAgent::kSuccess));
    }
    CHECK(agent.count() == keys.size());
    {
      std::vector<Listed> listed;
      CHECK(list_identities(agent, a, &listed) && listed.size() == keys.size());
      for (size_t i = 0; i < keys.size() && i < listed.size(); ++i) CHECK(listed[i].blob == keys[i].blob && listed[i].comment == std::string("wire ") + kKeyNames[i]);
    }
    // SSH_AGENTC_SIGN_REQUEST: the key that arrived over the wire signs like the one from the file.
    for (const TestKey& k : keys) {
      const bool rsa = k.key->kind() == SshPrivateKey::Kind::Rsa;
      static const struct { uint32_t flags; const char* rsa; } kFlags[] = {{0, "ssh-rsa"}, {2, "rsa-sha2-256"}, {4, "rsa-sha2-512"}, {6, "rsa-sha2-256"}};
      for (const auto& f : kFlags) {
        const Bytes reply = ask(agent, a, sign_message(k.blob, data, f.flags));
        Reader r(reply);
        CHECK(r.u8() == SshAgent::kSignResponse);
        const Bytes signature = r.str();
        CHECK(r.ok && r.at == reply.size());
        CHECK(signature_good(k.blob, signature, data, rsa ? std::string(f.rsa) : text_of(k.key->algorithm())));
      }
    }
    {   // a key the agent does not hold; a request with more after the flags (taken, as OpenSSH's agent takes it)
      Bytes unknown = keys[0].blob;
      unknown.back() ^= 0x40;
      CHECK(is(ask(agent, a, sign_message(unknown, data, 0)), SshAgent::kFailure));
      Bytes longer = sign_message(keys[0].blob, data, 0);
      longer.push_back(0);
      CHECK(ask(agent, a, longer).size() > 1);
    }
    // SSH_AGENTC_ADD_IDENTITY of a key that is there: the comment is replaced.
    CHECK(is(ask(agent, a, add_message(*keys[0].key, a, "renamed")), SshAgent::kSuccess) && agent.count() == keys.size());
    {
      std::vector<Listed> listed;
      CHECK(list_identities(agent, a, &listed) && listed.size() == keys.size() && listed[0].comment == "renamed" && listed[0].blob == keys[0].blob);
    }
    // A comment may be empty, or any bytes.
    CHECK(is(ask(agent, a, add_message(*keys[1].key, a, "")), SshAgent::kSuccess));
    CHECK(is(ask(agent, a, add_message(*keys[2].key, a, std::string("\0\xff\n", 3))), SshAgent::kSuccess));
    {
      std::vector<Listed> listed;
      CHECK(list_identities(agent, a, &listed) && listed.size() == keys.size() && listed[1].comment.empty() && listed[2].comment == std::string("\0\xff\n", 3));
    }
    // SSH_AGENTC_REMOVE_IDENTITY.
    CHECK(is(ask(agent, a, Writer().u8(SshAgent::kRemoveIdentity).str(keys[3].blob).b), SshAgent::kSuccess) && agent.count() == keys.size() - 1);
    CHECK(is(ask(agent, a, Writer().u8(SshAgent::kRemoveIdentity).str(keys[3].blob).b), SshAgent::kFailure));
    CHECK(is(ask(agent, a, Writer().u8(SshAgent::kRemoveIdentity).str(Bytes()).b), SshAgent::kFailure));
    CHECK(is(ask(agent, a, sign_message(keys[3].blob, data, 0)), SshAgent::kFailure));
    // SSH_AGENTC_REMOVE_ALL_IDENTITIES (which is no failure when there is nothing).
    CHECK(is(ask(agent, a, Bytes{SshAgent::kRemoveAllIdentities}), SshAgent::kSuccess) && agent.count() == 0);
    CHECK(is(ask(agent, a, Bytes{SshAgent::kRemoveAllIdentities}), SshAgent::kSuccess));

    // SSH_AGENTC_ADD_ID_CONSTRAINED.
    const TestKey& k = keys[0];
    {   // a lifetime
      const Bytes constraints = Writer().u8(SshAgent::kConstrainLifetime).u32(60).b;
      CHECK(is(ask(agent, a, add_message(*k.key, a, "a minute", &constraints)), SshAgent::kSuccess) && agent.count() == 1);
      rig.clock.ms += 59999;
      CHECK(ask(agent, a, sign_message(k.blob, data, 0)).size() > 1);
      rig.clock.ms += 1;
      CHECK(is(ask(agent, a, sign_message(k.blob, data, 0)), SshAgent::kFailure) && agent.count() == 0);
      std::vector<Listed> listed;
      CHECK(list_identities(agent, a, &listed) && listed.empty());
    }
    {   // confirmation, and both together (in either order)
      const Bytes constraints = Writer().u8(SshAgent::kConstrainConfirm).b;
      CHECK(is(ask(agent, a, add_message(*k.key, a, "ask me", &constraints)), SshAgent::kSuccess));
      CHECK(is(ask(agent, a, sign_message(k.blob, data, 0)), SshAgent::kFailure));   // nobody to ask
      ScriptedConfirmer user;
      agent.set_confirmer(&user);
      CHECK(ask(agent, a, sign_message(k.blob, data, 0)).size() > 1 && user.asked == 1 && user.comment == "ask me");
      const Bytes both = Writer().u8(SshAgent::kConstrainConfirm).u8(SshAgent::kConstrainLifetime).u32(5).b;
      CHECK(is(ask(agent, a, add_message(*k.key, a, "both", &both)), SshAgent::kSuccess));
      List<SharedPointer<SshAgentIdentity>> list(a);
      CHECK(agent.identities(&list) == SshAgentResult::Ok && list.count() == 1 && list[0]->confirm && list[0]->expires_ms == agent.now_ms() + 5000);
      agent.set_confirmer(nullptr);
      // No constraints at all is a plain add; a lifetime of nothing is no lifetime.
      const Bytes none, zero = Writer().u8(SshAgent::kConstrainLifetime).u32(0).b;
      CHECK(is(ask(agent, a, add_message(*k.key, a, "plain", &none)), SshAgent::kSuccess));
      CHECK(is(ask(agent, a, add_message(*k.key, a, "plain", &zero)), SshAgent::kSuccess));
      list.clear();
      CHECK(agent.identities(&list) == SshAgentResult::Ok && list.count() == 1 && !list[0]->confirm && list[0]->expires_ms == 0);
      CHECK(is(ask(agent, a, Bytes{SshAgent::kRemoveAllIdentities}), SshAgent::kSuccess));
    }
    {   // constraints the agent cannot keep, or cannot read: the key is not added
      const std::vector<Bytes> bad = {
          Writer().u8(SshAgent::kConstrainLifetime).u32(10).u8(SshAgent::kConstrainLifetime).u32(20).b,   // twice
          Writer().u8(SshAgent::kConstrainConfirm).u8(SshAgent::kConstrainConfirm).b,                    // twice
          Writer().u8(SshAgent::kConstrainLifetime).b,                                                  // cut short
          Writer().u8(SshAgent::kConstrainLifetime).u8(0).u8(0).u8(1).b,
          Writer().u8(SshAgent::kConstrainMaxSign).u32(5).b,                                            // XMSS only
          Writer().u8(SshAgent::kConstrainExtension).str("restrict-destination-v00@openssh.com").str(Bytes()).b,
          Writer().u8(SshAgent::kConstrainExtension).str("associated-certs-v00@openssh.com").u8(0).str(Bytes()).b,
          Writer().u8(SshAgent::kConstrainExtension).str("nobody-knows@example.org").b,
          Writer().u8(SshAgent::kConstrainExtension).b,
          Writer().u8(SshAgent::kConstrainConfirm).u8(SshAgent::kConstrainExtension).str("nobody-knows@example.org").b,
          Writer().u8(77).b,
          Writer().u8(0).b,
          Writer().u8(SshAgent::kConstrainConfirm).u8(200).u32(1).b};
      for (const Bytes& constraints : bad) CHECK(is(ask(agent, a, add_message(*k.key, a, "constrained", &constraints)), SshAgent::kFailure) && agent.count() == 0);
    }

    // SSH_AGENTC_LOCK and SSH_AGENTC_UNLOCK.
    CHECK(is(ask(agent, a, add_message(*k.key, a, "locked up")), SshAgent::kSuccess));
    const Bytes lock = Writer().u8(SshAgent::kLock).str("passphrase").b, unlock = Writer().u8(SshAgent::kUnlock).str("passphrase").b;
    CHECK(is(ask(agent, a, unlock), SshAgent::kFailure));   // not locked
    CHECK(is(ask(agent, a, Writer().u8(SshAgent::kLock).str("").b), SshAgent::kFailure) && !agent.locked());
    CHECK(is(ask(agent, a, lock), SshAgent::kSuccess) && agent.locked());
    CHECK(ask(agent, a, Bytes{SshAgent::kRequestIdentities}) == (Bytes{SshAgent::kIdentitiesAnswer, 0, 0, 0, 0}));   // an empty list, not a failure
    CHECK(is(ask(agent, a, lock), SshAgent::kFailure));
    CHECK(is(ask(agent, a, sign_message(k.blob, data, 0)), SshAgent::kFailure));
    CHECK(is(ask(agent, a, add_message(*keys[1].key, a, "no")), SshAgent::kFailure));
    CHECK(is(ask(agent, a, Writer().u8(SshAgent::kRemoveIdentity).str(k.blob).b), SshAgent::kFailure));
    CHECK(is(ask(agent, a, Bytes{SshAgent::kRemoveAllIdentities}), SshAgent::kFailure));
    CHECK(is(ask(agent, a, Writer().u8(SshAgent::kExtension).str("query").b), SshAgent::kFailure));
    CHECK(is(ask(agent, a, Bytes{SshAgent::kAddSmartcardKey}), SshAgent::kFailure) && is(ask(agent, a, Bytes{99}), SshAgent::kFailure));
    CHECK(is(ask(agent, a, Bytes()), SshAgent::kFailure));
    CHECK(is(ask(agent, a, Writer().u8(SshAgent::kUnlock).str("passphrasf").b), SshAgent::kFailure) && agent.locked());
    CHECK(is(ask(agent, a, unlock), SshAgent::kFailure) && agent.locked());   // too soon after the miss
    rig.clock.ms += 100;
    CHECK(is(ask(agent, a, Bytes{SshAgent::kUnlock}), SshAgent::kFailure) && agent.locked());   // (malformed: not a try, no wait)
    CHECK(is(ask(agent, a, unlock), SshAgent::kSuccess) && !agent.locked() && agent.count() == 1);
    CHECK(is(ask(agent, a, unlock), SshAgent::kFailure));
    CHECK(ask(agent, a, sign_message(k.blob, data, 0)).size() > 1);

    // SSH_AGENTC_EXTENSION.
    {
      const Bytes reply = ask(agent, a, Writer().u8(SshAgent::kExtension).str("query").b);
      Reader r(reply);
      CHECK(r.u8() == SshAgent::kExtensionResponse && r.text() == "query" && r.text() == "query" && r.ok && r.at == reply.size());
      CHECK(is(ask(agent, a, Writer().u8(SshAgent::kExtension).str("session-bind@openssh.com").str(Bytes(40, 1)).b), SshAgent::kExtensionFailure));
      CHECK(is(ask(agent, a, Writer().u8(SshAgent::kExtension).str("nobody-knows@example.org").b), SshAgent::kExtensionFailure));
      CHECK(is(ask(agent, a, Writer().u8(SshAgent::kExtension).str("").b), SshAgent::kExtensionFailure));
      CHECK(is(ask(agent, a, Bytes{SshAgent::kExtension}), SshAgent::kFailure));                 // no name at all
      CHECK(is(ask(agent, a, Bytes{SshAgent::kExtension, 0, 0, 0, 9, 'q'}), SshAgent::kFailure));
    }
    // Smartcards: there are none.
    CHECK(is(ask(agent, a, Writer().u8(SshAgent::kAddSmartcardKey).str("/usr/lib/opensc-pkcs11.so").str("1234").b), SshAgent::kFailure));
    CHECK(is(ask(agent, a, Writer().u8(SshAgent::kRemoveSmartcardKey).str("/usr/lib/opensc-pkcs11.so").str("1234").b), SshAgent::kFailure));
    CHECK(is(ask(agent, a, Writer().u8(SshAgent::kAddSmartcardKeyConstrained).str("/usr/lib/opensc-pkcs11.so").str("1234").u8(2).b), SshAgent::kFailure));
    // Everything else: the SSH 1 messages, the agent's own answers sent as requests, numbers without a meaning, nothing at all.
    for (uint32_t type = 0; type < 256; ++type) {
      switch (type) {
        case SshAgent::kRequestIdentities: case SshAgent::kSignRequest: case SshAgent::kAddIdentity: case SshAgent::kRemoveIdentity:
        case SshAgent::kRemoveAllIdentities: case SshAgent::kLock: case SshAgent::kUnlock: case SshAgent::kAddIdConstrained: case SshAgent::kExtension:
          continue;
        default: break;
      }
      CHECK(is(ask(agent, a, Bytes{static_cast<uint8_t>(type)}), SshAgent::kFailure));
      CHECK(is(ask(agent, a, Writer().u8(static_cast<uint8_t>(type)).str("with a body").u32(7).b), SshAgent::kFailure));
    }
    CHECK(is(ask(agent, a, Bytes()), SshAgent::kFailure));
    CHECK(agent.count() == 1 && !agent.locked());
  }
  CHECK(a.live == 0);
}

// Requests cut short at every length, and with every bit flipped (every `stride`-th for the long ones): always an answer the protocol
// knows, never a crash (the sanitizers watch), and a key is only ever added whole.
static void test_malformed() {
  TestAllocator a;
  {
    const Bytes data = {'x', 'y', 'z'};
    const TestKey held = vector_key("p256 openssh", a);
    struct Case {
      const char* what;
      Bytes request;
      size_t flip_stride;
      bool add;   // a plain add: nothing short of the whole message may add the key
    };
    std::vector<Case> cases;
    const Bytes constraints = Writer().u8(SshAgent::kConstrainLifetime).u32(30).u8(SshAgent::kConstrainConfirm).b;
    for (const char* name : kKeyNames) {
      const TestKey k = vector_key(name, a);
      // Every bit of the small keys; of the others - each flip that leaves a key to check costs long arithmetic - every stride-th, the
      // strides odd so that every position in a byte gets its turn.
      const size_t stride = k.key->kind() == SshPrivateKey::Kind::Ed25519 ? 1 : k.key->kind() == SshPrivateKey::Kind::Rsa ? k.key->bits() / 16 + 1 : k.key->bits() / 32 | 1;
      cases.push_back({name, add_message(*k.key, a, "comment"), stride, true});
      if (k.key->kind() == SshPrivateKey::Kind::Ed25519 || k.key->kind() == SshPrivateKey::Kind::EcdsaP256) cases.push_back({name, add_message(*k.key, a, "c", &constraints), 1, false});
    }
    cases.push_back({"sign", sign_message(held.blob, data, SshAgent::kRsaSha256), 1, false});
    cases.push_back({"remove", Writer().u8(SshAgent::kRemoveIdentity).str(held.blob).b, 1, false});
    cases.push_back({"lock", Writer().u8(SshAgent::kLock).str("pw").b, 1, false});
    cases.push_back({"unlock", Writer().u8(SshAgent::kUnlock).str("pw").b, 1, false});
    cases.push_back({"extension", Writer().u8(SshAgent::kExtension).str("query").b, 1, false});
    cases.push_back({"identities", Bytes{SshAgent::kRequestIdentities}, 1, false});
    cases.push_back({"remove all", Bytes{SshAgent::kRemoveAllIdentities}, 1, false});
    ScriptedConfirmer user;
    // One damaged request, put to an agent that holds one key and - for the unlock - may be locked.
    const auto probe = [&](const Case& c, const Bytes& request, const char* how, size_t where, bool whole_add_only) {
      Rig rig(a);
      SshAgent& agent = rig.agent;
      agent.set_confirmer(&user);
      CHECK(agent.add(held.key, "held") == SshAgentResult::Ok);
      if (strcmp(c.what, "unlock") == 0) CHECK(agent.lock("pw") == SshAgentResult::Ok);
      const Bytes reply = ask(agent, a, request);
      if (!known_answer(reply)) {
        printf("FAILED: %s %s %zu (of %zu bytes): answer %d\n", c.what, how, where, c.request.size(), reply.empty() ? -1 : reply[0]);
        ++g_failed;
      }
      if (whole_add_only && (!is(reply, SshAgent::kFailure) || agent.count() != 1)) {
        printf("FAILED: %s %s %zu (of %zu bytes) added a key\n", c.what, how, where, c.request.size());
        ++g_failed;
      }
      // Whatever was added must be a key that works: it signs, and the signature verifies under the public key the agent lists for it.
      if (!agent.locked()) {
        List<SharedPointer<SshAgentIdentity>> list(a);
        CHECK(agent.identities(&list) == SshAgentResult::Ok);
        for (const SharedPointer<SshAgentIdentity>& id : list.view()) {
          const Bytes blob = bytes_of(id->public_blob.view());
          if (blob == held.blob) continue;
          ByteBuffer signature(a);
          const SshAgentResult signed_ = agent.sign(id->public_blob.view(), fakessh::view(data), SshAgent::kRsaSha256, &signature);
          const Bytes s = bytes_of(signature.view());
          if (signed_ != SshAgentResult::Ok || !fakessh::verify_user_signature(signature_type(s), blob, s, data)) {
            printf("FAILED: %s %s %zu added a key that does not sign for its public key\n", c.what, how, where);
            ++g_failed;
          }
        }
      }
      agent.set_confirmer(nullptr);
    };
    for (const Case& c : cases) {
      // Every prefix. (Copied into a buffer of exactly that size, so that a read past the end is one the address sanitizer sees.)
      for (size_t n = 0; n < c.request.size(); ++n) probe(c, Bytes(c.request.begin(), c.request.begin() + n), "cut to", n, c.add);
      // Every bit (or every stride-th).
      for (size_t bit = 0; bit < c.request.size() * 8; bit += c.flip_stride) {
        Bytes flipped = c.request;
        flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
        probe(c, flipped, "with a flip of bit", bit, false);
      }
    }
  }
  CHECK(a.live == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------- the stream

static Bytes framed(const Bytes& message) { return Writer().str(message).b; }

// Feeds `stream` in pieces of the given sizes (the last size is used for the rest); what came out, and whether the stream went on.
static bool feed_in_pieces(SshAgentStream& stream, TestAllocator& a, const Bytes& bytes, const std::vector<size_t>& sizes, Bytes* out) {
  size_t at = 0, i = 0;
  while (at < bytes.size()) {
    const size_t want = sizes[i < sizes.size() ? i : sizes.size() - 1];
    const size_t n = want < bytes.size() - at ? want : bytes.size() - at;
    ++i;
    ByteBuffer produced(a);
    const bool on = stream.feed(ConstByteView(bytes.data() + at, n), &produced);
    out->insert(out->end(), produced.view().data(), produced.view().data() + produced.size());
    if (!on) return false;
    at += n;
  }
  return true;
}

static void test_stream() {
  TestAllocator a;
  {
    const TestKey k = vector_key("ed25519 openssh", a), rsa = vector_key("rsa2048 openssh", a);
    const Bytes data = {'s', 't', 'r', 'e', 'a', 'm'};
    // A conversation: add two keys, list, sign (Ed25519 signatures are the same every time, so the bytes can be compared), an unknown
    // message, remove, list.
    Bytes conversation;
    std::vector<Bytes> messages = {add_message(*k.key, a, "first"),
                                   add_message(*rsa.key, a, "second"),
                                   Bytes{SshAgent::kRequestIdentities},
                                   sign_message(k.blob, data, 0),
                                   sign_message(rsa.blob, data, SshAgent::kRsaSha512),
                                   Bytes{200, 1, 2, 3},
                                   Writer().u8(SshAgent::kRemoveIdentity).str(k.blob).b,
                                   Bytes{SshAgent::kRequestIdentities}};
    for (const Bytes& m : messages) {
      const Bytes f = framed(m);
      conversation.insert(conversation.end(), f.begin(), f.end());
    }
    Bytes expected;
    {   // all at once
      Rig rig(a);
      SshAgentStream stream(rig.agent, a);
      CHECK(feed_in_pieces(stream, a, conversation, {conversation.size()}, &expected) && stream.pending() == 0);
      // The answers, one by one.
      Reader r(expected);
      const Bytes add1 = r.str(), add2 = r.str(), list1 = r.str(), sign1 = r.str(), sign2 = r.str(), unknown = r.str(), removed = r.str(), list2 = r.str();
      CHECK(r.ok && r.at == expected.size());
      CHECK(is(add1, SshAgent::kSuccess) && is(add2, SshAgent::kSuccess) && is(unknown, SshAgent::kFailure) && is(removed, SshAgent::kSuccess));
      CHECK(list1 == Writer().u8(SshAgent::kIdentitiesAnswer).u32(2).str(k.blob).str("first").str(rsa.blob).str("second").b);
      CHECK(list2 == Writer().u8(SshAgent::kIdentitiesAnswer).u32(1).str(rsa.blob).str("second").b);
      Reader s1(sign1, 1), s2(sign2, 1);
      CHECK(sign1[0] == SshAgent::kSignResponse && signature_good(k.blob, s1.str(), data, "ssh-ed25519"));
      CHECK(sign2[0] == SshAgent::kSignResponse && signature_good(rsa.blob, s2.str(), data, "rsa-sha2-512"));
    }
    // The same bytes however they are cut: a byte at a time, in threes, split inside the length, with messages run together.
    const std::vector<std::vector<size_t>> cuts = {{1}, {3}, {2, 5, 1, 4, 700, 1, 1, 1, 9}, {7}, {64}, {conversation.size() - 1, 1}, {1, conversation.size() - 1}, {4, 1000, 4, 1}};
    for (const std::vector<size_t>& cut : cuts) {
      Rig rig(a);
      SshAgentStream stream(rig.agent, a);
      Bytes got;
      CHECK(feed_in_pieces(stream, a, conversation, cut, &got) && stream.pending() == 0);
      CHECK(got == expected);
    }
    {   // what has not all come waits; nothing comes out before the last byte
      Rig rig(a);
      SshAgentStream stream(rig.agent, a);
      const Bytes f = framed(Bytes{SshAgent::kRequestIdentities});
      ByteBuffer out(a);
      CHECK(stream.feed(ConstByteView(), &out) && out.size() == 0 && stream.pending() == 0);
      CHECK(stream.feed(ConstByteView(f.data(), 2), &out) && out.size() == 0 && stream.pending() == 2);
      CHECK(stream.feed(ConstByteView(f.data() + 2, 2), &out) && out.size() == 0 && stream.pending() == 4);
      CHECK(stream.feed(ConstByteView(f.data() + 4, 1), &out) && out.size() == 9 && stream.pending() == 0);
      CHECK(bytes_of(out.view()) == framed(Bytes{SshAgent::kIdentitiesAnswer, 0, 0, 0, 0}));
    }
    {   // the longest message there may be is handled; one byte more ends the connection as soon as its length is known
      Rig rig(a);
      SshAgentStream stream(rig.agent, a);
      Bytes big(SshAgentStream::kMaxMessage, 0);
      big[0] = 250;
      ByteBuffer out(a);
      const Bytes f = framed(big);
      CHECK(stream.feed(fakessh::view(f), &out) && bytes_of(out.view()) == framed(Bytes{SshAgent::kFailure}));
      out.clear();
      const Bytes too_long = Writer().u32(SshAgentStream::kMaxMessage + 1).b;
      CHECK(stream.feed(ConstByteView(too_long.data(), 3), &out) && out.size() == 0);
      CHECK(!stream.feed(ConstByteView(too_long.data() + 3, 1), &out) && out.size() == 0);
      // ... and stays ended.
      const Bytes fine = framed(Bytes{SshAgent::kRequestIdentities});
      CHECK(!stream.feed(fakessh::view(fine), &out) && out.size() == 0 && stream.pending() == 0);
    }
    {   // a message of no bytes ends it too (as OpenSSH's agent); what was answered before it still comes out
      Rig rig(a);
      SshAgentStream stream(rig.agent, a);
      Bytes bytes = framed(Bytes{SshAgent::kRequestIdentities});
      const Bytes nothing = {0, 0, 0, 0}, after = framed(Bytes{SshAgent::kRemoveAllIdentities});
      bytes.insert(bytes.end(), nothing.begin(), nothing.end());
      bytes.insert(bytes.end(), after.begin(), after.end());
      ByteBuffer out(a);
      CHECK(!stream.feed(fakessh::view(bytes), &out));
      CHECK(bytes_of(out.view()) == framed(Bytes{SshAgent::kIdentitiesAnswer, 0, 0, 0, 0}));
    }
    {   // lengths with a bit flipped, a stream cut anywhere: no crash, and never an answer to a message that did not come whole
      for (size_t bit = 0; bit < 32; ++bit) {
        Rig rig(a);
        SshAgentStream stream(rig.agent, a);
        Bytes bytes = conversation;
        bytes[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
        Bytes got;
        (void)feed_in_pieces(stream, a, bytes, {11}, &got);
        Reader r(got);
        while (r.at < got.size()) CHECK(known_answer(r.str()) && r.ok);
      }
      for (size_t n = 0; n < conversation.size(); n += 17) {
        Rig rig(a);
        SshAgentStream stream(rig.agent, a);
        Bytes got;
        CHECK(feed_in_pieces(stream, a, Bytes(conversation.begin(), conversation.begin() + n), {5}, &got));
        CHECK(got.size() <= expected.size() && got == Bytes(expected.begin(), expected.begin() + got.size()));
      }
    }
  }
  CHECK(a.live == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------- several threads

#define WRONG() do { ++wrong; wrong_line = __LINE__; } while (0)

static void test_threads() {
  TestAllocator a;
  {
    Rig rig(a);
    SshAgent& agent = rig.agent;
    ScriptedConfirmer user;
    agent.set_confirmer(&user);
    std::vector<TestKey> keys;
    for (const char* name : {"ed25519 openssh", "p256 openssh", "p384 openssh", "p521 openssh", "rsa1024 openssh"}) keys.push_back(vector_key(name, a));
    const TestKey shared = vector_key("rsa2048 openssh", a);   // held throughout: every signature with it must come out right
    CHECK(agent.add(shared.key, "shared") == SshAgentResult::Ok);
    constexpr int kThreads = 6, kRounds = 40;
    std::atomic<int> signed_ok{0}, shared_signed{0}, wrong{0}, wrong_line{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
      threads.emplace_back([&, t] {
        const TestKey& mine = keys[static_cast<size_t>(t) % keys.size()];   // (two threads share a key: adding what is there, removing what is gone)
        SshAgentStream stream(agent, a);
        for (int round = 0; round < kRounds; ++round) {
          const Bytes data = {static_cast<uint8_t>(t), static_cast<uint8_t>(round), 'd'};
          SshAgentConstraints constraints;
          constraints.confirm = (round % 5) == 0;
          constraints.lifetime_seconds = (round % 7) == 0 ? 1 : 0;
          const SshAgentResult added = agent.add(mine.key, "mine", constraints);
          if (added != SshAgentResult::Ok && added != SshAgentResult::Locked) WRONG();
          {   // its own key: there, or taken away by the other thread that has it, or expired, or the agent is locked - never anything else
            ByteBuffer signature(a);
            const SshAgentResult r = agent.sign(fakessh::view(mine.blob), fakessh::view(data), SshAgent::kRsaSha256, &signature);
            if (r == SshAgentResult::Ok) {
              ++signed_ok;
              const Bytes s = bytes_of(signature.view());
              if (!fakessh::verify_user_signature(signature_type(s), mine.blob, s, data)) WRONG();
            } else if (r != SshAgentResult::NotFound && r != SshAgentResult::Locked && r != SshAgentResult::Refused) {   // (refused: it asks, and nobody is there to ask just then)
              WRONG();
            }
          }
          {   // the shared key, through the protocol and a stream of its own
            const Bytes request = framed(sign_message(shared.blob, data, round % 2 ? SshAgent::kRsaSha512 : SshAgent::kRsaSha256));
            ByteBuffer out(a);
            if (!stream.feed(fakessh::view(request), &out)) WRONG();
            const Bytes got = bytes_of(out.view());
            Reader outer(got);
            const Bytes reply = outer.str();
            if (!outer.ok || reply.empty()) {
              WRONG();
            } else if (reply[0] == SshAgent::kSignResponse) {
              Reader r(reply, 1);
              const Bytes s = r.str();
              if (!r.ok || !fakessh::verify_user_signature(round % 2 ? "rsa-sha2-512" : "rsa-sha2-256", shared.blob, s, data)) WRONG();
              ++shared_signed;
            } else if (reply[0] != SshAgent::kFailure) {   // (failure: locked just then)
              WRONG();
            }
          }
          {   // listing: whole entries, the shared key among them unless the agent is locked
            List<SharedPointer<SshAgentIdentity>> list(a);
            const SshAgentResult r = agent.identities(&list);
            bool found = false;
            for (const SharedPointer<SshAgentIdentity>& id : list.view()) {
              found = found || bytes_of(id->public_blob.view()) == shared.blob;
              if (id->fingerprint_text.size() != 50 || id->algorithm.empty()) WRONG();
            }
            if (r == SshAgentResult::Ok ? !found : (r != SshAgentResult::Locked || list.count() != 0)) WRONG();
            ByteBuffer reply(a);
            const Bytes request = {SshAgent::kRequestIdentities};
            if (!agent.handle(fakessh::view(request), &reply) || reply.size() < 5 || reply.view()[0] != SshAgent::kIdentitiesAnswer) WRONG();
          }
          (void)agent.count();
          (void)agent.version();
          if (round % 3 == 0) {
            const SshAgentResult r = agent.remove(fakessh::view(mine.blob));
            if (r != SshAgentResult::Ok && r != SshAgentResult::NotFound && r != SshAgentResult::Locked) WRONG();
          }
          if (t == 0 && round % 10 == 5) {   // one thread locks the agent for a moment
            if (agent.lock("threads") != SshAgentResult::Ok) WRONG();
            std::this_thread::yield();
            if (agent.unlock("threads") != SshAgentResult::Ok) WRONG();
          }
          if (t == 1 && round % 4 == 0) rig.clock.ms += 600;   // ... and one moves the clock, so that keys expire under the others
          if (t == 2 && round % 8 == 0) agent.set_confirmer(round % 16 == 0 ? nullptr : &user);
        }
      });
    for (std::thread& th : threads) th.join();
    if (wrong != 0) printf("FAILED: %d wrong outcomes in the threads, the last at line %d\n", wrong.load(), wrong_line.load());
    CHECK(wrong == 0);
    CHECK(shared_signed > 0 && signed_ok > 0);
    // The shared key was never touched; the others are there or not, each at most once.
    List<SharedPointer<SshAgentIdentity>> list(a);
    CHECK(agent.identities(&list) == SshAgentResult::Ok && list.count() >= 1 && list.count() <= keys.size() + 1 && agent.count() == list.count());
    for (uint64_t i = 0; i < list.count(); ++i)
      for (uint64_t j = i + 1; j < list.count(); ++j) CHECK(bytes_of(list[i]->public_blob.view()) != bytes_of(list[j]->public_blob.view()));
    CHECK(list.count() >= 1 && bytes_of(list[0]->public_blob.view()) == shared.blob);
    agent.set_confirmer(nullptr);
  }
  CHECK(a.live == 0);
}

int main() {
  test_keys();
  test_signing();
  test_lifetimes();
  test_confirmation();
  test_lock();
  test_messages();
  test_malformed();
  test_stream();
  test_threads();
  if (g_failed) {
    printf("%d checks failed\n", g_failed.load());
    return 1;
  }
  printf("SshAgentTest: all passed\n");
  return 0;
}
