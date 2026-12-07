// TheoryCraftOS - a minimal UEFI x86_64 operating system.
// Copyright (C) 2026 Christopher Schaefer
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Affero General Public License as published
// by the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Affero General Public License for more details.
//
// You should have received a copy of the GNU Affero General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

// The C++ exceptions and run-time type information of msvcrt.dll as code of the Microsoft C++ ABI uses them: built by clang for
// x86_64-pc-windows-msvc and i686-pc-windows-msvc (tests/windows/msvc_cxxeh.sh), linked against msvcrt.dll alone, so a throw is
// _CxxThrowException, a try block's frame is __CxxFrameHandler3 (x64: from the unwind information; i386: an SEH frame at FS:[0]), typeid
// is __RTtypeid, dynamic_cast __RTDynamicCast, and the classes exception, bad_cast and bad_typeid are msvcrt's own. Prints Wine's test
// lines ("Test failed: ...") and a summary, and exits with the number of failures.

extern "C" {
int __cdecl printf(const char *format, ...);
int __cdecl strcmp(const char *a, const char *b);
void __cdecl exit(int code);
int __cdecl __uncaught_exception(void);
}

// msvcrt's classes, declared as Microsoft's headers do (vcruntime_typeinfo.h, the old <exception> of msvcrt)
class type_info {
 public:
  virtual ~type_info();
  int operator==(const type_info &other) const;
  int operator!=(const type_info &other) const;
  const char *name() const;
  const char *raw_name() const;
 private:
  void *data_;
  char decorated_name_[1];
};
namespace std { using ::type_info; }      // (as Microsoft's header has it: the compiler's typeid looks for std::type_info)
class exception {
 public:
  exception();
  exception(const char *const &message);
  exception(const exception &other);
  exception &operator=(const exception &other);
  virtual ~exception();
  virtual const char *what() const;
 private:
  const char *what_;
  int do_free_;
};
class bad_cast : public exception {
 public:
  bad_cast(const char *const &message);
  bad_cast(const bad_cast &other);
  virtual ~bad_cast();
};
class bad_typeid : public exception {
 public:
  bad_typeid(const char *const &message);
  bad_typeid(const bad_typeid &other);
  virtual ~bad_typeid();
};

// What the static part of Visual C++'s runtime library gives a program and msvcrt.dll does not: _fltused, and the virtual table that the type
// descriptors the compiler makes point to (only its address is used: type_info's functions are msvcrt's, and types are compared by name).
extern "C" int _fltused = 0;
extern "C" const void *const tcos_type_info_vftable[1] __asm__("??_7type_info@@6B@") = {nullptr};

static int g_tests, g_failures;
#define ok(cond, ...) do { ++g_tests; if (!(cond)) { ++g_failures; printf("msvc_cxxeh.cpp:%d: Test failed: ", __LINE__); printf(__VA_ARGS__); } } while (0)

static int g_constructed, g_copied, g_destroyed;
struct Tracked {
  int value;
  explicit Tracked(int v) : value(v) { ++g_constructed; }
  Tracked(const Tracked &o) : value(o.value) { ++g_copied; }
  ~Tracked() { ++g_destroyed; }
};
struct Base { virtual ~Base() {} int base_value = 1; };
struct Middle : Base { int middle_value = 2; };
struct Other { virtual ~Other() {} int other_value = 3; };
struct Derived : Middle, Other { int derived_value = 4; };
struct VirtualBase { virtual ~VirtualBase() {} int vb = 5; };
struct Left : virtual VirtualBase { int l = 6; };
struct Right : virtual VirtualBase { int r = 7; };
struct Diamond : Left, Right { int d = 8; };

