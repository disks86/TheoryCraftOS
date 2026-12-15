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

// What every part of the SQLite engine shares: the result codes of SQLite, the place where an error is noted, how big-endian numbers are read, and the memory
// that parse trees live in.
#pragma once
#include <new>
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Move.hpp"
#include "Utility/String.hpp"

namespace database::sqlite {

// SQLite's result codes (the low byte is the kind, the rest of an extended code says more).
enum class Code : uint16_t {
  Ok = 0, Error = 1, Internal = 2, Perm = 3, Abort = 4, Busy = 5, Locked = 6, NoMem = 7, ReadOnly = 8, Interrupt = 9, IoErr = 10, Corrupt = 11, NotFound = 12,
  Full = 13, CantOpen = 14, Protocol = 15, Schema = 17, TooBig = 18, Constraint = 19, Mismatch = 20, Misuse = 21, Auth = 23, Range = 25, NotADb = 26,
  BusySnapshot = 5 | (2 << 8),
  ConstraintCheck = 19 | (1 << 8), ConstraintForeignKey = 19 | (3 << 8), ConstraintNotNull = 19 | (5 << 8), ConstraintPrimaryKey = 19 | (6 << 8),
  ConstraintTrigger = 19 | (7 << 8), ConstraintUnique = 19 | (8 << 8), ConstraintRowid = 19 | (10 << 8), ConstraintDatatype = 19 | (12 << 8),
};
constexpr Code primary_code(Code code) { return static_cast<Code>(static_cast<uint16_t>(code) & 0xFF); }
const char* code_name(Code code);   // "SQLITE_CONSTRAINT_UNIQUE"
const char* code_text(Code code);   // "constraint failed"

// Passes everything on to another allocator and remembers whether it ever had no memory to give: what fails because of that can look like something else from afar (a
// page that could not be read), and an error of the engine then says what it was.
class NotingAllocator final : public allocators::IAllocator {
 public:
  explicit NotingAllocator(allocators::IAllocator& inner) : inner_(inner) {}
  void* allocate(uint64_t size) override { return note(inner_.allocate(size), size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return note(inner_.allocate_aligned(size, alignment), size); }
  void deallocate(void* p) override { inner_.deallocate(p); }
  bool failed() const { return failed_; }
  void forget() { failed_ = false; }

 private:
  void* note(void* p, uint64_t size) {
    if (!p && size) [[unlikely]] failed_ = true;
    return p;
  }
  allocators::IAllocator& inner_;
  bool failed_ = false;
};

// Where a failure is noted. The functions of the engine return false when they fail; whoever finds the reason writes it here first (the first reason stays). A
// false without a reason means that memory ran out.
class Fault {
 public:
  explicit Fault(allocators::IAllocator& allocator) : message_(allocator) {}

  // Notes the failure and returns false, so that a function can end with `return fault.set(...)`. The parts are texts and numbers, put one after the other.
  template <class... Parts>
  bool set(Code code, const Parts&... parts) {
    if (code_ != Code::Ok) return false;
    code_ = code;
    message_.clear();
    (void)(add(parts) && ...);
    return false;
  }
  bool set(Code code) { return set(code, StringView(code_text(code))); }
  bool corrupt() { return set(Code::Corrupt); }
  void clear() {
    code_ = Code::Ok;
    message_.clear();
  }
  bool any() const { return code_ != Code::Ok; }
  // Whether a failure noted since is one that only memory explains.
  Code code() const { return code_; }
  Code code_or_memory() const { return code_ == Code::Ok ? Code::NoMem : code_; }
  StringView message() const { return message_.view(); }

 private:
  bool add(StringView text) { return message_.append(text); }
  bool add(const char* text) { return message_.append(text); }
  bool add(const String& text) { return message_.append(text.view()); }
  bool add(int64_t value) { return message_.append_int(value); }
  bool add(uint64_t value) { return message_.append_uint(value); }
  bool add(int32_t value) { return message_.append_int(value); }
  bool add(uint32_t value) { return message_.append_uint(value); }

