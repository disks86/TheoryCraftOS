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

// Trust on first use: the identity (a fingerprint of the host key or certificate) a server showed the first time is remembered for as long as the
// program runs; a different one later is a server that is not who it was. Keys are made up by the caller ("sftp:name:port").
// A program that wants to ask its user first marks the key (ask_first): the first identity is then only noted as pending, check() answers
// Unconfirmed, and confirm() makes it the trusted one. An identity that differs from the trusted one is noted as pending too (Changed), so that
// the user can be shown it and accept the change with confirm(). The trusted identities can be saved and loaded (for_each_trusted, restore);
// version() says when there is something new to save.
#pragma once
#include "Kernel/Sync.hpp"
#include "Utility/Move.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"

namespace network {

class HostTrust {
 public:
  explicit HostTrust(allocators::IAllocator& allocator) : allocator_(allocator), entries_(allocator) {}

  enum class Result : uint8_t { New, Match, Changed, OutOfMemory, Unconfirmed };
  static constexpr uint32_t kFingerprintSize = 32;

  // Remembers `fingerprint` (32 bytes) for `key` the first time (New); later answers Match if it is the same and Changed if it is not. For a key
  // marked with ask_first() that has no trusted fingerprint yet the answer is Unconfirmed instead of New. With Changed and Unconfirmed the
  // fingerprint is kept as the pending one (see pending(), confirm()) and nothing else changes.
  Result check(StringView key, const uint8_t* fingerprint) {
    kernel::ScopedRecursiveMutex lock(mutex_);
    Entry* e = find(key);
    if (!e) {
      Entry made(allocator_);
      if (!made.key.assign(key)) [[unlikely]] return Result::OutOfMemory;
      copy(made.trusted, fingerprint);
      made.has_trusted = true;
      if (!entries_.push_back(util::move(made))) [[unlikely]] return Result::OutOfMemory;
      ++version_;
      return Result::New;
    }
    if (e->has_trusted) {
      if (same(e->trusted, fingerprint)) {
        e->has_pending = false;   // (the server is who it was: an identity refused earlier is not waiting for an answer any more)
        return Result::Match;
      }
      copy(e->pending, fingerprint);
      e->has_pending = true;
      return Result::Changed;
    }
    if (e->ask) {
      copy(e->pending, fingerprint);
      e->has_pending = true;
      return Result::Unconfirmed;
    }
    copy(e->trusted, fingerprint);
    e->has_trusted = true;
    ++version_;
    return Result::New;
  }
  // From now on the first identity `key` shows is not trusted until confirm() says so. A key that has a trusted fingerprint keeps it. False only
  // when memory ran out.
  [[nodiscard]] bool ask_first(StringView key) {
    kernel::ScopedRecursiveMutex lock(mutex_);
    Entry* e = find(key);
    if (e) {
      e->ask = true;
      return true;
    }
    Entry made(allocator_);
    if (!made.key.assign(key)) [[unlikely]] return false;
    made.ask = true;
    return entries_.push_back(util::move(made));
  }
  // The last identity the server showed that was not accepted (32 bytes to `fingerprint`); *changed says whether a different one is trusted.
  // False if there is none.
  // Takes ask_first() back: a server nobody has an answer about is trusted at its next visit again, as before ask_first(). The identity
  // that was waiting is dropped; one that is trusted stays.
  void stop_asking(StringView key) {
    kernel::ScopedRecursiveMutex lock(mutex_);
    for (uint64_t i = 0; i < entries_.count(); ++i)
      if (entries_[i].key.view().equals(key)) {
        entries_[i].ask = false;
        if (!entries_[i].has_trusted) entries_.remove_at(i);   // (nothing is known of it: as if it had never been asked about)
        return;
      }
  }
  bool pending(StringView key, uint8_t* fingerprint, bool* changed) const {
    kernel::ScopedRecursiveMutex lock(mutex_);
    const Entry* e = find(key);
    if (!e || !e->has_pending) return false;
    copy(fingerprint, e->pending);
    *changed = e->has_trusted;
    return true;
  }
  // The pending identity becomes the trusted one (in place of the one before, if there was one). False if nothing is pending.
  bool confirm(StringView key) {
    kernel::ScopedRecursiveMutex lock(mutex_);
    Entry* e = find(key);
    if (!e || !e->has_pending) return false;
    copy(e->trusted, e->pending);
    e->has_trusted = true;
    e->has_pending = false;
    ++version_;
    return true;
  }
  // Whether `key` has a trusted fingerprint; it is copied to `fingerprint` (32 bytes) unless that is null.
  bool known(StringView key, uint8_t* fingerprint) const {
    kernel::ScopedRecursiveMutex lock(mutex_);
    const Entry* e = find(key);
    if (!e || !e->has_trusted) return false;
    if (fingerprint) copy(fingerprint, e->trusted);
    return true;
  }
  // Makes `fingerprint` (32 bytes) the trusted one of `key`, as when the known hosts saved earlier are loaded; what was pending for the key is
  // dropped. False only when memory ran out.
  [[nodiscard]] bool restore(StringView key, const uint8_t* fingerprint) {
    kernel::ScopedRecursiveMutex lock(mutex_);
    Entry* e = find(key);
    if (!e) {
      Entry made(allocator_);
      if (!made.key.assign(key)) [[unlikely]] return false;
      copy(made.trusted, fingerprint);
      made.has_trusted = true;
      if (!entries_.push_back(util::move(made))) [[unlikely]] return false;
      ++version_;
      return true;
    }
    e->has_pending = false;
    if (e->has_trusted && same(e->trusted, fingerprint)) return true;
    copy(e->trusted, fingerprint);
    e->has_trusted = true;
    ++version_;
    return true;
  }
  // Forgets everything about `key` (the trusted fingerprint, the pending one, ask_first): the next visit is a first one (a user who knows the
  // server's key really changed says so).
  void forget(StringView key) {
    kernel::ScopedRecursiveMutex lock(mutex_);
    for (uint64_t i = 0; i < entries_.count(); ++i)
      if (entries_[i].key.view().equals(key)) {
        version_ += entries_[i].has_trusted;
        entries_.remove_at(i);
        return;
      }
  }
  // Calls f(StringView key, const uint8_t* fingerprint) for every trusted fingerprint (32 bytes each), with the lock held: `f` must not call
  // back into this object's changing functions.
  template <class F>
  void for_each_trusted(F&& f) const {
    kernel::ScopedRecursiveMutex lock(mutex_);
    for (const Entry& e : entries_.view())
      if (e.has_trusted) f(e.key.view(), static_cast<const uint8_t*>(e.trusted));
  }
  // Goes up whenever the set of trusted fingerprints changes (a first visit, confirm, restore, forget): a program that saves them compares
  // it with the value it saved at.
  uint64_t version() const {
    kernel::ScopedRecursiveMutex lock(mutex_);
    return version_;
  }

