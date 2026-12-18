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

// The virtual machine: the heap (strings, objects, environments, with a generational mark-and-sweep collector: code that stores a reference into a cell
// calls barrier(), see collect() in Vm.cpp), the interpreter loop and the operations the
// built-in functions are written with. Errors are thrown as script values: functions that can throw return false and leave the exception in
// the VM (take_exception()); there are no C++ exceptions. A script is limited in the instructions it may run and the memory it may use, and stops
// with an error when it passes them (a page cannot hang or exhaust the browser).
#pragma once
#include "Script/Bytecode.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace script {

class VmJit;

enum class ErrorKind : uint8_t { Error, TypeError, RangeError, ReferenceError, SyntaxError };

// What a script can reach in the outside world.
class IHost {
 public:
  virtual void console(int level, StringView text) = 0;   // 0 log, 1 info, 2 warn, 3 error
  virtual void alert(StringView text) = 0;
  virtual void document_write(StringView text, bool newline) = 0;
  // True while scripts run whose document.write does nothing (those with "defer": there is no place in the page for it any more).
  virtual bool ignores_writes() const { return false; }
  virtual uint64_t now_ms() = 0;                          // milliseconds since 1970 (0 if there is no clock)
  virtual StringView location() = 0;                      // the address of the page
  virtual StringView title() = 0;
  virtual void set_title(StringView title) = 0;
  virtual StringView user_agent() = 0;
  // A function the engine called for the host (a timer, an event listener) threw `text` (Vm::taken_exception() and taken_site() say what and where):
  // true if the host has told the script of it now (HTML: the error is reported when its task ends, before the next task runs), false to have it in the
  // error text of the call.
  virtual bool report_uncaught(StringView text) { (void)text; return false; }

 protected:
  IHost() = default;
  ~IHost() = default;
};

class Vm {
 public:
  static constexpr uint32_t kStackValues = 65536, kMaxFrames = 2048;

  Vm(allocators::IAllocator& allocator, IHost* host);
  ~Vm();
  Vm(const Vm&) = delete;
  Vm& operator=(const Vm&) = delete;

  bool ok() const { return ok_; }
  allocators::IAllocator& allocator() { return allocator_; }
  IHost* host() { return host_; }

  // --- Limits
  void set_instruction_budget(uint64_t instructions) { budget_ = instructions; }
  void set_memory_limit(uint64_t bytes) { memory_limit_ = bytes; }
  uint64_t instructions_run() const { return instructions_; }
  void reset_instruction_count() { instructions_ = 0; }   // (each timer or event callback gets the whole budget)
  // Counts instructions run by native code (a WebAssembly interpreter) against the budget. False, with the script stopped, when it is spent.
  bool charge(uint64_t instructions) {
    if (!budget_) return true;
    instructions_ += instructions;
    if (instructions_ > budget_) {
      halt("the script ran too long");
      return false;
    }
    return true;
  }
  uint64_t heap_bytes() const { return heap_bytes_; }
  uint64_t collections() const { return collections_; }   // (how many times the collector has run, minor and major)
  uint64_t major_collections() const { return major_collections_; }
  // Before a reference is stored into a cell (a property, an element, a variable, a prototype ...) that is not new: an old cell is remembered, so that the next
  // minor collection finds the young cells it now points to. Every store into a cell that may be old must come after this (the stores the VM makes itself
  // do; natives and hosts that write JsObject fields or items directly call it). Stores into a cell made since the last collection need none.
  void barrier(Cell* cell) {
    if (cell && cell->gen == kGenOld) remember(cell);
  }
  // Tests: every minor collection checks that no old cell points to a young cell it did not mark (a store that missed barrier()) and stops the program with
  // the details if one does.
  static bool verify_generations;
  static void (*generation_error)(const char* what);   // (called with the details; null: the program stops)
  uint64_t memory_limit() const { return memory_limit_; }

  // --- The JIT (VmJit.hpp): on by default when the kernel has executable code memory. A point is compiled after `hot_threshold` visits (1 compiles at once, which is what
  // the tests use to make the compiled code run).
  void set_jit(bool enabled, uint32_t hot_threshold = 40);
  uint64_t jit_regions() const;   // regions compiled so far
  uint64_t jit_entries() const;   // times compiled code was entered

  // --- Running
  // Runs top-level code (a FunctionCode from the compiler) with `this` the global object. False if it threw (see take_exception()) or hit a limit.
  bool run(FunctionCode* code, Value* result);
  // Calls a function value.
  bool call(const Value& function, const Value& this_value, const Value* args, uint32_t argc, Value* result);
  bool construct(const Value& function, const Value* args, uint32_t argc, Value* result);
  // A sloppy function's arguments object shares its first parameters' variables: the elements are read from the function's environment. This copies them into
  // the items, for code that reads the items directly (slice.call(arguments), apply, spread).
  void refresh_arguments(JsObject* o) {
    if (o->env && o->okind == ObjKind::Array && o->position == kArgumentsMark) sync_arguments(o);
  }
  // Reflect.construct: `new function(...args)` whose new.target (and so the prototype of the object it makes) is `new_target`.
  bool construct_with(const Value& function, const Value* args, uint32_t argc, const Value& new_target, Value* result);
  // The pending exception as text ("TypeError: x is not a function"), and it is cleared.
  void take_exception(String* text);
  bool has_exception() const { return has_exception_; }
  // Throws: returns false, for natives to return.
  bool throw_error(ErrorKind kind, StringView message);
  bool throw_value(const Value& value);