static __attribute__((noinline)) void throw_int(int v) { throw v; }
static __attribute__((noinline)) void throw_tracked(int v) { Tracked local(100); throw Tracked(v); }
static __attribute__((noinline)) void throw_derived() { throw Derived(); }
static __attribute__((noinline)) void throw_exception(const char *m) { throw exception(m); }
// A copy of an exception's message in a buffer of 64 characters (NULL for none), made while the exception object still exists.
static const char *copy_text(char (&buffer)[64], const char *text) {
  if (!text) return nullptr;
  unsigned i = 0;
  for (; text[i] && i + 1 < sizeof(buffer); ++i) buffer[i] = text[i];
  buffer[i] = 0;
  return buffer;
}
static __attribute__((noinline)) void deep(int n) { Tracked t(n); if (n == 0) throw_int(77); deep(n - 1); }
static __attribute__((noinline)) Base *make(int kind) {
  static Derived d; static Middle m; static Diamond dia;
  return kind == 0 ? static_cast<Base *>(&d) : kind == 1 ? static_cast<Base *>(&m) : nullptr;
}
static __attribute__((noinline)) VirtualBase *make_diamond() { static Diamond dia; return static_cast<Left *>(&dia); }

static void test_basic() {
  int caught = 0;
  try { throw_int(42); } catch (int v) { caught = v; }
  ok(caught == 42, "catch (int): %d\n", caught);

  caught = 0;
  try { throw_int(5); } catch (long) { caught = -1; } catch (const int &v) { caught = v; }
  ok(caught == 5, "catch (const int &) after a handler of another type: %d\n", caught);

  caught = 0;
  try { throw 1.5; } catch (int) { caught = -1; } catch (...) { caught = 1; }
  ok(caught == 1, "catch (...): %d\n", caught);

  const char *text = nullptr;
  try { throw "text"; } catch (const char *t) { text = t; }
  ok(text && !strcmp(text, "text"), "catch (const char *)\n");
}

static void test_objects() {
  g_constructed = g_copied = g_destroyed = 0;
  int value = 0;
  try { throw_tracked(9); } catch (Tracked &t) { value = t.value; }
  ok(value == 9, "catch (Tracked &): %d\n", value);
  ok(g_constructed == 2, "constructed %d\n", g_constructed);
  ok(g_destroyed == g_constructed + g_copied, "constructed %d + copied %d, destroyed %d\n", g_constructed, g_copied, g_destroyed);

  g_constructed = g_copied = g_destroyed = 0;
  value = 0;
  try { throw_tracked(11); } catch (Tracked t) { value = t.value; }
  ok(value == 11, "catch (Tracked) by value: %d\n", value);
  ok(g_copied >= 1, "by value: copied %d\n", g_copied);
  ok(g_destroyed == g_constructed + g_copied, "by value: constructed %d + copied %d, destroyed %d\n", g_constructed, g_copied, g_destroyed);

  g_constructed = g_copied = g_destroyed = 0;
  value = 0;
  try { deep(5); } catch (int v) { value = v; }
  ok(value == 77, "through frames: %d\n", value);
  ok(g_constructed == 6 && g_destroyed == 6, "the locals of the frames unwound: constructed %d destroyed %d\n", g_constructed, g_destroyed);
}

static void test_hierarchy() {
  int caught = 0;
  try { throw_derived(); } catch (Other &o) { caught = o.other_value; }
  ok(caught == 3, "catch (Other &) of a Derived (the second base): %d\n", caught);
  caught = 0;
  try { throw_derived(); } catch (Base &b) { caught = b.base_value; }
  ok(caught == 1, "catch (Base &) of a Derived: %d\n", caught);
  caught = 0;
  try { throw_derived(); } catch (Derived *) { caught = -1; } catch (Middle &m) { caught = m.middle_value; }
  ok(caught == 2, "catch (Middle &): %d\n", caught);
  Derived d;
  caught = 0;
  try { throw &d; } catch (Other *o) { caught = o->other_value; }
  ok(caught == 3, "catch (Other *) of a Derived *: %d\n", caught);
}