 private:
  struct Entry {
    explicit Entry(allocators::IAllocator& a) : key(a) {}
    String key;
    uint8_t trusted[kFingerprintSize] = {};
    uint8_t pending[kFingerprintSize] = {};
    bool has_trusted = false;
    bool has_pending = false;
    bool ask = false;           // the first identity waits for confirm()
  };
  Entry* find(StringView key) {
    for (Entry& e : entries_.view())
      if (e.key.view().equals(key)) return &e;
    return nullptr;
  }
  const Entry* find(StringView key) const {
    for (const Entry& e : entries_.view())
      if (e.key.view().equals(key)) return &e;
    return nullptr;
  }
  static void copy(uint8_t* to, const uint8_t* from) {
    for (uint32_t i = 0; i < kFingerprintSize; ++i) to[i] = from[i];
  }
  // (every byte is looked at, whatever the first difference)
  static bool same(const uint8_t* a, const uint8_t* b) {
    uint8_t diff = 0;
    for (uint32_t i = 0; i < kFingerprintSize; ++i) diff |= a[i] ^ b[i];
    return diff == 0;
  }
  allocators::IAllocator& allocator_;
  mutable kernel::RecursiveMutex mutex_;
  List<Entry> entries_;
  uint64_t version_ = 0;
};

}  // namespace network