  // --- Code the compiler made is kept here (its constants are roots of the collector).
  FunctionCode* new_code();

  // --- Scripts, and where an exception came from
  // A script the host runs: its address and whether its errors are muted (HTML: a classic script of another origin that was not CORS-same-origin). The id
  // goes into every function compiled while set_compile_script() names it, which is only while its text is compiled (never while code runs: a module that a
  // script imports is not that script's); text that a script compiles (eval, new Function) is that script's. 0 if memory ran out. The same address and
  // flag give back the same id.
  [[nodiscard]] uint32_t add_script(StringView url, bool muted);
  void set_compile_script(uint32_t id) { compile_script_ = id; }
  uint32_t compile_script() const { return compile_script_; }
  StringView script_url(uint32_t id) const { return id - 1 < script_urls_.count() ? script_urls_[id - 1].view() : StringView(); }
  bool script_muted(uint32_t id) const { return id - 1 < script_muted_.count() && script_muted_[id - 1] != 0; }
  // Where an exception was thrown: the script, line and column (from 1) of the innermost function of a script that was running. All 0 when it came from
  // the host's own code alone.
  struct ThrowSite {
    uint32_t script = 0, line = 0, column = 0;
  };
  // The place of the exception take_exception() last took (see taken_exception()).
  const ThrowSite& taken_site() const { return taken_site_; }
  // Says where the next exception the host reports came from, when it is not one the code threw (a syntax error of a script).
  void set_taken_site(const ThrowSite& site) { taken_site_ = site; }
  // Says where the pending exception came from, when that is not where the code was (a syntax error in a script the host runs).
  void set_thrown_site(const ThrowSite& site) { thrown_site_ = site; }
  // Where the innermost function of a script that is running is now (all 0: none is).
  [[nodiscard]] ThrowSite current_site() const;
  // Where `thrown` was thrown from, if it is what was thrown last (a script that caught it and hands it to the host: reportError, a prelude's catch). False
  // for anything else.
  [[nodiscard]] bool site_of(const Value& thrown, ThrowSite* site) const;

  // --- Strings and objects
  JsString* new_string(StringView text);
  // Strings as scripts see them: text in UTF-16 code units, raw bytes as bytes (see JsString::kind).
  uint8_t string_kind(JsString* s);
  uint32_t string_length(JsString* s) { return string_kind(s) ? s->units : 0; }
  const uint16_t* string_wide(JsString* s);   // the code units of a text string (null for ascii and binary, where the bytes are the characters)
  JsString* string_from_units(const uint16_t* units, uint32_t count);
  JsString* string_part(JsString* s, uint32_t from, uint32_t to);   // the characters from..to (clamped) as a string
  uint32_t string_unit_at(JsString* s, uint32_t index);
  uint64_t string_byte_of_unit(JsString* s, uint64_t unit);       // the byte offset of a character offset (for ascii and binary strings the same number)
  uint64_t string_unit_of_byte(JsString* s, uint64_t byte);       // and the other way round             // the character at index (< length)
  JsString* new_binary_string(StringView bytes);                    // raw bytes that scripts see as characters 0..255
  // A string of `length` zero bytes (the storage of an ArrayBuffer).
  JsString* new_bytes(uint32_t length);
  JsString* intern(StringView text);
  // The interned decimal text of an array index ("0", "17" ...); the small ones are kept, so a loop over an array-like does not hash a new key each time.
  JsString* index_key(uint32_t index);
  // A one-character string of an ASCII character (s.charAt(i), s[i]): kept, so a script that walks a string or builds one a character at a time does not make a
  // new string for each.
  JsString* ascii_char(uint8_t c);
  JsString* concat(JsString* a, JsString* b);
  JsObject* new_object(JsObject* proto);
  JsObject* new_plain() { return new_object(object_proto_); }
  JsObject* new_array(uint32_t capacity = 0);
  JsObject* new_native(NativeFn fn, StringView name, uint32_t arity);
  JsObject* new_function(FunctionCode* code, Env* env, const Value& this_value);
  JsObject* new_error(ErrorKind kind, StringView message);
  // An object whose properties `host` answers for; `data` is its (the host's) own pointer.
  JsObject* new_host_object(JsObject* proto, const HostClass* host, void* data);
  Env* new_env(uint32_t slots, Env* parent);