static void test_rethrow() {
  int inner = 0, outer = 0, detected = 0;
  try {
    try { throw_int(8); } catch (int v) { inner = v; throw; }
  } catch (int v) { outer = v; }
  ok(inner == 8 && outer == 8, "throw; inner %d outer %d\n", inner, outer);

  g_constructed = g_copied = g_destroyed = 0;
  try {
    try { throw_tracked(3); } catch (Tracked &) { throw; }
  } catch (Tracked &t) { detected = t.value; }
  ok(detected == 3, "rethrown object: %d\n", detected);
  ok(g_destroyed == g_constructed + g_copied, "rethrown object destroyed once: constructed %d copied %d destroyed %d\n", g_constructed, g_copied, g_destroyed);

  int nested = 0;
  try {
    try { throw_int(1); } catch (int) { try { throw_int(2); } catch (int v) { nested = v; } throw; }
  } catch (int v) { nested = nested * 10 + v; }
  ok(nested == 21, "a throw caught inside a handler, then throw;: %d\n", nested);
}

static void test_msvcrt_exception() {
  // (the text is copied inside the handler: the exception object, and the copy of the message it owns, is destroyed when the handler ends)
  char text[64] = "";
  const char *what = nullptr;
  try { throw_exception("hello"); } catch (exception &e) { what = copy_text(text, e.what()); }
  ok(what && !strcmp(what, "hello"), "exception::what(): %s\n", what ? what : "(null)");
  int uncaught = -1;
  struct Probe { int *out; ~Probe() { *out = __uncaught_exception(); } };
  try { Probe p{&uncaught}; throw_int(1); } catch (int) {}
  ok(uncaught == 1, "__uncaught_exception during unwinding: %d\n", uncaught);
  ok(!__uncaught_exception(), "__uncaught_exception after the catch\n");
}

static void test_rtti() {
  Base *b = make(0);
  const type_info &ti = typeid(*b);
  ok(!strcmp(ti.name(), "struct Derived"), "typeid(*b).name(): %s\n", ti.name());
  ok(!strcmp(ti.raw_name(), ".?AUDerived@@"), "raw_name: %s\n", ti.raw_name());
  ok(ti == typeid(Derived), "typeid ==\n");
  ok(ti != typeid(Middle), "typeid !=\n");

  ok(dynamic_cast<Derived *>(b) != nullptr, "down cast\n");
  Other *o = dynamic_cast<Other *>(b);
  ok(o && o->other_value == 3, "cross cast\n");
  ok(dynamic_cast<void *>(o) == static_cast<void *>(static_cast<Derived *>(b)), "dynamic_cast<void *> (__RTCastToVoid)\n");
  ok(dynamic_cast<Derived *>(make(1)) == nullptr, "failed down cast\n");

  VirtualBase *vb = make_diamond();
  Right *r = dynamic_cast<Right *>(vb);
  ok(r && r->r == 7, "cast through a virtual base\n");

  char text[64] = "";
  const char *what = nullptr;
  try { Derived &dr = dynamic_cast<Derived &>(*make(1)); (void)dr; } catch (bad_cast &e) { what = copy_text(text, e.what()); }
  ok(what != nullptr, "a failed reference cast throws bad_cast\n");
  if (what) ok(!strcmp(what, "Bad dynamic_cast!"), "bad_cast::what(): %s\n", what);

  what = nullptr;
  try { Base *null = make(2); (void)typeid(*null); } catch (bad_typeid &e) { what = copy_text(text, e.what()); }
  ok(what != nullptr, "typeid of a null pointer throws bad_typeid\n");
  if (what) ok(!strcmp(what, "Attempted a typeid of NULL pointer!"), "bad_typeid::what(): %s\n", what);
}

int main() {
  test_basic();
  test_objects();
  test_hierarchy();
  test_rethrow();
  test_msvcrt_exception();
  test_rtti();
  printf("msvc_cxxeh: %d tests executed (0 marked as todo, 0 as flaky, %d failures), 0 skipped.\n", g_tests, g_failures);
  return g_failures;
}

extern "C" int mainCRTStartup() {
  exit(main());
  return 0;
}