  Code code_ = Code::Ok;
  String message_;
};

// --- Numbers in the file: big-endian. Every access is checked by the view.
inline uint32_t get16(ConstByteView b, uint64_t at) { return (uint32_t{b[at]} << 8) | b[at + 1]; }
inline uint32_t get32(ConstByteView b, uint64_t at) {
  const ConstByteView v = b.subview(at, 4);
  return (uint32_t{v.data()[0]} << 24) | (uint32_t{v.data()[1]} << 16) | (uint32_t{v.data()[2]} << 8) | v.data()[3];
}
inline void put16(ByteView b, uint64_t at, uint32_t v) {
  b[at] = static_cast<uint8_t>(v >> 8);
  b[at + 1] = static_cast<uint8_t>(v);
}
inline void put32(ByteView b, uint64_t at, uint32_t v) {
  const ByteView d = b.subview(at, 4);
  d.data()[0] = static_cast<uint8_t>(v >> 24);
  d.data()[1] = static_cast<uint8_t>(v >> 16);
  d.data()[2] = static_cast<uint8_t>(v >> 8);
  d.data()[3] = static_cast<uint8_t>(v);
}

// A variable-length integer (1 to 9 bytes) at `at`: its length, or 0 when the bytes end before it does.
inline uint32_t get_varint(ConstByteView b, uint64_t at, uint64_t* out) {
  if (at >= b.size()) [[unlikely]] return 0;
  const ConstByteView v = b.subview(at);
  if (v.data()[0] < 0x80) {
    *out = v.data()[0];
    return 1;
  }
  uint64_t value = 0;
  const uint64_t limit = v.size() < 9 ? v.size() : 9;
  for (uint32_t i = 0; i < limit; ++i) {
    const uint8_t c = v.data()[i];
    if (i == 8) {
      *out = (value << 8) | c;
      return 9;
    }
    value = (value << 7) | (c & 0x7F);
    if (c < 0x80) {
      *out = value;
      return i + 1;
    }
  }
  return 0;
}
constexpr uint32_t kMaxVarint = 9;
constexpr uint32_t varint_size(uint64_t v) {
  uint32_t n = 1;
  while (n < 9 && (v >>= 7)) ++n;
  return n;
}
// Writes `v` at `at` and returns how many bytes it took.
inline uint32_t put_varint(ByteView b, uint64_t at, uint64_t v) {
  const uint32_t n = varint_size(v);
  const ByteView d = b.subview(at, n);
  if (n == 9) {
    d[8] = static_cast<uint8_t>(v);
    v >>= 8;
    for (uint32_t i = 8; i-- > 0; v >>= 7) d[i] = static_cast<uint8_t>(v | 0x80);
    return 9;
  }
  for (uint32_t i = n; i-- > 0; v >>= 7) d[i] = static_cast<uint8_t>((v & 0x7F) | (i == n - 1 ? 0 : 0x80));
  return n;
}

// How much of the thread's stack the engine may use. Statements nest (subqueries, triggers, expressions), and all of it is refused in good time instead of running
// over the end: every function that calls itself asks enough() first.
class StackLimit {
 public:
#if defined(__SANITIZE_ADDRESS__)
  static constexpr uint64_t kBytes = 5u << 20;   // (the sanitizer makes frames several times bigger)
#else
  static constexpr uint64_t kBytes = 1536u << 10;
#endif
  // Called where a statement enters the engine.
  void start() { base_ = here(); }
  bool enough() const {
    const uintptr_t now = here();
    return (base_ > now ? base_ - now : now - base_) < kBytes;
  }