  // --- Properties. get() and friends accept any base value (primitives use their prototypes); null and undefined throw.
  bool get(const Value& base, JsString* key, Value* out);
  bool get_member(const Value& base, const Value& key, Value* out);
  bool put(const Value& base, JsString* key, const Value& value) { return put_ex(base, key, value, false); }
  bool put_member(const Value& base, const Value& key, const Value& value) { return put_member_ex(base, key, value, false); }
  // The same; in strict mode code a write that does not happen (read-only, no setter, not extensible) throws a TypeError.
  bool put_ex(const Value& base, JsString* key, const Value& value, bool strict);
  bool put_member_ex(const Value& base, const Value& key, const Value& value, bool strict);
  // True if the script function that is running (the one that called the native) is the host's own.
  bool in_library_code() const { return frames_.count() > 0 && frames_[frames_.count() - 1].code->library; }
  bool get_named(const Value& base, StringView name, Value* out) { return get(base, intern(name), out); }
  // The host's own names (see internals()): a literal "__name" asked of the global object is looked up in the internals instead. A name that is not a
  // literal (one a page could have chosen: an id, an attribute) is never redirected.
  template <uint64_t N>
  bool get_named(const Value& base, const char (&name)[N], Value* out) {
    const StringView n(name, N - 1);
    return get(base.is_object() && base.as_object() == global_ && is_internal_name(n) ? Value::make_object(internals_) : base, key(n), out);
  }
  // Property of an object itself (no prototype chain): false if it has none.
  bool get_own(JsObject* object, JsString* key, Value* out);
  bool has_property(JsObject* object, JsString* key);
  bool delete_property(JsObject* object, JsString* key);
  // Changes the flag bits in `mask` of an own property to those in `bits` (the property keeps its other flags).
  void set_property_flags(JsObject* object, JsString* key, uint8_t bits, uint8_t mask);
  // Sets a property directly (replacing one that is there), with the given flags.
  void define(JsObject* object, JsString* key, const Value& value, uint8_t flags = kDefaultFlags);
  // define() without plain(): for the host's own tables of hidden keys (the table of them), which no script reaches.
  void define_kept(JsObject* object, JsString* key, const Value& value, uint8_t flags = kDefaultFlags);
  // A property with a getter and / or a setter (undefined: leave that part as it is). `flags` may carry kEnumerable.
  void define_accessor(JsObject* object, JsString* key, const Value& getter, const Value& setter, uint8_t flags = kEnumerable);
  void define_named(JsObject* object, StringView name, const Value& value, uint8_t flags = kDefaultFlags) { define(object, intern(name), value, flags); }
  void define_native(JsObject* object, StringView name, NativeFn fn, uint32_t arity);
  template <uint64_t N>
  void define_named(JsObject* object, const char (&name)[N], const Value& value, uint8_t flags = kDefaultFlags) {
    define(host_object(object, StringView(name, N - 1)), key(StringView(name, N - 1)), value, flags);
  }
  template <uint64_t N>
  void define_native(JsObject* object, const char (&name)[N], NativeFn fn, uint32_t arity) {
    const StringView n(name, N - 1);
    define_native_as(host_object(object, n), key(n), n, fn, arity);
  }
  void define_native_as(JsObject* object, JsString* key, StringView name, NativeFn fn, uint32_t arity);
  // The host's internals: the natives and hooks its own library (the preludes, the standard library in script) is written with, the state it keeps, and
  // the helpers the parser calls in the code it writes (classes, templates, destructuring, modules). They are not on the global object, so a page cannot
  // reach them by any name (typeof, in, getOwnPropertyNames, globalThis[...]): only code compiled as library code, and the calls the parser makes itself,
  // read and write them (GetGlobal / SetGlobal / TypeofGlobal / DeclareGlobal with b == kInternalName). Names: "__x", not ending in "__" (those are
  // the page's own: __proto__, __defineGetter__ ...).
  JsObject* internals() { return internals_; }
  static bool is_internal_name(StringView n) { return n.size() > 2 && n[0] == '_' && n[1] == '_' && !(n.size() >= 4 && n[n.size() - 1] == '_' && n[n.size() - 2] == '_'); }
  // The object a literal name is defined on from C++: the internals for an internal name asked of the global object.
  JsObject* host_object(JsObject* object, StringView name) { return object == global_ && is_internal_name(name) ? internals_ : object; }
  static constexpr uint8_t kInternalName = 1;
  // A function or value the host asks for by a name it was given (a hook, a timer task): an internal name in the internals, any other on the global object.
  bool get_host_value(StringView name, Value* out) {
    if (is_internal_name(name)) {
      JsString* hidden = find_hidden_key(name);
      if (!hidden) return false;   // (nothing has ever been kept under it)
      return get_own(internals_, hidden, out);
    }
    return get(Value::make_object(global_), intern(name), out);
  }
  // The hidden key (JsString::hidden) of an internal name: one cell for each name, kept for the life of the VM. The library's code is compiled with these
  // for its "__name" properties and literals (Compiler::constant_string), and the host's C++ asks for them through key() with a literal name. The names
  // are the library's own and few; a name a page chose is never made into one.
  JsString* hidden_key(StringView name);
  JsString* find_hidden_key(StringView name);   // (null: none was made)
  const JsObject* hidden_keys() const { return hidden_keys_; }   // (their names are its keys: for tests that look for them where they must not be)
  // A hidden key that is not kept by name: its holder keeps it (a WeakMap's entries on the objects that are its keys).
  JsString* fresh_hidden_key(StringView text);
  // The key of a name the host's C++ spells out: the hidden key of an internal name, the interned name otherwise.
  JsString* key(StringView name) { return is_internal_name(name) ? hidden_key(name) : intern(name); }
  // Is a page's script running (not the library, not the host between scripts)? Its hands turn a hidden key into the public key of its text.
  bool in_page_code() const { return frames_.count() > 0 && !frames_[frames_.count() - 1].code->library; }
  // A value leaving the library's hands: a hidden key becomes the ordinary string of its text. A hidden key lives only in the library's own frames, its
  // constants and the hidden slots of objects: everything that stores a value where a page could read it (a property under an ordinary key, an array
  // element) and everything that hands one to page code (arguments, `this`, a return, a native's result, a caught exception, a resumed coroutine) passes it
  // through here, so no page ever holds one, and a page's own "__x" is never a library's slot (see JsString::hidden).
  Value plain(const Value& v) { return v.is_string() && v.as_string()->hidden ? Value::make_string(intern(v.as_string()->view())) : v; }
  // Direct eval: the instruction before the Call of `eval(...)` leaves here where it was called from, and the eval function takes it (take_pending_eval).
  struct PendingEval {
    FunctionCode* code = nullptr;
    uint32_t index = 0;
    Env* env = nullptr;
    Value this_value;
  };
  void set_eval_function(JsObject* f) { eval_function_ = f; }
  bool take_pending_eval(PendingEval* out) {
    if (!pending_eval_.code) return false;
    *out = pending_eval_;
    pending_eval_ = PendingEval();
    return true;
  }
  bool array_push(JsObject* array, const Value& value);
  // A bound function's arguments are kept in its items.
  bool array_push_bound(JsObject* bound, const Value& value);
  // The operators the built-ins share with the interpreter (Opc::Add ... Opc::InstanceOf).
  bool binary_op_public(Opc op, const Value& a, const Value& b, Value* out) { return binary_op(op, a, b, out); }
  JsObject* error_proto_of(int kind) { return error_protos_[kind]; }
  bool array_set_length(JsObject* array, uint32_t length);
  // The own enumerable property names of an object (array indices first), as strings in a new array.
  JsObject* own_keys(JsObject* object);
  // Appends the values an iterable gives to `array`, at most `max` of them (negative: all). False if it is not iterable or an iterator threw.
  bool iterate_into(JsObject* array, const Value& iterable, int64_t max);
  // Every own property name (also the ones that are not enumerable), and the value and attributes of one own property (a getter / setter is not called).
  JsObject* own_names(JsObject* object);
  bool own_property(JsObject* object, JsString* key, Value* value, uint8_t* flags);
  // A mark the collections keep on an object itself (the identity Map and Set know it by, the entries of the weak collections): an own property outside
  // the object model - not inherited by the objects it is the prototype of, not seen by a proxy's traps, there on a frozen object too.
  // Does this script function get a `prototype` of its own when it is first asked for one? (Not an arrow, not an async function.)
  bool makes_prototype(const JsObject* function) const;
  bool mark_get(JsObject* object, JsString* key, Value* out);   // false: the object has no such mark
  void mark_set(JsObject* object, JsString* key, const Value& value);
  bool mark_remove(JsObject* object, JsString* key);
  static bool callable_object(const JsObject* o) {
    for (int depth = 0; o && depth < 16; ++depth) {
      if (o->okind == ObjKind::Function || o->okind == ObjKind::Native || o->okind == ObjKind::Bound) return true;
      if (o->okind != ObjKind::Proxy) return false;
      o = o->target;   // (a proxy can be called when what it stands for can)
    }
    return false;
  }
  static bool is_callable(const Value& v) { return v.is_object() && callable_object(v.as_object()); }
  // Proxy: new Proxy(target, handler). The traps (get, set, has, deleteProperty, ownKeys, apply, construct) are asked; what has none goes to the target.
  JsObject* new_proxy(JsObject* target, const Value& handler);
  // BigInt: arbitrary precision integers, objects of kind BigInt (see Stdlib.cpp for the arithmetic; the operators call it).
  static bool is_bigint(const Value& v) { return v.is_object() && v.as_object()->okind == ObjKind::BigInt; }
  JsObject* new_bigint(bool negative, StringView digits);
  bool bigint_parts(const Value& v, bool* negative, StringView* digits);
  static void revoke_proxy(JsObject* proxy) { proxy->target = nullptr; }

  // --- Conversions
  bool to_primitive(const Value& v, bool prefer_string, Value* out);
  // hint: 0 default (the + operator, ==), 1 string, 2 number; an object's [Symbol.toPrimitive] is asked first
  bool to_primitive_hint(const Value& v, int hint, Value* out);
  bool to_string(const Value& v, JsString** out);
  bool to_number(const Value& v, double* out);
  static bool to_boolean(const Value& v);
  bool to_int32(const Value& v, int32_t* out);
  bool to_property_key(const Value& v, JsString** out);
  bool strict_equals(const Value& a, const Value& b);
  bool loose_equals(const Value& a, const Value& b);
  StringView type_of(const Value& v);
  // The text of a value for messages and console.log: never throws (objects show as [object Object], arrays as their elements).
  void describe(const Value& v, String* out, uint32_t depth = 0);

  // --- Well-known objects
  JsObject* global() { return global_; }
  JsObject* object_proto() { return object_proto_; }
  JsObject* array_proto() { return array_proto_; }
  JsObject* function_proto() { return function_proto_; }
  JsObject* string_proto() { return string_proto_; }
  JsObject* number_proto() { return number_proto_; }
  JsObject* boolean_proto() { return boolean_proto_; }
  JsObject* symbol_proto() { return symbol_proto_; }
  // The prototypes of generator, async and async generator functions (GeneratorFunction.prototype ...): [0] [1] [2].
  JsObject* function_kind_proto(int kind) { return function_kind_protos_[kind]; }
  // The wrapper object of a primitive (new String('a'), Object(1), a sloppy function's `this`), and the primitive of a wrapper (any other value is itself).
  JsObject* box(const Value& primitive);
  static Value primitive_of(const Value& v) { return v.is_object() && v.as_object()->okind == ObjKind::Primitive ? v.as_object()->bound_this : v; }
  // Turns the fresh object `new String(...)` made into the wrapper of `primitive` (when `self` is such an object); false for a plain call.
  bool become_wrapper(const Value& self, JsObject* proto, const Value& primitive);
  static bool is_symbol(const Value& v) { return v.tag == Tag::String && v.as_string()->symbol; }
  // A property's state as the language describes it (the fields a descriptor object has).
  struct PropDesc {
    bool has_value = false, has_writable = false, has_get = false, has_set = false, has_enumerable = false, has_configurable = false;
    Value value, getter, setter;
    bool writable = false, enumerable = false, configurable = false;
    bool accessor() const { return has_get || has_set; }
    bool data() const { return has_value || has_writable; }
  };
  bool to_descriptor(const Value& v, PropDesc* out);
  Value descriptor_to_object(const PropDesc& d);
  bool compatible_descriptor(bool extensible, const PropDesc& desc, bool has_current, const PropDesc& current);
  // The object operations that a proxy can intercept, for ordinary objects and proxies alike.
  bool get_own_descriptor(JsObject* o, JsString* key, bool* present, PropDesc* out);
  bool is_extensible_op(JsObject* o, bool* out);
  bool get_prototype_op(JsObject* o, JsObject** out);
  bool proxy_get_own_property(JsObject* proxy, JsString* key, bool* present, PropDesc* out);
  bool proxy_define_property(JsObject* proxy, JsString* key, const PropDesc& desc, bool* ok, JsObject** forward);
  bool proxy_get_prototype(JsObject* proxy, JsObject** out);
  bool proxy_set_prototype(JsObject* proxy, JsObject* proto, bool* ok, JsObject** forward);
  bool proxy_is_extensible(JsObject* proxy, bool* out);
  bool proxy_prevent_extensions(JsObject* proxy, bool* ok, JsObject** forward);
  // A new symbol (not interned: it is its own property key). The well-known ones are interned "@@iterator" and the like, flagged by the builtins.
  JsString* new_symbol(const Value& description);
  // The own property keys that are symbols (enumerable or not).
  JsObject* own_symbols(JsObject* o);
  // "Symbol(description)"
  JsString* symbol_descriptive_string(JsString* symbol);
  JsObject* error_proto() { return error_proto_; }
  JsString* empty_string() { return empty_; }
  JsString* length_name() { return length_; }
  JsString* prototype_name() { return prototype_; }
  JsString* name_name() { return name_; }
  JsString* message_name() { return message_; }