 private:
  __attribute__((always_inline)) static uintptr_t here() { return reinterpret_cast<uintptr_t>(__builtin_frame_address(0)); }
  uintptr_t base_ = 0;
};

// Memory that is given out piece by piece and given back all at once: parse trees and the schema live in it. Only objects without a destructor may, since none is
// ever run.
class Arena {
 public:
  explicit Arena(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~Arena() { clear(); }
  Arena(const Arena&) = delete;
  Arena& operator=(const Arena&) = delete;

  allocators::IAllocator& allocator() const { return allocator_; }
  uint64_t bytes_used() const { return used_; }
  void clear() {
    while (last_) {
      Block* previous = last_->previous;
      allocator_.deallocate(last_);
      last_ = previous;
    }
    free_ = ByteView();
    used_ = 0;
  }
  // Zeroed memory aligned for anything, or an empty view.
  ByteView allocate(uint64_t bytes) {
    if (bytes > (uint64_t{1} << 40)) [[unlikely]] return ByteView();
    const uint64_t size = (bytes + 15) & ~uint64_t{15};
    if (size == 0) return ByteView();
    if (free_.size() < size && !grow(size)) [[unlikely]] return ByteView();
    const ByteView out = free_.first(size);
    free_ = free_.dropped(size);
    used_ += size;
    out.fill(0);
    return out.first(bytes);
  }
  // A new T, or nullptr.
  template <class T, class... Args>
  T* make(Args&&... args) {
    static_assert(__is_trivially_copyable(T), "an arena runs no destructors");
    static_assert(alignof(T) <= 16);
    const ByteView memory = allocate(sizeof(T));
    if (memory.empty()) [[unlikely]] return nullptr;
    return new (memory.data()) T{util::forward<Args>(args)...};
  }
  template <class T>
  ArrayView<T> make_array(uint64_t count) {
    static_assert(__is_trivially_copyable(T) && alignof(T) <= 16);
    if (count > (uint64_t{1} << 32)) [[unlikely]] return ArrayView<T>();
    const ByteView memory = allocate(count * sizeof(T));
    if (memory.empty()) return ArrayView<T>();
    T* first = reinterpret_cast<T*>(memory.data());   // (16-byte aligned, and big enough for `count` of them)
    for (uint64_t i = 0; i < count; ++i) new (first + i) T{};
    return ArrayView<T>(first, count);
  }
  // A copy of `text` that lives as long as the arena. False if memory ran out.
  bool copy(StringView text, StringView* out) {
    if (text.empty()) {
      *out = StringView("", 0);
      return true;
    }
    const ByteView memory = allocate(text.size());
    if (memory.empty()) [[unlikely]] return false;
    (void)memory.copy_from(text.bytes());
    *out = StringView(ConstByteView(memory));
    return true;
  }

 private:
  struct alignas(16) Block {
    Block* previous;
  };
  static constexpr uint64_t kBlockBytes = 16384 - sizeof(Block);
  bool grow(uint64_t size) {
    const uint64_t payload = size > kBlockBytes ? size : kBlockBytes;
    void* memory = allocator_.allocate(sizeof(Block) + payload);
    if (!memory) [[unlikely]] return false;
    last_ = new (memory) Block{last_};
    free_ = ByteView(reinterpret_cast<uint8_t*>(last_ + 1), payload);   // the rest of the block, right behind its head
    return true;
  }

  allocators::IAllocator& allocator_;
  Block* last_ = nullptr;
  ByteView free_;
  uint64_t used_ = 0;
};

// A growing array whose elements live in an Arena (what it outgrows is left there). Copies share the elements.
template <class T>
struct Vec {
  ArrayView<T> storage;
  uint32_t size = 0;

  uint32_t count() const { return size; }
  bool empty() const { return size == 0; }
  T& operator[](uint64_t i) const { return storage.first(size)[i]; }
  T* begin() const { return storage.data(); }
  T* end() const { return storage.data() + size; }
  ArrayView<T> view() const { return storage.first(size); }
  T& back() const { return storage[size - 1]; }
  [[nodiscard]] bool push(Arena& arena, const T& value) {
    if (size == storage.size()) {
      const ArrayView<T> bigger = arena.make_array<T>(size ? uint64_t{size} * 2 : 4);
      if (bigger.empty()) [[unlikely]] return false;
      for (uint32_t i = 0; i < size; ++i) bigger[i] = storage[i];
      storage = bigger;
    }
    storage[size++] = value;
    return true;
  }
  void remove_at(uint32_t index) {
    for (uint32_t i = index; i + 1 < size; ++i) storage[i] = storage[i + 1];
    --size;
  }
};

constexpr char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
constexpr char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; }
constexpr bool is_digit(char c) { return static_cast<uint8_t>(c - '0') < 10; }
constexpr bool is_space(char c) { return c == ' ' || static_cast<uint8_t>(c - 9) < 5; }   // blank, \t \n \v \f \r
constexpr int32_t hex_digit(char c) {
  if (static_cast<uint8_t>(c - '0') < 10) return c - '0';
  if (static_cast<uint8_t>(c - 'a') < 6) return c - 'a' + 10;
  if (static_cast<uint8_t>(c - 'A') < 6) return c - 'A' + 10;
  return -1;
}
// Names compare without regard to the case of ASCII letters.
inline bool same_name(StringView a, StringView b) { return a.equals_ignore_case(b); }

}  // namespace database::sqlite