  // --- Timers (setTimeout, setInterval, requestAnimationFrame): each is an entry [function, due time, id, interval or -1, arguments...] in an array on the
  // global object, which Engine runs. Times are in milliseconds of clock_ms(). Returns the id (0 if it could not be made).
  double add_timer(const Value& function, double delay_ms, double interval_ms, const Value* args, uint32_t argc);
  void clear_timer(double id);
  // The time scripts see: the host's clock plus what the engine has skipped over while running timers ahead of their time.
  double clock_ms() { return (host_ ? static_cast<double>(host_->now_ms()) : 0.0) + skew_ms_; }
  void set_skew(double skew_ms) { skew_ms_ = skew_ms; }
  double skew() const { return skew_ms_; }

  // --- Promises and microtasks. A promise settles once; what is attached to it with promise_then() runs as a microtask. Microtasks run when the outermost
  // call into the VM (run(), call()) has finished, before control goes back to the host - that is when `await` continues and `then` callbacks run.
  JsObject* promise_proto() { return promise_proto_; }
  JsObject* new_promise();
  static bool is_promise(const Value& v) { return v.is_object() && v.as_object()->okind == ObjKind::Promise; }
  // The state of a promise: 0 pending, 1 fulfilled, 2 rejected; `value` gets the result or the reason.
  static uint32_t promise_state(const JsObject* p) { return p->position & kPromiseState; }
  static Value promise_value(const JsObject* p) { return p->bound_this; }
  // Resolves it with a value (a promise or a thenable is followed), fulfils it or rejects it. Does nothing if it has settled.
  void promise_resolve(JsObject* promise, const Value& value);
  void promise_fulfill(JsObject* promise, const Value& value);
  void promise_reject(JsObject* promise, const Value& reason);
  // Attaches callbacks (functions, or undefined to pass the result on); `derived` (may be null) is settled with what they return.
  void promise_then(JsObject* promise, const Value& on_fulfilled, const Value& on_rejected, JsObject* derived);
  // A promise already resolved with `value` (`value` itself if it is a promise).
  JsObject* promise_resolved(const Value& value);
  // The `resolve` / `reject` function of a promise; `shared` is a plain object that the pair of them share (once one has been called, the other does nothing).
  JsObject* resolving_function(JsObject* promise, JsObject* shared, bool reject);
  void set_extra_root(const Value& v) { extra_root_ = v; }
  // The value of the exception take_exception() last turned into text (what a script threw), for the error event that tells of it; undefined when a script
  // was stopped instead. forget_taken_exception() lets go of it.
  const Value& taken_exception() const { return taken_exception_; }
  void forget_taken_exception() { taken_exception_ = Value(); }
  // Takes the pending exception as a value (and clears it).
  void take_exception_value(Value* out) {
    *out = exception_;
    has_exception_ = false;
    exception_ = Value();
  }
  // Runs `function` (no arguments) after the current script.
  void enqueue_microtask(const Value& function);
  // Runs the queued microtasks now (what the outermost call does by itself).
  void run_microtasks();
  bool microtasks_pending() const { return micro_ && micro_head_ < micro_->length; }
  // A native function that keeps values of its own: they are in current_native()->items while it runs (read them before calling anything else).
  JsObject* new_native_with(NativeFn fn, StringView name, uint32_t arity, const Value* data, uint32_t count);
  JsObject* current_native() { return current_native_; }

  // --- For the host that installs objects: a pointer of its own, an own property (no host callbacks, no prototype chain) and a hold on the collector (the
  // collector does not run while anything holds it: for C++ code that keeps script values in its own variables across calls into scripts).
  void set_user(void* user) { user_ = user; }
  void* user() const { return user_; }
  // A second pointer for a part of the host that has state of its own (the WebAssembly store) next to the one `user` holds.
  void set_extension(void* extension) { extension_ = extension; }
  void* extension() const { return extension_; }
  bool get_plain(JsObject* object, JsString* key, Value* out);
  void hold_collector() { ++gc_hold_; }
  void release_collector() { if (gc_hold_ > 0) --gc_hold_; }
  // A built-in that only passes the call on (Function.prototype.call/apply, Reflect.construct) keeps no script value in a variable of its own: its arguments are on the
  // VM stack. While one is on the way the collector may still run in the script it calls (transpiled code runs almost entirely below such calls).
  class PassThrough {
   public:
    explicit PassThrough(Vm& vm, bool active = true) : vm_(vm), active_(active) { if (active_) ++vm_.pass_depth_; }
    ~PassThrough() { if (active_) --vm_.pass_depth_; }
    PassThrough(const PassThrough&) = delete;
    PassThrough& operator=(const PassThrough&) = delete;
   private:
    Vm& vm_;
    bool active_;
  };

  // --- Called by the built-ins
  void collect();   // (only safe at the top level of the interpreter: the VM does this itself)
  // The host's own scripts have run, and what they made is here to stay: frees what they left behind, and the memory kept for new cells with it. Between scripts only.
  void settle();
  uint32_t random_next();
  // Stops the script: the next instruction ends it with this message.
  void halt(StringView reason);
  // After a script was stopped (limits) or threw: clears the stack so that the next script can run.
  void recover();
  // The next function frame is a parent constructor called by super(...) (see new.target).
  void mark_super_call() { super_pending_ = true; }
  // The host can ask for a call of `hook` as soon as the native function (or host property write) that is running has returned: request_epilogue().
  void set_epilogue(void (*hook)(void*), void* user) {
    epilogue_ = hook;
    epilogue_user_ = user;
  }
  void request_epilogue() { epilogue_pending_ = true; }
  // Weak references for the host: `hook` is called by every collection once it knows what is alive and before anything is freed. In it dying(cell) says whether
  // a cell the host knows of (without keeping it alive) is about to be freed, so that the host can forget it. The hook must not touch the heap.
  void set_sweep_hook(void (*hook)(void*), void* user) {
    sweep_hook_ = hook;
    sweep_user_ = user;
  }
  bool dying(const Cell* cell) const { return !cell->marked && (!minor_ || cell->gen == kGenYoung); }
  // Lets the host make the object `new` starts with (a custom element class makes a document node): given the prototype, an object or nullptr for the usual one.
  void set_construct_hook(JsObject* (*hook)(void* user, JsObject* proto), void* user) {
    construct_hook_ = hook;
    construct_user_ = user;
  }
  // generator.next(value) / .throw(error) / .return(value): the object { value, done }. False if the generator threw.
  bool generator_resume(const Value& generator, int mode, const Value& input, Value* result);
  static bool is_generator_object(const Value& v);
  // The exception that carries a generator's return() out through its finally blocks.
  bool is_generator_return(const Value& v);
  bool halted() const { return halted_; }

 private:
  friend bool install_builtins(Vm& vm);
  friend class VmJit;
  struct Frame {
    FunctionCode* code;
    uint32_t pc;
    Env* env;
    Value this_value;
    JsObject* callee;
    uint32_t base;           // the stack slot the callee was in; the result replaces everything from here
    uint32_t handlers;       // how many handlers there were when the call started
    bool construct;
    bool via_super;          // the frame is a parent class constructor that super(...) called: new.target is the class of `this`
    Value construct_this;
    Value new_target;        // set by Reflect.construct; otherwise new.target of a construct frame is the callee
    JsObject* coroutine;     // the async function this frame is running (its state is saved here at an `await`)
  };
  struct Handler {
    uint32_t pc;
    uint32_t stack;
    uint32_t frame;
    Env* env;
  };

  // heap
  void* alloc_cell(uint64_t size);
  void link(Cell* cell, uint64_t size);
  void account_bytes(uint64_t size);   // `size` more bytes are held (a collection is wanted when there are many)
  void account_growth(Cell* cell, uint64_t bytes);
  JsString* concat_shared(JsString* a, JsString* b, uint32_t total);
  void remember(Cell* cell);
  void mark(Cell* cell);
  void mark_value(const Value& v);
  void mark_object(JsObject* o);
  template <class F>
  void for_each_reference(Cell* cell, F&& each);
  void mark_roots();
  void trace();
  void collect_minor();
  void collect_major();
  void verify_minor_marks();
  void sweep_young();
  void free_cell(Cell* cell);
  void prune_intern_table();
  void prune_young_interned();
  void intern_remove(JsString* s);
  void rebuild_intern_table();
  uint64_t nursery_bytes() const;
  void* pool_allocate(uint64_t size);
  void pool_free(void* block, uint64_t size);
  void pool_trim(uint64_t keep);
  void grow_props(JsObject* o);
  void trim_props(JsObject* o);
  void index_rebuild(JsObject* o);
  int64_t find_prop(JsObject* o, JsString* key) const;
  void push_property_keys(JsObject* names, JsObject* o, bool enumerable);
  uint32_t symbol_counter_ = 0;
  void sync_arguments(JsObject* o);
  Env* mapped_env(JsObject* o, uint32_t index) const;   // the environment whose slot `index` of arguments object `o` is, or null
  JsObject* function_kind_protos_[3] = {};
  Value new_target_override_;   // for the next construct call (see construct_with)
  Value pending_frame_new_target_;   // ... on its way to the frame
  bool array_index(const Value& key, uint32_t* index) const;
  static bool canonical_index(StringView s, uint32_t* index);
  bool ensure_items(JsObject* o, uint32_t capacity);

  // running
  bool execute(uint32_t entry_depth);
  bool call_value(const Value& function, const Value& this_value, const Value* args, uint32_t argc, Value* result, bool construct);
  bool push_frame(JsObject* function, const Value& this_value, const Value* args, uint32_t argc, uint32_t base, bool construct, const Value& construct_this);
  bool unwind(uint32_t entry_depth);
  bool binary_op(Opc op, const Value& a, const Value& b, Value* out);
  bool compare(const Value& a, const Value& b, bool* less, bool* undefined);
  bool instance_of(const Value& v, const Value& ctor, bool* out);
  bool has_in(const Value& key, const Value& object, bool* out);
  bool make_iterator(const Value& v, bool for_in, Value* out);
  bool iterator_next(JsObject* it, Value* out);
  // Leaves an iteration early: calls the iterator's return() if it has one. `silent`: an exception from it is dropped (another one is already on its way).
  bool iterator_close(JsObject* it, bool silent);
  bool throw_uninitialized(FunctionCode* code, uint16_t mark);   // ReferenceError for a let / const read or written in its temporal dead zone
  bool spread_into(JsObject* array, const Value& iterable);
  bool has_global(JsString* name);
  bool lookup_global(JsString* name, Value* out);
  bool lookup_internal(JsString* name, Value* out);   // (see internals())
  bool push(const Value& v);
  // async functions
  struct Coroutine;
  Coroutine* coroutine_of(JsObject* co) const;
  bool start_async(JsObject* function, const Value& this_value, const Value* args, uint32_t argc, uint32_t base, Value* result);
  bool run_coroutine(JsObject* co, bool start, bool throwing, const Value& input);
  bool start_generator(JsObject* function, const Value& this_value, const Value* args, uint32_t argc, Value* result);
  // Runs a generator up to its next yield (mode 0 next, 1 throw; 2 return ends it): false if it threw.
  bool run_generator(JsObject* co, bool start, int mode, const Value& input, Value* value, bool* done);
  void async_wait(JsObject* co, const Value& awaited);
  // promises
  void promise_settle(JsObject* promise, uint32_t state, const Value& value);
  void promise_job(const Value& handler, const Value& argument, const Value& derived, uint32_t kind);
  void enqueue_job(const Value& handler, const Value& argument, const Value& derived, uint32_t kind);
  void report_rejections();
  void checkpoint();

  allocators::IAllocator& allocator_;
  IHost* host_;
  bool ok_ = false;
  // heap
  // Two generations: cells_ (old: survived a collection) and young_ (made since the last one). A minor collection marks from the roots and the remembered
  // cells, frees the young cells it did not reach and makes the rest old; a major one marks and sweeps everything. gc_threshold_ is the heap size that asks
  // for a major collection, nursery_bytes_ the young bytes that ask for a minor one.
  Cell* cells_ = nullptr;
  Cell* young_ = nullptr;
  List<Cell*> remembered_;
  uint64_t heap_bytes_ = 0, gc_threshold_ = 4u << 20, memory_limit_ = 96u << 20;
  uint64_t old_bytes_ = 0, young_bytes_ = 0;
  bool minor_ = false;          // (a minor collection is marking: old cells are not looked into)
  bool major_wanted_ = false;
  bool remember_overflow_ = false;   // (the remembered list could not grow: the next collection is a major one)
  uint64_t collections_ = 0, major_collections_ = 0;
  uint64_t marked_bytes_ = 0;   // (collect: the bytes of the cells marked so far)
  JsString** interned_ = nullptr;
  static constexpr uint32_t kIndexKeys = 4096;
  JsString* index_keys_[kIndexKeys] = {};   // (index_key: roots, so they stay interned)
  JsString* ascii_chars_[128] = {};        // (ascii_char: the same)
  uint32_t interned_cap_ = 0, interned_count_ = 0;
  bool intern_rebuild_wanted_ = false;
  List<JsString*> young_interned_;   // (interned since the last collection: the only ones a minor collection can free)
  bool young_interned_lost_ = false;
  // Small blocks the collector freed (cells, property lists, elements, indexes), kept by size class (16-byte steps up to kPoolLargest) for the next
  // allocations: a big page makes and drops millions of objects, and giving each back to the system allocator and asking for it again cost as much as
  // the collection itself. At most a nursery's worth is kept; a major collection gives most of it back.
  static constexpr uint32_t kPoolLargest = 512, kPoolClasses = kPoolLargest / 16;
  struct PoolBlock {
    PoolBlock* next;
  };
  PoolBlock* pool_[kPoolClasses] = {};
  uint64_t pool_bytes_ = 0;
  List<Cell*> gray_;
  List<FunctionCode*> codes_;
  PendingEval pending_eval_;
  JsObject* eval_function_ = nullptr;   // the real eval (a call of anything else is not a direct eval)
  bool halted_ = false, gc_wanted_ = false;
  Value receiver_;                       // the object a property is being read from, while get() looks for it (what a getter sees as `this`)
  bool has_receiver_ = false, getter_failed_ = false;
  bool super_pending_ = false;
  void (*epilogue_)(void*) = nullptr;
  void* epilogue_user_ = nullptr;
  bool epilogue_pending_ = false, in_epilogue_ = false;
  void run_epilogue();
  template <class F>
  void keeping(Value* v, F&& run);
  JsObject* (*construct_hook_)(void*, JsObject*) = nullptr;
  void* construct_user_ = nullptr;
  JsObject* new_instance(JsObject* proto);
  bool accessor_value(const Value& pair, Value* out);
  bool bigint_operation(const char* op, const Value& a, const Value& b, Value* out);
  bool proxy_parts(JsObject* proxy, const char* operation, JsObject** target, Value* handler);
  bool proxy_trap(JsObject* proxy, const char* name, JsObject** target, Value* handler, Value* trap);
  bool proxy_get(JsObject* proxy, JsString* key, const Value& receiver, Value* out);
  bool proxy_set(JsObject* proxy, JsString* key, const Value& value, const Value& receiver, bool strict);
  bool proxy_fail(const char* trap, const char* what, JsString* key);
  bool ordinary_descriptor(JsObject* o, JsString* key, PropDesc* out);
  bool get_with_receiver(const Value& base, JsString* key, const Value& receiver, Value* out);
  bool proxy_has(JsObject* proxy, JsString* key, bool* out);
  bool proxy_delete(JsObject* proxy, JsString* key, bool* out);
  JsObject* proxy_keys(JsObject* proxy, int mode);
  bool proxy_call(JsObject* proxy, const Value& this_value, const Value* args, uint32_t argc, Value* result, bool construct);
  bool call_setter(const Value& pair, const Value& receiver, const Value& value);
  String halt_reason_;
  // roots
  Value* stack_ = nullptr;
  uint32_t sp_ = 0;
  List<Frame> frames_;
  List<Handler> handlers_;
  Value exception_, taken_exception_;
  bool has_exception_ = false;
  ThrowSite thrown_site_, taken_site_;
  // (what was thrown last, compared only and never read: a cell's address, or a primitive's bits; a rethrow from the host's code keeps the place)
  struct ThrowKey {
    uint64_t bits = 0;
    uint8_t tag = 0xFF;
    bool operator==(const ThrowKey&) const = default;
  };
  static ThrowKey throw_key(const Value& v);
  ThrowKey thrown_key_;
  uint32_t compile_script_ = 0;
  List<String> script_urls_;            // (by id - 1)
  List<uint8_t> script_muted_;
  uint32_t throw_line_ = 0;   // the source line an exception was thrown from (kept for debugging builds: TCOS_ERROR_LINES prints it)
  Value last_result_;
  void (*sweep_hook_)(void*) = nullptr;
  void* sweep_user_ = nullptr;
  Value extra_root_;    // a value the collector must keep while native code that is not in a frame holds it (see Engine::call_guarded)
  Value iter_return_;   // the value an iterator finished with (done: true, value: ...): what `yield*` evaluates to
  JsObject* internals_ = nullptr;   // (see internals())
  JsObject* hidden_keys_ = nullptr;   // the hidden keys by their interned names (see hidden_key())
  JsObject *global_ = nullptr, *object_proto_ = nullptr, *array_proto_ = nullptr, *function_proto_ = nullptr, *string_proto_ = nullptr, *number_proto_ = nullptr,
           *boolean_proto_ = nullptr, *symbol_proto_ = nullptr, *error_proto_ = nullptr, *iterator_proto_ = nullptr, *sentinel_ = nullptr;
  JsObject* error_protos_[5] = {};
  JsObject *promise_proto_ = nullptr, *micro_ = nullptr, *rejections_ = nullptr, *current_native_ = nullptr;
  uint32_t micro_head_ = 0;
  bool draining_ = false, suspended_ = false;
  uint32_t async_depth_ = 0;
  Value await_value_;
  JsString *empty_ = nullptr, *length_ = nullptr, *prototype_ = nullptr, *name_ = nullptr, *message_ = nullptr, *constructor_ = nullptr, *to_string_ = nullptr,
           *value_of_ = nullptr, *undefined_text_ = nullptr, *null_text_ = nullptr, *true_text_ = nullptr, *false_text_ = nullptr;
  // limits
  uint64_t budget_ = 0, instructions_ = 0;
  uint32_t native_depth_ = 0, pass_depth_ = 0;   // (natives being called; those of them that only pass the call on)
  // A hook of a host object is a native too: it can run script (reading contentDocument loads a frame, whose load handler runs), which must not take the stack
  // for an idle one, nor collect what the hook holds.
  struct InHost {
    explicit InHost(Vm& vm) : vm_(vm) { ++vm_.native_depth_; }
    ~InHost() { --vm_.native_depth_; }
    InHost(const InHost&) = delete;
    InHost& operator=(const InHost&) = delete;

   private:
    Vm& vm_;
  };
  HostClass::Set host_set(JsObject* o, JsString* key, const Value& value) {
    const InHost inside(*this);
    return o->host->set(*this, o, key, value);
  }
  uint64_t random_state_ = 88172645463325252ull;
  double skew_ms_ = 0;
  void* user_ = nullptr;
  void* extension_ = nullptr;
  uint32_t gc_hold_ = 0;
  UniquePointer<VmJit> jit_;
};

// Defines the global functions and objects (Object, Array, String, Math, JSON, console, ...). Called by the Vm constructor.
bool install_builtins(Vm& vm);

}  // namespace script
