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

// Host-side tests for the script engine: the language (operators, scoping, closures, functions, objects, prototypes, exceptions, loops), the built-ins,
// the limits, and the collector.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "Jit/KernelJit.hpp"
#include "Script/Engine.hpp"
#include "JitHost.hpp"

using namespace script;

static int g_failed = 0;
static jit::HostCodeMemory g_code_memory;
static bool g_jit = false;   // the whole suite runs twice: by the interpreter alone, then with every region compiled at its first visit
static uint64_t g_regions = 0, g_entries = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

struct TestHost final : IHost {
  std::vector<std::string> console_lines, alerts, writes;
  std::string page_title = "T";
  void console(int level, StringView text) override { console_lines.push_back(std::to_string(level) + ":" + std::string(text.data(), text.size())); }
  void alert(StringView text) override { alerts.push_back(std::string(text.data(), text.size())); }
  void document_write(StringView text, bool newline) override { writes.push_back(std::string(text.data(), text.size()) + (newline ? "\n" : "")); }
  uint64_t now_ms() override { return 1700000000000ull; }
  StringView location() override { return "http://example.com/page"; }
  StringView title() override { return StringView(page_title.data(), page_title.size()); }
  void set_title(StringView t) override { page_title.assign(t.data(), t.size()); }
  StringView user_agent() override { return "Test/1"; }
};

// Runs a script in a fresh engine; "ERR: ..." if it failed.
static std::string eval(const char* source) {
  TestAllocator a;
  std::string out;
  {
    TestHost host;
    Engine e(a, &host);
    e.vm().set_jit(g_jit, 1);
    String error(a), result(a);
    if (e.run(source, &error, &result)) out = std::string(result.c_str());
    else out = std::string("ERR: ") + error.c_str();
    g_regions += e.vm().jit_regions();
    g_entries += e.vm().jit_entries();
  }
  if (a.live != 0) {
    printf("   leak (%d cells) after: %s\n", a.live, source);
    ++g_failed;
  }
  return out;
}

// The same, after `library` has run as the host's library code (it can reach the host's internal names, which a script cannot).
// hiddenOf(v): whether `v` is one of the library's hidden keys (JsString::hidden) - what no value a page's script holds may ever be. A native, so the value
// is looked at as the page has it, before anything (a store, a call into script) would turn it into a plain string.
static bool native_hidden_of(Vm& vm, const Value& self, const Value* args, uint32_t argc, Value* result) {
  (void)vm;
  (void)self;
  *result = Value::make_bool(argc > 0 && args[0].is_string() && args[0].as_string()->hidden);
  return true;
}

// Runs `library` as the host's library code, then `source` as a page's script, then (when given) `check` after the microtasks `source` queued have run.
static std::string eval_after_library(const char* library, const char* source, const char* check = nullptr) {
  TestAllocator a;
  std::string out;
  {
    TestHost host;
    Engine e(a, &host);
    e.vm().set_jit(g_jit, 1);
    e.vm().define_native(e.vm().global(), "hiddenOf", native_hidden_of, 1);
    String error(a), result(a);
    if (!e.run_library(library, &error)) out = std::string("LIBRARY ERR: ") + error.c_str();
    else if (!e.run(source, &error, &result)) out = std::string("ERR: ") + error.c_str();
    else if (!check) out = std::string(result.c_str());
    else if (e.run(check, &error, &result)) out = std::string(result.c_str());
    else out = std::string("ERR: ") + error.c_str();
  }
  if (a.live != 0) {
    printf("   leak (%d cells) after: %s\n", a.live, source);
    ++g_failed;
  }
  return out;
}

static bool is_after_library(const char* library, const char* source, const char* expected, const char* check = nullptr) {
  const std::string got = eval_after_library(library, source, check);
  if (got != expected) {
    printf("   %s\n   gives   %s\n   expects %s\n", source, got.c_str(), expected);
    return false;
  }
  return true;
}

static bool is(const char* source, const char* expected) {
  const std::string got = eval(source);
  if (got != expected) {
    printf("   %s\n   gives   %s\n   expects %s\n", source, got.c_str(), expected);
    return false;
  }
  return true;
}

static void test_expressions() {
  CHECK(is("1 + 2 * 3", "7"));
  CHECK(is("(1 + 2) * 3 - 4 / 2", "7"));
  CHECK(is("2 ** 10", "1024"));
  CHECK(is("2 ** 3 ** 2", "512"));
  CHECK(is("7 % 3", "1"));
  CHECK(is("-7 % 3", "-1"));
  CHECK(is("5.5 % 2", "1.5"));
  CHECK(is("0.1 + 0.2", "0.30000000000000004"));
  CHECK(is("1 / 3", "0.3333333333333333"));
  CHECK(is("1 / 0", "Infinity"));
  CHECK(is("-1 / 0", "-Infinity"));
  CHECK(is("0 / 0", "NaN"));
  CHECK(is("1e21", "1e+21"));
  CHECK(is("1e-7", "1e-7"));
  CHECK(is("123456789 * 1000", "123456789000"));
  CHECK(is("0x1F + 0b101 + 0o17", "51"));
  CHECK(is("5 & 3, 5 | 3", "7"));
  CHECK(is("5 ^ 3", "6"));
  CHECK(is("~5", "-6"));
  CHECK(is("1 << 31", "-2147483648"));
  CHECK(is("-1 >>> 0", "4294967295"));
  CHECK(is("-8 >> 1", "-4"));
  CHECK(is("'a' + 1 + 2", "a12"));
  CHECK(is("1 + 2 + 'a'", "3a"));
  CHECK(is("'3' * '4'", "12"));
  CHECK(is("'5' - 2", "3"));
  CHECK(is("+'  42  '", "42"));
  CHECK(is("+'abc'", "NaN"));
  CHECK(is("1 < 2 && 2 < 3", "true"));
  CHECK(is("'b' > 'a'", "true"));
  CHECK(is("'10' < '9'", "true"));
  CHECK(is("10 < '9'", "false"));
  CHECK(is("null == undefined", "true"));
  CHECK(is("null === undefined", "false"));
  CHECK(is("0 == ''", "true"));
  CHECK(is("'1' == 1", "true"));
  CHECK(is("NaN == NaN", "false"));
  CHECK(is("[1] == 1", "true"));
  CHECK(is("0 || 'x'", "x"));
  CHECK(is("0 ?? 'x'", "0"));
  CHECK(is("null ?? 'x'", "x"));
  CHECK(is("1 && 2", "2"));
  CHECK(is("!''", "true"));
  CHECK(is("!!'0'", "true"));
  CHECK(is("true ? 'y' : 'n'", "y"));
  CHECK(is("typeof 1 + typeof 'a' + typeof {} + typeof null + typeof undefined + typeof (() => 1)", "numberstringobjectobjectundefinedfunction"));
  CHECK(is("typeof notDefined", "undefined"));
  CHECK(is("void 0", "undefined"));
  CHECK(is("var a = 1; a++ + ++a", "4"));
  CHECK(is("var a = 5; a += 2; a *= 3; a -= 1; a /= 4; a", "5"));
  CHECK(is("var s = 'x'; s += 'y'; s", "xy"));
  CHECK(is("`a${1 + 1}b${'c'}`", "a2bc"));
  CHECK(is("`line1\\nline2`.length", "11"));
  CHECK(is("'it\\'s'", "it's"));
  CHECK(is("'\\x41\\u0042'", "AB"));
  CHECK(is("1, 2, 3", "3"));
  CHECK(is("'abc'.length + [1, 2].length", "5"));
  CHECK(is("'abc'[1]", "b"));
  CHECK(is("var i = 0; i++; i++; i", "2"));
}

static void test_variables_and_functions() {
  CHECK(is("var x = 1; { var x = 2; } x", "2"));
  CHECK(is("let x = 1; { let x = 2; } x", "1"));
  CHECK(is("const c = 5; c * 2", "10"));
  CHECK(is("function f(a, b) { return a + b; } f(2, 3)", "5"));
  CHECK(is("f(2); function f(a) { return a * 2; }", "4"));   // (hoisted)
  CHECK(is("var f = function(n) { return n <= 1 ? 1 : n * f(n - 1); }; f(10)", "3628800"));
  CHECK(is("var f = function fact(n) { return n <= 1 ? 1 : n * fact(n - 1); }; f(5)", "120"));
  CHECK(is("function fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); } fib(20)", "6765"));
  CHECK(is("function f() { return arguments.length; } f(1, 2, 3)", "3"));
  CHECK(is("function f(a, b = 10) { return a + b; } f(1) + f(1, 2)", "14"));
  CHECK(is("function f(a, ...rest) { return rest.length * 10 + a; } f(1, 2, 3, 4)", "31"));
  CHECK(is("Math.max(...[1, 5, 3])", "5"));
  CHECK(is("[...[1, 2], 3, ...'ab'].length", "5"));
  CHECK(is("var add = (a, b) => a + b; add(2, 3)", "5"));
  CHECK(is("var sq = x => x * x; sq(7)", "49"));
  CHECK(is("var f = () => { return 3; }; f()", "3"));
  CHECK(is("var o = { v: 5, f() { return this.v; } }; o.f()", "5"));
  CHECK(is("var o = { v: 5, f() { return (() => this.v)(); } }; o.f()", "5"));
  CHECK(is("function C() { this.v = 7; } var c = new C(); c.v", "7"));
  CHECK(is("function mk() { var n = 0; return function() { return ++n; }; } var c = mk(); c(); c(); c()", "3"));
  CHECK(is("var fs = []; for (var i = 0; i < 3; i++) { fs.push(function() { return i; }); } fs[0]() + fs[2]()", "6"));
  CHECK(is("function outer() { var a = 1; function inner() { return a + 1; } return inner(); } outer()", "2"));
  CHECK(is("(function() { return typeof this; })()", "object"));
  CHECK(is("function f() { return this; } f.call(5) === 5", "false"));   // (sloppy code gets the wrapper object of a primitive `this`)
  CHECK(is("function f() { \"use strict\"; return this; } f.call(5) === 5", "true"));
  CHECK(is("function f(a, b) { return this.x + a + b; } f.call({ x: 1 }, 2, 3)", "6"));
  CHECK(is("function f(a, b) { return this.x + a + b; } f.apply({ x: 1 }, [2, 3])", "6"));
  CHECK(is("function f(a, b) { return this.x + a + b; } var g = f.bind({ x: 1 }, 2); g(3)", "6"));
  CHECK(is("(function(a) { a = 5; return arguments[0]; })(1)", "5"));   // (sloppy mode: the arguments object is mapped to the parameters)
  CHECK(is("(function(a) { \"use strict\"; a = 5; return arguments[0]; })(1)", "1"));
  CHECK(is("var r = (function() { try { return 1; } finally { } })(); r", "1"));
  CHECK(is("typeof function() {}", "function"));
  CHECK(is("(function f(){}).name", "f"));
  CHECK(is("(function(a,b){}).length", "2"));
  CHECK(is("var a = 1; function f() { return a; } a = 2; f()", "2"));
  CHECK(is("x = 5; x", "5"));
  CHECK(is("undefinedVar", "ERR: ReferenceError: undefinedVar is not defined"));
}

static void test_control_flow() {
  CHECK(is("var s = 0; for (var i = 1; i <= 10; i++) s += i; s", "55"));
  CHECK(is("var s = 0; for (let i = 0; i < 5; i++) { if (i == 3) continue; s += i; } s", "7"));
  CHECK(is("var s = 0; for (var i = 0; ; i++) { if (i > 4) break; s += i; } s", "10"));
  CHECK(is("var i = 0, s = 0; while (i < 5) { s += i; i++; } s", "10"));
  CHECK(is("var i = 0; do { i++; } while (i < 3); i", "3"));
  CHECK(is("var s = ''; for (var k in { a: 1, b: 2 }) s += k; s", "ab"));
  CHECK(is("var s = ''; for (var k in [5, 6]) s += k; s", "01"));
  CHECK(is("var s = 0; for (var v of [1, 2, 3]) s += v; s", "6"));
  CHECK(is("var s = ''; for (const ch of 'abc') s += ch + '.'; s", "a.b.c."));
  CHECK(is("var s = 0; outer: for (var i = 0; i < 3; i++) { for (var j = 0; j < 3; j++) { if (j == 1) continue outer; if (i == 2) break outer; s++; } } s", "2"));
  CHECK(is("function f(x) { switch (x) { case 1: return 'one'; case 2: return 'two'; default: return 'many'; } } f(1) + f(2) + f(3)", "onetwomany"));
  CHECK(is("var r = ''; switch (2) { case 1: r += 'a'; case 2: r += 'b'; case 3: r += 'c'; break; case 4: r += 'd'; } r", "bc"));
  CHECK(is("var r = ''; switch (9) { case 1: r += 'a'; break; default: r += 'z'; case 2: r += 'b'; } r", "zb"));
  CHECK(is("if (0) 1; else if (1) 2; else 3", "2"));
  CHECK(is("var a = []; for (var i = 0; i < 3; i++) for (var j = 0; j < 2; j++) a.push(i * j); a.join()", "0,0,0,1,0,2"));
  CHECK(is("var n = 0; for (var i = 0; i < 100000; i++) n += i % 3; n", "99999"));
  CHECK(is("lbl: { var x = 1; break lbl; x = 2; } x", "1"));
}

static void test_objects() {
  CHECK(is("var o = { a: 1, b: { c: 2 } }; o.b.c + o['a']", "3"));
  CHECK(is("var o = {}; o.x = 1; o['y'] = 2; o.x + o.y", "3"));
  CHECK(is("var k = 'dyn'; var o = { [k]: 5 }; o.dyn", "5"));
  CHECK(is("var a = 1, b = 2; var o = { a, b }; o.a + o.b", "3"));
  CHECK(is("var o = { a: 1 }; delete o.a; 'a' in o", "false"));
  CHECK(is("var o = { a: 1 }; 'a' in o", "true"));
  CHECK(is("var o = { a: 1, b: 2 }; Object.keys(o).join()", "a,b"));
  CHECK(is("var o = { a: 1, b: 2 }; Object.values(o).join()", "1,2"));
  CHECK(is("var o = { a: 1 }; Object.entries(o)[0].join()", "a,1"));
  CHECK(is("var o = Object.assign({}, { a: 1 }, { b: 2 }); o.a + o.b", "3"));
  CHECK(is("var o = { ...{ a: 1 }, b: 2 }; o.a + o.b", "3"));
  CHECK(is("var o = { a: 1 }; o.hasOwnProperty('a') && !o.hasOwnProperty('b')", "true"));
  CHECK(is("var p = { greet() { return 'hi ' + this.n; } }; var o = Object.create(p); o.n = 'bob'; o.greet()", "hi bob"));
  CHECK(is("function A() {} A.prototype.hello = function() { return 'hello'; }; new A().hello()", "hello"));
  CHECK(is("function A() {} var a = new A(); a instanceof A", "true"));
  CHECK(is("function A() {} function B() {} new A() instanceof B", "false"));
  CHECK(is("function A() {} new A().constructor === A", "true"));
  // a function's own prototype is written even when its __proto__ is a constructor whose prototype is read-only (ShadyDOM wraps Event and CustomEvent so)
  CHECK(is("function A() {} Object.defineProperty(A, 'prototype', {writable: false, value: {k: 1}}); function B() {} B.__proto__ = A; B.prototype = A.prototype; "
           "var C = function () {}; C.__proto__ = Error; C.prototype = Error.prototype; (B.prototype === A.prototype) + ':' + (C.prototype === Error.prototype) + ':' + (new C() instanceof Error)", "true:true:true"));
  CHECK(is("function Animal(n) { this.n = n; } Animal.prototype.speak = function() { return this.n + ' makes a sound'; }; function Dog(n) { Animal.call(this, n); } Dog.prototype = Object.create(Animal.prototype); Dog.prototype.constructor = Dog; new Dog('rex').speak()", "rex makes a sound"));
  CHECK(is("var o = { toString() { return 'custom'; } }; '' + o", "custom"));
  CHECK(is("String({})", "[object Object]"));
  CHECK(is("var o = Object.freeze({ a: 1 }); o.a = 2; o.a", "1"));
  CHECK(is("var o = { a: { b: null } }; o?.a?.b?.c", "undefined"));
  CHECK(is("var o = null; o?.x", "undefined"));
  CHECK(is("var o = { f() { return 1; } }; o.g?.()", "undefined"));
  CHECK(is("var o = null; o?.f(1)", "undefined"));
  CHECK(is("var o = { f(x) { return x + 1; } }; o?.f(1)", "2"));
  CHECK(is("var o = null; o?.[\"f\"](1)", "undefined"));
  CHECK(is("var o = { n: 3, f() { return this.n; } }; o?.f?.()", "3"));
  CHECK(is("var o = { a: 1 }; o.a += 5; o.a", "6"));
  CHECK(is("var o = { n: 1 }; o.n++; ++o.n; o.n", "3"));
  CHECK(is("var a = [1]; a[0] += 2; a[0]++; a[0]", "4"));
  CHECK(is("var o = {}; o[1] = 'x'; o['1']", "x"));
  CHECK(is("null.x", "ERR: TypeError: Cannot read properties of null (reading 'x')"));
  CHECK(is("undefined.x = 1", "ERR: TypeError: Cannot set properties of undefined (setting 'x')"));
  CHECK(is("var f; f()", "ERR: TypeError: undefined is not a function"));
  CHECK(is("({}).x.y", "ERR: TypeError: Cannot read properties of undefined (reading 'y')"));
  CHECK(is("var o = {a:1,b:{c:[1,2,{d:3}]}}; JSON.stringify(o)", "{\"a\":1,\"b\":{\"c\":[1,2,{\"d\":3}]}}"));
}

static void test_arrays_and_strings() {
  // Those that change an array change an array-like as well (jQuery pushes into its objects); what they read, read and answer is as in other engines.
  {
    const auto after = [&](const char* call, const char* expected) {
      const std::string text = std::string("(function () { var A = Array.prototype, o = {0: 'b', 1: 'a', 2: 'c', length: 3}, r = ") + call + "; return (r === o ? 'same' : JSON.stringify(r)) + ' ' + JSON.stringify(o) })()";
      if (!is(text.c_str(), expected)) printf("  %s\n", call);
      CHECK(is(text.c_str(), expected));
    };
    after("A.push.call(o, 'z', 'y')", R"(5 {"0":"b","1":"a","2":"c","3":"z","4":"y","length":5})");
    after("A.push.apply(o, [])", R"(3 {"0":"b","1":"a","2":"c","length":3})");
    after("A.pop.call(o)", R"("c" {"0":"b","1":"a","length":2})");
    after("A.shift.call(o)", R"("b" {"0":"a","1":"c","length":2})");
    after("A.unshift.call(o, 'z')", R"(4 {"0":"z","1":"b","2":"a","3":"c","length":4})");
    after("A.splice.call(o, 1, 1, 'q', 'r')", R"(["a"] {"0":"b","1":"q","2":"r","3":"c","length":4})");
    after("A.splice.call(o, 0, 2)", R"(["b","a"] {"0":"c","length":1})");
    after("A.reverse.call(o)", R"(same {"0":"c","1":"a","2":"b","length":3})");
    after("A.sort.call(o)", R"(same {"0":"a","1":"b","2":"c","length":3})");
    after("A.sort.call(o, function (x, y) { return x < y ? 1 : -1 })", R"(same {"0":"c","1":"b","2":"a","length":3})");
    after("A.fill.call(o, 'f', 1)", R"(same {"0":"b","1":"f","2":"f","length":3})");
    after("A.toSorted.call(o)", R"(["a","b","c"] {"0":"b","1":"a","2":"c","length":3})");
    after("A.toReversed.call(o)", R"(["c","a","b"] {"0":"b","1":"a","2":"c","length":3})");
    after("A.with.call(o, 1, 'w')", R"(["b","w","c"] {"0":"b","1":"a","2":"c","length":3})");
    after("A.toSpliced.call(o, 0, 1)", R"(["a","c"] {"0":"b","1":"a","2":"c","length":3})");
    after("A.toString.call(o)", R"("[object Object]" {"0":"b","1":"a","2":"c","length":3})");
    CHECK(is("(function () { var o = {}; Array.prototype.push.call(o, 'x'); var e = {}; Array.prototype.pop.call(e); return JSON.stringify(o) + JSON.stringify(e) })()", R"({"0":"x","length":1}{"length":0})"));
    CHECK(is("Array.prototype.map.call('abc', function (c) { return c + c }).join() + Array.prototype.slice.call('xy').length + Array.prototype.slice.call({length: '2', 1: 'k'}).join('-') + Array.prototype.join.call({})", "aa,bb,cc2-k"));
    CHECK(is("(function () { function F() {} F.prototype = {length: 0, push: [].push}; var f = new F(); f.push(1, 2); return f.length + ' ' + F.prototype.length })()", "2 0"));
    CHECK(is("(function () { var o = {1: 'x', length: 3}; Array.prototype.reverse.call(o); return Object.keys(o).join() })()", "1,length"));
  }
  // Array.prototype methods work on array-likes (a NodeList is one): the copy of the elements is what they read
  CHECK(is("var al = {length: 3, 0: 'a', 1: 'b', 2: 'c'}; Array.prototype.map.call(al, function (x) { return x + x; }).join() + ':' + Array.prototype.slice.call(al, 1).join('') + ':' + Array.prototype.indexOf.call(al, 'c')", "aa,bb,cc:bc:2"));
  CHECK(is("var ok = 0; try { Array.prototype.map.call(null, function () {}); } catch (e) { ok = e instanceof TypeError; } String(ok && Array.prototype.map.call(5, function () {}).length === 0)", "true"));
  // a global that is a getter on the window is read by its bare name too (YouTube defines Polymer that way), and `typeof` sees it
  CHECK(is("var store = {x: 7}; Object.defineProperty(this, 'Acc', {get: function () { return store; }, set: function (v) { store = v; }, configurable: true}); Acc.x + ':' + typeof Acc + ':' + typeof NoSuchGlobal", "7:object:undefined"));
  // a \u escape inside a name (Angular writes q.id.ɵprov): the name is the decoded text, in a property name, a variable and a declaration
  CHECK(is("var o = {\\u0275prov: 5}; var \\u0061b = 2; o.\\u0275prov + ':' + o['ɵprov'] + ':' + ab + ':' + Object.keys(o)[0].length", "5:5:2:5"));
  CHECK(is("var o = {}; o.a\\u{62}c = 1; o.abc", "1"));
  // the collector runs while a script is below Function.prototype.call/apply, new Promise(executor) and Array.prototype.forEach (transpiled code runs almost
  // entirely there): this loop makes some 250 MB of strings, the limit of the engine is lower than that
  CHECK(is("var n = 0; function work() { var s = ''; for (var i = 0; i < 500; i++) s += 'x'; n += s.length; }"
           "[1].forEach(function () { new Promise(function () { work.call(null); for (var k = 0; k < 2000; k++) work.apply(null, []); }); });"
           "n",
           "1000500"));
  // errors have a stack (pages' error reporters read its length)
  CHECK(is("var e = new TypeError('boom'); typeof e.stack + ':' + (e.stack.indexOf('TypeError: boom') === 0) + ':' + Object.keys(e).length", "string:true:0"));
  {   // a string literal larger than one arena block (Google's search page evals a 60 KB one)
    const std::string big(70000, 'x');
    CHECK(is(("var s = '" + big + "'; s.length + ':' + (s + 'a' + \"" + big + "\").length").c_str(), "70000:140001"));
  }
  CHECK(is("[1, 2, 3].length", "3"));
  CHECK(is("var a = []; a[3] = 1; a.length", "4"));
  CHECK(is("var a = [1, 2, 3]; a.length = 1; a.join()", "1"));
  CHECK(is("var a = [1]; a.push(2, 3); a.pop(); a.join()", "1,2"));
  CHECK(is("var a = [1, 2, 3]; a.shift() + a.length", "3"));
  CHECK(is("var a = [3]; a.unshift(1, 2); a.join()", "1,2,3"));
  CHECK(is("[1, 2, 3, 4].slice(1, 3).join()", "2,3"));
  CHECK(is("[1, 2, 3, 4].slice(-2).join()", "3,4"));
  CHECK(is("var a = [1, 2, 3, 4, 5]; var r = a.splice(1, 2); r.join() + '|' + a.join()", "2,3|1,4,5"));
  CHECK(is("var a = [1, 4]; a.splice(1, 0, 2, 3); a.join()", "1,2,3,4"));
  CHECK(is("[1, 2].concat([3], 4).join()", "1,2,3,4"));
  CHECK(is("[3, 1, 2].sort().join()", "1,2,3"));
  CHECK(is("[10, 9, 1].sort().join()", "1,10,9"));
  CHECK(is("[10, 9, 1].sort((a, b) => a - b).join()", "1,9,10"));
  CHECK(is("['b', 'a'].sort().reverse().join()", "b,a"));
  CHECK(is("[1, 2, 3].map(x => x * 2).join()", "2,4,6"));
  CHECK(is("[1, 2, 3, 4].filter(x => x % 2).join()", "1,3"));
  CHECK(is("[1, 2, 3].reduce((a, b) => a + b, 10)", "16"));
  CHECK(is("[1, 2, 3].reduce((a, b) => a + b)", "6"));
  CHECK(is("[].reduce((a, b) => a + b)", "ERR: TypeError: Reduce of empty array with no initial value"));
  CHECK(is("var s = 0; [1, 2, 3].forEach(function(x, i) { s += x * i; }); s", "8"));
  CHECK(is("[1, 2, 3].indexOf(2) + [1, 2, 3].indexOf(9)", "0"));
  CHECK(is("[1, 2, 3].includes(3)", "true"));
  CHECK(is("[1, 2, 3].find(x => x > 1) + [1, 2, 3].findIndex(x => x > 1)", "3"));
  CHECK(is("[1, 2, 3].some(x => x > 2) && [1, 2, 3].every(x => x > 0)", "true"));
  CHECK(is("[[1, 2], [3]].flat().join()", "1,2,3"));
  CHECK(is("Array.isArray([]) && !Array.isArray({})", "true"));
  CHECK(is("new Array(3).length", "3"));
  CHECK(is("Array(1, 2).join()", "1,2"));
  CHECK(is("[1, [2, 3]].toString()", "1,2,3"));
  CHECK(is("[1, 2, 3].fill(0).join()", "0,0,0"));
  CHECK(is("'hello'.toUpperCase() + 'WORLD'.toLowerCase()", "HELLOworld"));
  CHECK(is("'hello'.indexOf('l') + 'hello'.lastIndexOf('l')", "5"));
  CHECK(is("'hello'.slice(1, 3) + 'hello'.slice(-2)", "ello"));
  CHECK(is("'hello'.substring(3, 1) + 'hello'.substr(1, 2)", "elel"));
  CHECK(is("'a,b,c'.split(',').length", "3"));
  CHECK(is("'abc'.split('').join('-')", "a-b-c"));
  CHECK(is("'  pad '.trim() + '|'", "pad|"));
  CHECK(is("'abc'.charAt(1) + 'abc'.charCodeAt(0)", "b97"));
  CHECK(is("'aXbX'.replace('X', '-')", "a-bX"));
  CHECK(is("'aXbX'.replaceAll('X', '-')", "a-b-"));
  CHECK(is("'abc'.replace('b', m => m.toUpperCase())", "aBc"));
  CHECK(is("'abc'.startsWith('ab') && 'abc'.endsWith('bc') && 'abc'.includes('b')", "true"));
  CHECK(is("'ab'.repeat(3)", "ababab"));
  CHECK(is("'5'.padStart(3, '0') + 'a'.padEnd(3, '.')", "005a.."));
  CHECK(is("String(123) + String(true) + String(null) + String(undefined)", "123truenullundefined"));
  CHECK(is("String.fromCharCode(72, 105)", "Hi"));
  CHECK(is("'b'.localeCompare('a')", "1"));
  CHECK(is("'abc' < 'abd'", "true"));
}

static void test_builtins() {
  CHECK(is("Math.floor(2.7) + Math.ceil(2.1) + Math.round(2.5) + Math.trunc(-2.7)", "6"));
  CHECK(is("Math.abs(-3) + Math.max(1, 5, 2) + Math.min(4, 2)", "10"));
  CHECK(is("Math.sqrt(16) + Math.pow(2, 8)", "260"));
  CHECK(is("Math.PI.toFixed(5)", "3.14159"));
  CHECK(is("Math.sign(-5)", "-1"));
  CHECK(is("var r = Math.random(); r >= 0 && r < 1", "true"));
  CHECK(is("Math.round(Math.sin(Math.PI / 2) * 1000)", "1000"));
  CHECK(is("(255).toString(16) + (5).toString(2)", "ff101"));
  CHECK(is("(3.14159).toFixed(2) + (2).toFixed(1)", "3.142.0"));
  CHECK(is("parseInt('42px') + parseInt('0x10') + parseInt('101', 2)", "63"));
  CHECK(is("parseFloat('3.5abc') + parseFloat('.5')", "4"));
  CHECK(is("isNaN('x') + isNaN(1)", "1"));
  CHECK(is("Number('12') + Number('') + Number(null) + Number(true)", "13"));
  CHECK(is("Number.isInteger(5) && !Number.isInteger(5.5)", "true"));
  CHECK(is("Number.MAX_SAFE_INTEGER", "9007199254740991"));
  CHECK(is("Boolean(0) + '' + Boolean('a')", "falsetrue"));
  CHECK(is("JSON.stringify([1, 'a', null, undefined, true])", "[1,\"a\",null,null,true]"));
  CHECK(is("JSON.stringify({ a: undefined, b: function() {}, c: 'x\"y' })", "{\"c\":\"x\\\"y\"}"));
  CHECK(is("JSON.stringify({ a: [1, 2] }, null, 2)", "{\n  \"a\": [\n    1,\n    2\n  ]\n}"));
  CHECK(is("var o = JSON.parse('{\"a\":[1,2,{\"b\":null}],\"c\":\"x\\\\ny\",\"d\":-1.5e2,\"e\":true}'); o.a[1] + o.c.length + o.d + o.e + o.a[2].b", "-144"));
  CHECK(is("JSON.parse('[1,')", "ERR: SyntaxError: Unexpected end of JSON input"));
  CHECK(is("JSON.stringify('a')", "\"a\""));
  CHECK(is("var d = new Date(86400000 * 365); d.getFullYear() + '-' + d.getMonth() + '-' + d.getDate()", "1971-0-1"));
  CHECK(is("new Date(0).toISOString()", "1970-01-01T00:00:00.000Z"));
  CHECK(is("Date.now() > 1000", "true"));
  CHECK(is("var e = new Error('boom'); e.message + ':' + e.name + ':' + (e instanceof Error)", "boom:Error:true"));
  CHECK(is("String(new TypeError('bad'))", "TypeError: bad"));
  CHECK(is("typeof window + typeof document + typeof navigator + typeof console", "objectobjectobjectobject"));
  CHECK(is("window === this && globalThis === window", "true"));
  CHECK(is("location.href", "http://example.com/page"));
  CHECK(is("navigator.userAgent", "Test/1"));
  CHECK(is("document.getElementById('x')", "null"));
  CHECK(is("document.querySelectorAll('p').length", "0"));
}

static void test_exceptions() {
  CHECK(is("try { throw new Error('x'); } catch (e) { e.message }", "x"));
  CHECK(is("try { throw 5; } catch (e) { e + 1 }", "6"));
  CHECK(is("try { null.x; } catch (e) { e instanceof TypeError }", "true"));
  CHECK(is("try { undefinedFn(); } catch (e) { e.name }", "ReferenceError"));
  CHECK(is("var r = ''; try { r += 'a'; } finally { r += 'b'; } r", "ab"));
  CHECK(is("var r = ''; try { try { throw 1; } finally { r += 'f'; } } catch (e) { r += 'c' } r", "fc"));
  CHECK(is("var r = ''; try { r += 't'; throw 1; } catch (e) { r += 'c'; } finally { r += 'f'; } r", "tcf"));
  CHECK(is("function f() { try { return 'try'; } finally { g = 'fin'; } } f() + g", "tryfin"));
  CHECK(is("function f() { try { throw 1; } catch (e) { return 'c'; } finally { g = 'f'; } } f() + g", "cf"));
  CHECK(is("function f() { for (var i = 0; i < 5; i++) { try { if (i == 2) break; } finally { n = i; } } return n; } f()", "2"));
  CHECK(is("function f() { var r = 0; for (var i = 0; i < 3; i++) { try { continue; } finally { r++; } } return r; } f()", "3"));
  CHECK(is("function f() { try { try { throw 'in'; } finally { } } catch (e) { return e; } } f()", "in"));
  CHECK(is("function f() { try { return 1; } finally { return 2; } } f()", "2"));
  CHECK(is("var c = 0; function g() { throw 'deep'; } function f() { g(); } try { f(); } catch (e) { e }", "deep"));
  CHECK(is("try { try { throw 1; } catch (e) { throw e + 1; } } catch (e2) { e2 }", "2"));
  CHECK(is("throw new Error('top')", "ERR: Error: top"));
  CHECK(is("throw 'str'", "ERR: str"));
  CHECK(is("function f() { return f(); } try { f(); } catch (e) { e instanceof RangeError }", "true"));
  CHECK(is("var e; try { [].map(5); } catch (x) { e = x.message; } e", "5 is not a function"));
  CHECK(is("1 +", "ERR: SyntaxError: Unexpected token (line 1)"));
  CHECK(is("var 5x = 1", "ERR: SyntaxError: Invalid or unexpected token (line 1)"));
  CHECK(is("class A { f() { return 1; } } new A().f()", "1"));
  CHECK(is("var r = /ab+c/; r.test(\"abbc\")", "true"));
}

static void test_limits_and_collector() {
  // A runaway loop is stopped, the engine is usable again, and a script that allocates a lot is collected.
  {
    TestAllocator a;
    {
      TestHost host;
      Engine e(a, &host);
      e.vm().set_jit(g_jit, 1);
    e.vm().set_jit(g_jit, 1);
      e.set_limits(200000, 32u << 20);
      String error(a), result(a);
      CHECK(!e.run("while (true) {}", &error, &result) && std::string(error.c_str()).find("ran too long") != std::string::npos);
      CHECK(e.run("1 + 1", &error, &result) && std::string(result.c_str()) == "2");
      e.set_limits(50000000, 32u << 20);
      CHECK(e.run("var t = 0; for (var i = 0; i < 300000; i++) { var o = { a: i, b: [i, i + 1], c: 'x' + i }; t += o.b[1] - o.a; } t", &error, &result) && std::string(result.c_str()) == "300000");
      CHECK(e.vm().heap_bytes() < (24u << 20));   // (the garbage went away)
      CHECK(!e.run("var s = 'x'; while (true) { s = s + s; }", &error, &result) && !error.empty());
      CHECK(e.run("2 + 2", &error, &result) && std::string(result.c_str()) == "4");
      // settle(): what is alive stays as it was, and objects still take new properties afterwards; the lines of errors are right
      CHECK(e.run("var kept = { a: 1, b: 2, c: 3, d: 4, e: 5 }, many = {}, gone = { x: 1 }; delete gone.x; for (let i = 0; i < 40; ++i) many['k' + i] = i;\nfunction thrower() {\n  var x = 1;\n\n  throw new Error('here'); }", &error, &result));
      const uint64_t before_settling = e.vm().heap_bytes();
      e.vm().settle();
      CHECK(e.vm().heap_bytes() < before_settling);
      CHECK(e.run("kept.f = 6; many.more = 7; gone.y = 8; [Object.keys(kept).length, kept.e + kept.f, many.k39, many.more, gone.y, Object.keys(many).length].join()", &error, &result) && std::string(result.c_str()) == "6,11,39,7,8,41");
      CHECK(e.run("try { thrower(); } catch (err) { err.stack.split('\\n')[1] }", &error, &result) && std::string(result.c_str()).find("thrower (line 5)") != std::string::npos);
      // Globals live on between scripts.
      CHECK(e.run("var shared = [1, 2, 3];", &error, &result) && e.run("shared.length", &error, &result) && std::string(result.c_str()) == "3");
      // Interned names, the kept index keys and one-character strings stay right across many collections: the collector keeps the intern table to what is
      // marked (prune_intern_table), and growing arrays and property lists counts only the growth (the heap after a collection is what is alive).
      const uint64_t before = e.vm().collections();
      CHECK(e.run("var keep = {}; for (var r = 0; r < 40; r++) { var junk = []; for (var i = 0; i < 20000; i++) junk.push({['n' + (i % 500)]: i, k: 'v' + i}); keep['name' + r] = r; }"
                  "var al = {length: 5000}; for (var i = 0; i < 5000; i++) al[i] = i; var sum = 0; Array.prototype.forEach.call(al, function (v) { sum += v; });"
                  "var abc = 'abcdefghijklmnopqrstuvwxyz0123456789', built = ''; for (var i = 0; i < 30000; i++) built += abc.charAt(i % 36);"
                  "var o = {}; o[built.charAt(0)] = 1; o[built[1]] = 2; o[al[4500]] = 3;"
                  "keep.name39 + ':' + sum + ':' + built.length + ':' + built.slice(0, 5) + ':' + (o.a + o['b'] + o['4500']) + ':' + ('x'.charAt(0) === 'x') + ':' + Object.keys(keep).length",
                  &error, &result));
      CHECK(std::string(result.c_str()) == "39:12497500:30000:abcde:6:true:40");
      CHECK(e.vm().collections() > before + 3 && e.vm().heap_bytes() < (32u << 20));   // (under the limit: the count does not run away)
      CHECK(e.run("var n = 0; for (var k in keep) n += keep[k]; n + ':' + keep['name' + 7] + ':' + 'é'.charAt(0) + 'abc'.charAt(1)", &error, &result) && std::string(result.c_str()) == "780:7:éb");
      // Generations: an old array that a young object is stored into is looked into by the next minor collection only through Vm::barrier. With the barrier
      // the object lives; a store without it is what the check of every minor collection (on in these tests) reports.
      CHECK(e.run("var olds = [{}, {}]; olds.length", &error, &result) && std::string(result.c_str()) == "2");
      Value olds_value;
      CHECK(e.vm().get_named(Value::make_object(e.vm().global()), "olds", &olds_value) && olds_value.is_object());
      JsObject* olds = olds_value.as_object();
      e.vm().collect();
      CHECK(olds->gen != kGenYoung);
      {
        JsObject* young = e.vm().new_plain();
        e.vm().define(young, e.vm().intern("tag"), Value::make_number(41));
        e.vm().barrier(olds);
        olds->items[0] = Value::make_object(young);
        e.vm().collect();
        CHECK(e.run("olds[0].tag + 1", &error, &result) && std::string(result.c_str()) == "42");
      }
      {   // a minor collection takes the young interned strings nobody holds out of the table (backward shift): the others are still found as the same cell
        std::vector<JsString*> kept;
        for (int i = 0; i < 6000; ++i) {
          const std::string name = "gen_name_" + std::to_string(i * 7919 % 100003);
          JsString* s = e.vm().intern(StringView(name.data(), name.size()));
          if (i % 5 == 0) {
            kept.push_back(s);
            e.vm().array_push(olds, Value::make_string(s));   // (held: through the old array, with the barrier)
          }
        }
        e.vm().collect();
        e.vm().collect();
        bool same = true;
        for (int i = 0; i < 6000; i += 5) {
          const std::string name = "gen_name_" + std::to_string(i * 7919 % 100003);
          same = same && e.vm().intern(StringView(name.data(), name.size())) == kept[static_cast<size_t>(i / 5)];
        }
        CHECK(same);
        olds->length = 2;
      }
      {
        static int reported = 0;
        void (*const before)(const char*) = Vm::generation_error;
        const bool verifying = Vm::verify_generations;
        Vm::verify_generations = true;
        Vm::generation_error = [](const char* what) { reported += std::string(what).find("without Vm::barrier") != std::string::npos; };
        e.vm().collect();   // (now everything is old, olds unremembered)
        JsObject* young = e.vm().new_plain();
        olds->items[1] = Value::make_object(young);   // (no barrier)
        e.vm().collect();
        CHECK(reported >= 1);
        olds->items[1] = Value();   // (the object was freed)
        Vm::generation_error = before;
        Vm::verify_generations = verifying;
      }
    }
    CHECK(a.live == 0);
  }
  CHECK(is("var a = []; for (var i = 0; i < 20000; i++) a.push({ i: i }); a.length + a[19999].i", "39999"));
  CHECK(is("var s = ''; for (var i = 0; i < 2000; i++) s += 'ab'; s.length", "4000"));
  CHECK(is("function f(n) { return n == 0 ? 0 : 1 + f(n - 1); } f(150)", "150"));
  CHECK(is("var o = {}; for (var i = 0; i < 5000; i++) o['k' + i] = i; Object.keys(o).length + o.k4999", "9999"));
}


// Every prefix of a program, and the program with each character dropped, must be dealt with (compiled or refused) without crashing.
static void test_damaged_programs() {
  static const char* kProgram =
      "var o = { a: 1, b: [1, 2, { c: `t${1 + 1}x` }], f(x, ...r) { return x + r.length; }, ['k' + 1]: 5 };\n"
      "function g(a, b = 2) { try { for (var i = 0; i < a; i++) { if (i == 1) continue; o.a += i; } } catch (e) { return e; } finally { o.z = 1; } return o?.a ?? 0; }\n"
      "const h = (x, y) => x ** y; let q = [...o.b, 3]; for (const v of q) { switch (v) { case 1: break; default: h(2, 3); } }\n"
      "outer: while (true) { do { break outer; } while (0); } var s = 'a\\n' + typeof zz + (1, 2) + !0 + -1 + new g(1) + delete o.a;";
  TestAllocator a;
  {
    TestHost host;
    Engine e(a, &host);
    e.vm().set_jit(g_jit, 1);
    e.set_limits(100000, 16u << 20);
    String error(a), result(a);
    const uint64_t n = strlen(kProgram);
    for (uint64_t i = 0; i <= n; ++i) e.run(StringView(kProgram, i), &error, &result);
    std::string copy;
    for (uint64_t i = 0; i < n; ++i) {
      copy.assign(kProgram, i);
      copy.append(kProgram + i + 1, n - i - 1);
      e.run(StringView(copy.data(), copy.size()), &error, &result);
    }
    for (uint64_t i = 0; i < n; ++i) {   // and with a stray character put in
      copy.assign(kProgram, i);
      copy.push_back("{}()[];,.:?`'\"/*=<>+-"[i % 22]);
      copy.append(kProgram + i, n - i);
      e.run(StringView(copy.data(), copy.size()), &error, &result);
    }
    CHECK(e.run("1", &error, &result));
  }
  CHECK(a.live == 0);
}

// Programs nested or chained far deeper than anyone writes are refused, not run on the stack until it runs out.
static void test_deep_programs() {
  std::string deep;
  for (int i = 0; i < 5000; ++i) deep += "(";
  deep += "1";
  for (int i = 0; i < 5000; ++i) deep += ")";
  CHECK(eval(deep.c_str()).find("ERR: SyntaxError: Too much nesting") == 0);
  std::string blocks;
  for (int i = 0; i < 3000; ++i) blocks += "{";
  CHECK(eval(blocks.c_str()).find("ERR: SyntaxError") == 0);
  std::string nots(20000, '!');
  CHECK(eval((nots + "1").c_str()).find("ERR: SyntaxError: Too much nesting") == 0);
  std::string sum = "1";
  for (int i = 0; i < 6000; ++i) sum += "+1";
  CHECK(eval(sum.c_str()).find("ERR: SyntaxError: Expression too long") == 0);
  std::string chain = "var o = {a: null}; o";
  for (int i = 0; i < 6000; ++i) chain += ".a";
  CHECK(eval(chain.c_str()).find("ERR: SyntaxError: Expression too long") == 0);
  std::string ok_sum = "0";
  for (int i = 0; i < 2000; ++i) ok_sum += "+1";
  CHECK(eval(ok_sum.c_str()) == "2000");
  std::string arrays;
  for (int i = 0; i < 100; ++i) arrays += "[";
  for (int i = 0; i < 100; ++i) arrays += "]";
  CHECK(eval(arrays.c_str()).find("ERR") == std::string::npos);   // (100 nested arrays are fine)
}

static void test_host_integration() {
  TestAllocator a;
  {
    TestHost host;
    Engine e(a, &host);
    e.vm().set_jit(g_jit, 1);
    String error(a), result(a);
    CHECK(e.run("console.log('hi', 1, [1, 'a'], { x: 1 }); console.warn('w'); console.error(new Error('e'));", &error, &result));
    CHECK(host.console_lines.size() == 3 && host.console_lines[0] == "0:hi 1 [1, 'a'] {x: 1}" && host.console_lines[1] == "2:w" && host.console_lines[2] == "3:Error: e");
    CHECK(e.run("alert('careful'); document.write('<b>x</b>'); document.writeln('y', 2);", &error, &result));
    CHECK(host.alerts.size() == 1 && host.alerts[0] == "careful" && host.writes.size() == 2 && host.writes[0] == "<b>x</b>" && host.writes[1] == "y2\n");
    CHECK(e.run("document.title = 'New title';", &error, &result) && host.page_title == "New title");
    // Timers run in the order they are due, and the listeners of load events run.
    CHECK(e.run("var order = []; setTimeout(function() { order.push('b'); }, 20); setTimeout(function(x) { order.push(x); setTimeout(function() { order.push('d'); }, 5); }, 10, 'a'); "
                "setTimeout(() => order.push('c'), 20); var cancelled = setTimeout(() => order.push('X'), 1); clearTimeout(cancelled);", &error, &result));
    CHECK(e.run_timers(20, &error) == 0 && e.run("order.join('')", &error, &result) && std::string(result.c_str()) == "adbc");
    CHECK(e.run("var loaded = []; document.addEventListener('DOMContentLoaded', function(ev) { loaded.push(ev.type); }); window.addEventListener('load', () => loaded.push('load')); window.onload = function() { loaded.push('onload'); };", &error, &result));
    CHECK(e.fire_event("DOMContentLoaded", &error) == 0 && e.fire_event("load", &error) == 0);
    CHECK(e.run("loaded.join()", &error, &result) && std::string(result.c_str()) == "DOMContentLoaded,load,onload");
    // A timer that throws is reported and the others still run.
    CHECK(e.run("setTimeout(function() { throw new Error('late'); }, 1); setTimeout(function() { ran = 1; }, 2);", &error, &result));
    String first(a);
    CHECK(e.run_timers(5, &first) == 1 && std::string(first.c_str()) == "Error: late" && e.run("ran", &error, &result) && std::string(result.c_str()) == "1");
  }
  CHECK(a.live == 0);
}

// Runs `setup`, lets the microtasks it queued run, and then evaluates `check` in the same engine.
static std::string eval_after(const char* setup, const char* check, std::vector<std::string>* console = nullptr) {
  TestAllocator a;
  std::string out;
  {
    TestHost host;
    Engine e(a, &host);
    e.vm().set_jit(g_jit, 1);
    String error(a), result(a);
    if (!e.run(setup, &error, &result)) out = std::string("ERR: ") + error.c_str();
    else if (e.run(check, &error, &result)) out = std::string(result.c_str());
    else out = std::string("ERR: ") + error.c_str();
    if (console) *console = host.console_lines;
  }
  if (a.live != 0) {
    printf("   leak (%d cells) after: %s\n", a.live, setup);
    ++g_failed;
  }
  return out;
}

static bool after(const char* setup, const char* check, const char* expected) {
  const std::string got = eval_after(setup, check);
  if (got != expected) {
    printf("   %s\n   then %s\n   gives   %s\n   expects %s\n", setup, check, got.c_str(), expected);
    return false;
  }
  return true;
}

// Runs `setup`, runs the timers it started (the clock moves ahead to each one), and then evaluates `check`.
static bool timed(const char* setup, const char* check, const char* expected) {
  TestAllocator a;
  std::string out;
  {
    TestHost host;
    Engine e(a, &host);
    e.vm().set_jit(g_jit, 1);
    String error(a), result(a);
    if (!e.run(setup, &error, &result)) out = std::string("ERR: ") + error.c_str();
    else {
      e.run_timers(200, &error);
      out = e.run(check, &error, &result) ? std::string(result.c_str()) : std::string("ERR: ") + error.c_str();
    }
  }
  if (out != expected) {
    printf("   %s\n   then %s\n   gives   %s\n   expects %s\n", setup, check, out.c_str(), expected);
    return false;
  }
  return true;
}

static void test_promises() {
  // callbacks run after the script, in order
  CHECK(after("var log = []; Promise.resolve(1).then(v => log.push('a' + v)); log.push('sync');", "log.join()", "sync,a1"));
  CHECK(after("var log = []; new Promise(r => { log.push('exec'); r(5); }).then(v => log.push(v)); log.push('after');", "log.join()", "exec,after,5"));
  CHECK(after("var log = []; Promise.resolve(1).then(v => v + 1).then(v => v * 10).then(v => log.push(v));", "log.join()", "20"));
  CHECK(after("var log = []; Promise.reject(new Error('no')).catch(e => log.push(e.message));", "log.join()", "no"));
  CHECK(after("var log = []; Promise.resolve().then(() => { throw new Error('boom'); }).then(() => log.push('skipped')).catch(e => log.push('caught ' + e.message));", "log.join()", "caught boom"));
  CHECK(after("var log = []; new Promise(() => { throw new TypeError('in executor'); }).catch(e => log.push(e.name));", "log.join()", "TypeError"));
  CHECK(after("var log = []; new Promise((res, rej) => { res(1); rej(2); res(3); }).then(v => log.push(v), e => log.push('e' + e));", "log.join()", "1"));
  CHECK(after("var log = []; Promise.resolve(1).finally(() => log.push('fin')).then(v => log.push(v));", "log.join()", "fin,1"));
  CHECK(after("var log = []; Promise.reject(7).finally(() => log.push('fin')).catch(e => log.push('e' + e));", "log.join()", "fin,e7"));
  // a promise resolved with a promise or a thenable follows it
  CHECK(after("var log = []; Promise.resolve(Promise.resolve('inner')).then(v => log.push(v)); new Promise(r => r({ then: function (ok) { ok('thenable'); } })).then(v => log.push(v));", "log.join()", "inner,thenable"));
  CHECK(after("var log = []; var p = new Promise(r => setTimeout(() => r('late'), 5)); p.then(v => log.push(v));", "log.join()", ""));
  CHECK(after("var p = Promise.resolve(); var q = p.then(() => q);  var log = []; q.catch(e => log.push(e.name));", "log.join()", "TypeError"));
  CHECK(is("typeof Promise + ',' + (Promise.resolve(1) instanceof Promise) + ',' + typeof Promise.resolve(1).then", "function,true,function"));
  CHECK(is("var p = Promise.resolve(3); Promise.resolve(p) === p", "true"));
  // combinators
  CHECK(after("var log = []; Promise.all([1, Promise.resolve(2), new Promise(r => r(3))]).then(v => log.push(v.join('+')));", "log.join()", "1+2+3"));
  CHECK(after("var log = []; Promise.all([1, Promise.reject('x'), 3]).catch(e => log.push('rejected ' + e)); Promise.all([]).then(v => log.push('empty ' + v.length));", "log.join()", "empty 0,rejected x"));
  CHECK(after("var log = []; Promise.allSettled([1, Promise.reject('x')]).then(v => log.push(v[0].status + ':' + v[0].value + ' ' + v[1].status + ':' + v[1].reason));", "log.join()", "fulfilled:1 rejected:x"));
  CHECK(after("var log = []; Promise.race([new Promise(() => {}), Promise.resolve('fast')]).then(v => log.push(v));", "log.join()", "fast"));
  CHECK(after("var log = []; Promise.any([Promise.reject(1), Promise.resolve(2)]).then(v => log.push(v)); Promise.any([Promise.reject(1)]).catch(e => log.push(e.name + e.errors.length));", "log.join()", "2,AggregateError1"));
  CHECK(after("var log = []; var d = Promise.withResolvers(); d.promise.then(v => log.push(v)); d.resolve('done');", "log.join()", "done"));
  // timers are macrotasks: microtasks run before the next timer
  {
    TestAllocator a;
    {
      TestHost host;
      Engine e(a, &host);
      e.vm().set_jit(g_jit, 1);
    e.vm().set_jit(g_jit, 1);
      String error(a), result(a);
      CHECK(e.run("var log = []; setTimeout(() => log.push('timer1'), 0); setTimeout(() => { log.push('timer2'); Promise.resolve().then(() => log.push('micro-in-timer2')); }, 0); setTimeout(() => log.push('timer3'), 0); Promise.resolve().then(() => log.push('micro'));", &error, &result));
      CHECK(e.run_timers(10, &error) == 0);
      CHECK(e.run("log.join()", &error, &result) && std::string(result.c_str()) == "micro,timer1,timer2,micro-in-timer2,timer3");
    }
    CHECK(a.live == 0);
  }
  // an unhandled rejection is reported; a handled one is not
  {
    std::vector<std::string> console;
    eval_after("Promise.reject(new Error('lost'));", "1", &console);
    CHECK(console.size() == 1 && console[0] == "3:Uncaught (in promise) Error: lost");
    console.clear();
    eval_after("var p = Promise.reject(new Error('seen')); p.catch(function () {});", "1", &console);
    CHECK(console.empty());
  }
}

static void test_collections() {
  CHECK(is("var m = new Map(); m.set('a', 1).set('b', 2); m.set('a', 3); [m.size, m.get('a'), m.has('b'), m.has('c'), m.get('c')].join()", "2,3,true,false,"));
  CHECK(is("var m = new Map([[1, 'x'], [2, 'y']]); var out = []; for (var e of m) out.push(e[0] + e[1]); out.join()", "1x,2y"));
  CHECK(is("var o = {}, p = {}; var m = new Map(); m.set(o, 'o').set(p, 'p').set(NaN, 'n').set(0, 'z'); [m.get(o), m.get(p), m.get({}), m.get(NaN), m.get(-0)].join()", "o,p,,n,z"));
  CHECK(is("var m = new Map([['a', 1], ['b', 2], ['c', 3]]); m.delete('b'); var k = []; m.forEach(function (v, key) { k.push(key + v); }); k.join() + ' ' + m.size", "a1,c3 2"));
  CHECK(is("var m = new Map([['a', 1], ['b', 2], ['c', 3]]); var seen = []; for (var e of m) { seen.push(e[0]); if (e[0] === 'a') m.delete('b'); } seen.join()", "a,c"));
  CHECK(is("var m = new Map([['a', 1]]); var seen = []; for (var e of m) { seen.push(e[0]); if (seen.length < 3) m.set('k' + seen.length, 0); } seen.join()", "a,k1,k2"));
  CHECK(is("var m = new Map([['a', 1]]); m.clear(); [m.size, m.has('a')].join()", "0,false"));
  CHECK(is("var m = new Map([['a', 1], ['b', 2]]); Array.from(m.keys()).join() + '|' + Array.from(m.values()).join() + '|' + Array.from(m.entries()).join(';')", "a,b|1,2|a,1;b,2"));
  CHECK(is("var s = new Set([1, 2, 2, 3, 1]); [s.size, s.has(2), s.has(9)].join() + ' ' + Array.from(s).join()", "3,true,false 1,2,3"));
  CHECK(is("var s = new Set(); s.add('x').add('y'); s.delete('x'); [s.size, Array.from(s).join()].join(' ')", "1 y"));
  CHECK(is("var s = new Set([1, 2, 3]); var t = new Set([2, 3, 4]); Array.from(s.union(t)).join() + '|' + Array.from(s.intersection(t)).join() + '|' + Array.from(s.difference(t)).join()", "1,2,3,4|2,3|1"));
  CHECK(is("var r = 'no'; try { Map(); } catch (e) { r = e instanceof TypeError ? 'type' : 'other'; } r", "type"));
  CHECK(is("var big = new Map(); for (var i = 0; i < 3000; i++) big.set('k' + i, i); for (var j = 0; j < 2990; j++) big.delete('k' + j); [big.size, big.get('k2995'), big.has('k5')].join()", "10,2995,false"));
  CHECK(is("var w = new WeakMap(); var k = {}; w.set(k, 5); [w.get(k), w.has(k), w.has({}), w.delete(k), w.has(k)].join()", "5,true,false,true,false"));
  CHECK(is("var w = new WeakSet(); var k = {}; w.add(k); [w.has(k), w.has({})].join()", "true,false"));
  CHECK(is("var r = ''; try { new WeakMap().set(1, 2); } catch (e) { r = e.message; } r", "Invalid value used as weak map key"));
  CHECK(is("var r = Reflect.construct(Array, [3]); [r.length, Reflect.has({a: 1}, 'a'), Reflect.get({a: 4}, 'a'), Reflect.ownKeys({x: 1, y: 2}).join(), Object.is(NaN, NaN), Object.is(0, -0)].join()", "3,true,4,x,y,true,false"));
  CHECK(is("JSON.stringify(Object.fromEntries(new Map([['a', 1], ['b', 2]])))", "{\"a\":1,\"b\":2}"));
}

static void test_regexp() {
  CHECK(is("/ab+c/.test('xabbbc')", "true"));
  CHECK(is("/^ab+c$/.test('xabbbc')", "false"));
  CHECK(is("var a = 10, b = 2, c = 5; a / b / c", "1"));
  CHECK(is("var x = [1].length / 1; x", "1"));
  CHECK(is("(function () { return /a\\/b/.source; })()", "a\\/b"));
  CHECK(is("/[/]/.test('/')", "true"));
  CHECK(is("String(/a+/gi)", "/a+/gi"));
  CHECK(is("var r = /(\\d+)-(\\d+)/.exec('tel 555-1234 x'); [r[0], r[1], r[2], r.index, r.length].join()", "555-1234,555,1234,4,3"));
  CHECK(is("/x/.exec('abc') === null", "true"));
  CHECK(is("var r = /(?<year>\\d{4})-(?<month>\\d{2})/.exec('on 2026-10-21'); [r.groups.year, r.groups.month].join()", "2026,10"));
  CHECK(is("var re = /a/g, out = []; var m; while ((m = re.exec('banana')) !== null) out.push(m.index + ':' + re.lastIndex); out.join()", "1:2,3:4,5:6"));
  CHECK(is("var re = /a/y; re.lastIndex = 1; [re.test('ba'), re.lastIndex, re.test('ba')].join()", "true,2,false"));
  CHECK(is("/HELLO/i.test('say hello')", "true"));
  CHECK(is("/^b/m.test('a\\nb')", "true"));
  CHECK(is("/a.c/s.test('a\\nc')", "true"));
  CHECK(is("'a1b22c333'.match(/\\d+/g).join()", "1,22,333"));
  CHECK(is("'abc'.match(/x/g) === null", "true"));
  CHECK(is("var m = 'key=value'.match(/(\\w+)=(\\w+)/); [m[1], m[2], m.index].join()", "key,value,0"));
  CHECK(is("'abc'.match('b').index", "1"));
  CHECK(is("'a1b2'.replace(/\\d/g, '#')", "a#b#"));
  CHECK(is("'a1b2'.replace(/\\d/, '#')", "a#b2"));
  CHECK(is("'john smith'.replace(/(\\w+) (\\w+)/, '$2, $1')", "smith, john"));
  CHECK(is("'abc'.replace(/b/, '[$&|$`|$\\'|$$]')", "a[b|a|c|$]c"));
  CHECK(is("'2026-10-21'.replace(/(?<y>\\d+)-(?<m>\\d+)-(?<d>\\d+)/, '$<d>/$<m>/$<y>')", "21/10/2026"));
  CHECK(is("'a b c'.replace(/\\w/g, function (m, offset) { return m.toUpperCase() + offset; })", "A0 B2 C4"));
  CHECK(is("'x-y_z'.replace(/[-_](\\w)/g, function (m, c) { return c.toUpperCase(); })", "xYZ"));
  CHECK(is("'aaa'.replaceAll(/a/g, 'b')", "bbb"));
  CHECK(is("var r = 'no'; try { 'aaa'.replaceAll(/a/, 'b'); } catch (e) { r = e instanceof TypeError ? 'type' : 'other'; } r", "type"));
  CHECK(is("'a,b;c'.split(/[,;]/).join('|')", "a|b|c"));
  CHECK(is("'a1b2c'.split(/(\\d)/).join('|')", "a|1|b|2|c"));
  CHECK(is("'abc'.split(/(?:)/).join('|')", "a|b|c"));
  CHECK(is("'a  b   c'.split(/\\s+/, 2).join('|')", "a|b"));
  CHECK(is("''.split(/,/).length + ' ' + ''.split(/(?:)/).length", "1 0"));
  CHECK(is("'hello world'.search(/o/)", "4"));
  CHECK(is("'hello'.search(/z/)", "-1"));
  CHECK(is("Array.from('a1b22'.matchAll(/\\d+/g)).map(function (m) { return m[0] + '@' + m.index; }).join()", "1@1,22@3"));
  CHECK(is("var out = []; for (var m of 'x1y2'.matchAll(/[a-z](\\d)/g)) out.push(m[1]); out.join()", "1,2"));
  CHECK(is("new RegExp('a+', 'g').flags + ' ' + new RegExp(/b/i).source + ' ' + new RegExp(/b/i, 'g').flags", "g b g"));
  CHECK(is("var r = ''; try { new RegExp('(', ''); } catch (e) { r = e.name; } r", "SyntaxError"));
  CHECK(is("var r = ''; try { new RegExp('a', 'zz'); } catch (e) { r = e.message; } r", "Invalid flags supplied to RegExp constructor 'zz'"));
  CHECK(is("/(a)|(b)/.exec('b').join('|') + ' ' + /(a)|(b)/.exec('b')[1]", "b||b undefined"));
  CHECK(is("'ünï'.replace(/./g, '-')", "---"));
  CHECK(is("/^[\\w.+-]+@[\\w-]+\\.[\\w.]+$/.test('me.x+y@site.example.org')", "true"));
  CHECK(is("typeof /x/ + ' ' + (/x/ instanceof RegExp) + ' ' + (new RegExp('x') instanceof RegExp)", "object true true"));
  CHECK(is("var n = 0; for (var i = 0; i < 3; i++) { var re = /a/g; re.test('aa'); n += re.lastIndex; } n", "3"));
  CHECK(is("var s = 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa!'; var r = ''; try { /^(a+)+$/.test(s); r = 'done'; } catch (e) { r = e.name; } r.length > 0", "true"));
}

static void test_eval_and_timers() {
  CHECK(is("eval('1 + 2')", "3"));
  CHECK(is("var x = 5; eval('x * 2')", "10"));
  CHECK(is("eval('var made = 7'); made", "7"));
  CHECK(is("eval(42)", "42"));
  CHECK(is("var r = ''; try { eval('1 +'); } catch (e) { r = e.name; } r", "SyntaxError"));
  CHECK(is("var f = new Function('a', 'b', 'return a * b'); f(6, 7)", "42"));
  CHECK(is("var f = Function('return 5'); f()", "5"));
  CHECK(is("new Function('a, b', 'return a + b')(1, 2)", "3"));
  CHECK(timed("var log = []; setTimeout('log.push(\"s\")', 1); setTimeout(function () { log.push('f'); }, 2);", "log.join()", "s,f"));
  CHECK(timed("var n = 0; var id = setInterval('n++', 1); setTimeout(function () { clearInterval(id); }, 5);", "n > 0", "true"));
  // timers started by timers are held back to 4 ms from the sixth level on
  CHECK(timed("var times = []; var start = Date.now(); function again(k) { times.push(Date.now() - start); if (k < 8) setTimeout(function () { again(k + 1); }, 0); } again(0);", "times[8] >= 12", "true"));
}

static void test_accessors() {
  CHECK(is("var o = { _v: 1, get v() { return this._v * 10; }, set v(x) { this._v = x; } }; o.v = 5; [o.v, o._v].join()", "50,5"));
  CHECK(is("var o = { get a() { return 1; } }; o.a = 99; o.a", "1"));
  CHECK(is("var o = { set a(x) { this.log = x; } }; o.a = 7; [o.a, o.log].join()", ",7"));
  CHECK(is("var k = 'dyn'; var o = { get [k]() { return 'computed'; } }; o.dyn", "computed"));
  CHECK(is("var o = { get: 1, set: 2, get2() { return 3; } }; [o.get, o.set, o.get2()].join()", "1,2,3"));
  CHECK(is("var get = 1, set = 2; var o = { get, set }; [o.get, o.set].join()", "1,2"));
  CHECK(is("var base = { get who() { return 'base:' + this.name; } }; var d = Object.create(base); d.name = 'x'; d.who", "base:x"));
  CHECK(is("var base = { set v(x) { this.stored = x; } }; var d = Object.create(base); d.v = 3; [d.stored, Object.keys(d).join()].join('|')", "3|stored"));
  CHECK(is("var o = {}; Object.defineProperty(o, 'x', { get: function () { return 42; }, enumerable: true }); [o.x, Object.keys(o).join()].join()", "42,x"));
  CHECK(is("var o = {}; var n = 0; Object.defineProperty(o, 'c', { get: function () { return ++n; } }); o.c; o.c; o.c", "3"));
  CHECK(is("var o = { get a() { throw new Error('boom'); } }; var r = ''; try { o.a; } catch (e) { r = e.message; } r", "boom"));
  CHECK(is("var o = { get a() { return 1; }, b: 2 }; var d = Object.getOwnPropertyDescriptor(o, 'a'); [typeof d.get, d.set, d.enumerable, Object.getOwnPropertyDescriptor(o, 'b').value].join()", "function,,true,2"));
  CHECK(is("var o = { x: 1 }; Object.defineProperties(o, { y: { value: 2 }, z: { get: function () { return 3; } } }); [o.y, o.z, Object.getOwnPropertyNames(o).join()].join('|')", "2|3|x,y,z"));
  CHECK(is("var o = {}; Object.setPrototypeOf(o, { hi: 'there' }); o.hi", "there"));
  CHECK(is("var o = { get a() { return 1; } }; o.hasOwnProperty('a') + ' ' + ('a' in o) + ' ' + JSON.stringify(o)", "true true {\"a\":1}"));
  CHECK(is("var o = { get a() { return 1; } }; var c = Object.assign({}, o); Object.getOwnPropertyDescriptor(c, 'a').value", "1"));
}

static void test_classes() {
  CHECK(is("class A { constructor(x) { this.x = x; } get double() { return this.x * 2; } add(n) { return this.x + n; } } var a = new A(4); [a.x, a.double, a.add(1)].join()", "4,8,5"));
  CHECK(is("class A { hi() { return 'a'; } } class B extends A { hi() { return super.hi() + 'b'; } } new B().hi()", "ab"));
  CHECK(is("class A { constructor(n) { this.n = n; } } class B extends A { constructor(n) { super(n + 1); this.m = 2; } } var b = new B(1); [b.n, b.m, b instanceof A, b instanceof B].join()", "2,2,true,true"));
  CHECK(is("class A { constructor(n) { this.n = n; } } class B extends A {} new B(7).n", "7"));
  CHECK(is("class A { static make() { return new A(); } static get kind() { return 'k'; } } [A.make() instanceof A, A.kind].join()", "true,k"));
  CHECK(is("class A { static who() { return 'A'; } } class B extends A { static who() { return super.who() + 'B'; } } B.who()", "AB"));
  CHECK(is("class A { count = 5; name = 'x'; inc() { return ++this.count; } } var a = new A(); [a.count, a.name, a.inc()].join()", "5,x,6"));
  CHECK(is("class A { v = 1; } class B extends A { w = this.v + 1; constructor() { super(); this.z = this.w + 1; } } var b = new B(); [b.v, b.w, b.z].join()", "1,2,3"));
  CHECK(is("class A { static n = 3; static twice() { return A.n * 2; } } [A.n, A.twice()].join()", "3,6"));
  CHECK(is("class A { #secret = 42; reveal() { return this.#secret; } } var a = new A(); [a.reveal(), Object.keys(a).length, JSON.stringify(a)].join('|')", "42|0|{}"));
  CHECK(is("class A { set v(x) { this._v = x * 2; } get v() { return this._v; } } var a = new A(); a.v = 5; a.v", "10"));
  CHECK(is("class A { m() {} } Object.keys(A.prototype).length + ' ' + (A.prototype.constructor === A) + ' ' + typeof A", "0 true function"));
  CHECK(is("var C = class Named { who() { return Named.name; } }; new C().who()", "Named"));
  CHECK(is("var k = 'dyn'; class A { [k + '1']() { return 1; } static [k]() { return 2; } } [new A().dyn1(), A.dyn()].join()", "1,2"));
  CHECK(is("class E extends Error { constructor(m) { super(m); this.name = 'E'; } } var e = new E('bad'); [e instanceof Error, e instanceof E, e.message, e.name].join()", "true,true,bad,E"));
  CHECK(is("class A { async run() { return 5; } } var out = ''; new A().run().then(function (v) { out = v; }); typeof new A().run", "function"));
  CHECK(is("class Counter { constructor() { this.n = 0; } tick() { return () => ++this.n; } } var c = new Counter(); var t = c.tick(); t(); t(); c.n", "2"));
  CHECK(is("class A { toString() { return 'A!'; } } String(new A()) + `${new A()}`", "A!A!"));
  CHECK(is("class A {} class B extends A {} var r = ''; try { class X extends 5 {} } catch (e) { r = e.name; } r", "TypeError"));
  CHECK(is("class A { static #count = 0; static next() { return ++A.#count; } } A.next(); A.next()", "2"));
  CHECK(is("class A { static log = []; static { A.log.push('one'); this.ready = true; } static { A.log.push('two'); } } [A.log.join(), A.ready].join()", "one,two,true"));
  CHECK(is("class A { 'quoted name'() { return 1; } 42() { return 2; } } var a = new A(); a['quoted name']() + a[42]()", "3"));
}

static void test_destructuring() {
  CHECK(is("var [a, b] = [1, 2]; a + ',' + b", "1,2"));
  CHECK(is("const { x, y } = { x: 3, y: 4 }; x * y", "12"));
  CHECK(is("let { x: px, y: py = 9 } = { x: 1 }; px + ',' + py", "1,9"));
  CHECK(is("var [a, , c] = [1, 2, 3]; a + ',' + c", "1,3"));
  CHECK(is("var [first, ...rest] = [1, 2, 3]; first + '|' + rest.join()", "1|2,3"));
  CHECK(is("var { a, ...others } = { a: 1, b: 2, c: 3 }; a + '|' + Object.keys(others).join()", "1|b,c"));
  CHECK(is("var { a: { b: [c, d] } } = { a: { b: [5, 6] } }; c + d", "11"));
  CHECK(is("var [a = 1, b = 2] = [undefined, 5]; a + ',' + b", "1,5"));
  CHECK(is("var { 'quoted-key': q, [('c' + 'k')]: k } = { 'quoted-key': 1, ck: 2 }; q + ',' + k", "1,2"));
  CHECK(is("var [x, y] = 'ab'; x + y", "ab"));
  CHECK(is("var [k, v] = new Map([['key', 'val']]).entries().next().value; k + v", "keyval"));
  CHECK(is("var a = 1, b = 2; [a, b] = [b, a]; a + ',' + b", "2,1"));
  CHECK(is("var o = {}; ({ p: o.first, q: o.second = 'dq' } = { p: 'P' }); o.first + o.second", "Pdq"));
  CHECK(is("var a, b; var r = ([a, b] = [7, 8]); r.length + ':' + a + b", "2:78"));
  CHECK(is("function f({ a, b = 2 }, [c, d]) { return a + b + c + d; } f({ a: 1 }, [3, 4])", "10"));
  CHECK(is("function f({ a } = { a: 'dflt' }) { return a; } f() + f({ a: 'given' })", "dfltgiven"));
  CHECK(is("var f = ({ a, b }) => a * b; f({ a: 3, b: 4 })", "12"));
  CHECK(is("var f = ([a, b]) => { return a - b; }; f([9, 4])", "5"));
  CHECK(is("var out = []; for (const [k, v] of [['a', 1], ['b', 2]]) out.push(k + v); out.join()", "a1,b2"));
  CHECK(is("var out = []; for (const { id, tag = 't' } of [{ id: 1 }, { id: 2, tag: 'x' }]) out.push(id + tag); out.join()", "1t,2x"));
  CHECK(is("var out = []; for (let [k, v] of new Map([['m', 1]])) out.push(k + v); out.join()", "m1"));
  CHECK(is("var r = ''; try { throw new Error('oops'); } catch ({ message }) { r = message; } r", "oops"));
  CHECK(is("var r = ''; try { null.x; } catch (e) { r = e.name; } r", "TypeError"));
  CHECK(is("var r = ''; try { var { z } = null; } catch (e) { r = e.name; } r", "TypeError"));
  CHECK(is("var r = ''; try { var [z] = undefined; } catch (e) { r = e.name; } r", "TypeError"));
  CHECK(is("var { length } = 'abcd'; length", "4"));
  CHECK(is("const swap = ([a, b]) => [b, a]; swap([1, 2]).join()", "2,1"));
  CHECK(is("var { a = 10, b = a * 2 } = {}; a + ',' + b", "10,20"));
  CHECK(is("var o = { arr: [1, 2] }; var { arr: [one, two] } = o; one + two", "3"));
  CHECK(is("var { a: { b } = { b: 1 } } = {}; b", "1"));
  CHECK(is("var { a: [b] = [2] } = {}; b", "2"));
  CHECK(is("var [a = 1, [b] = [3]] = []; a + b", "4"));
  CHECK(is("var f = ({ a: { b } = { b: 5 } }) => b; f({})", "5"));
}

static void test_generators() {
  CHECK(is("function* g() { yield 1; yield 2; yield 3; } var out = []; for (var v of g()) out.push(v); out.join()", "1,2,3"));
  CHECK(is("function* g() { yield 1; return 9; } var it = g(); var a = it.next(), b = it.next(), c = it.next(); [a.value, a.done, b.value, b.done, c.value, c.done].join()", "1,false,9,true,,true"));
  CHECK(is("function* g() { var x = yield 'a'; var y = yield x + '!'; return x + y; } var it = g(); it.next(); var r = it.next('X'); var e = it.next('Y'); [r.value, e.value, e.done].join()", "X!,XY,true"));
  CHECK(is("function* nat() { var n = 0; while (true) yield n++; } var out = []; for (var v of nat()) { if (v > 4) break; out.push(v); } out.join()", "0,1,2,3,4"));
  CHECK(is("function* inner() { yield 'a'; yield 'b'; } function* outer() { yield 0; yield* inner(); yield* [1, 2]; yield 3; } Array.from(outer()).join()", "0,a,b,1,2,3"));
  CHECK(is("function* g(a, b) { yield a + b; } g(2, 3).next().value", "5"));
  CHECK(is("var o = { *items() { yield 1; yield 2; } }; Array.from(o.items()).join()", "1,2"));
  CHECK(is("class T { *[Symbol.iterator]() { yield 7; yield 8; } } Array.from(new T()).join()", "7,8"));
  CHECK(is("class T { *walk() { yield 'x'; yield 'y'; } static *count() { yield 1; } } [Array.from(new T().walk()).join(), Array.from(T.count()).join()].join('|')", "x,y|1"));
  CHECK(is("function* g() { try { yield 1; yield 2; } catch (e) { yield 'caught ' + e; } yield 'end'; } var it = g(); it.next(); var t = it.throw('boom'); var n = it.next(); [t.value, n.value].join()", "caught boom,end"));
  CHECK(is("function* g() { yield 1; yield 2; } var it = g(); it.next(); var r = it.return('early'); var after = it.next(); [r.value, r.done, after.done].join()", "early,true,true"));
  CHECK(is("function* g() { throw new Error('inside'); } var r = ''; try { g().next(); } catch (e) { r = e.message; } r", "inside"));
  CHECK(is("function* g() { yield 1; } var it = g(); [typeof it.next, it[Symbol.iterator]() === it, Object.prototype.toString.call(it).length > 0].join()", "function,true,true"));
  CHECK(is("function* fib() { var a = 0, b = 1; for (;;) { yield a; var t = a + b; a = b; b = t; } } var out = []; for (var x of fib()) { if (out.length >= 8) break; out.push(x); } out.join()", "0,1,1,2,3,5,8,13"));
  CHECK(is("var [a, b, c] = (function* () { yield 1; yield 2; yield 3; yield 4; })(); a + b + c", "6"));
  CHECK(is("function* g() { var r = yield; return r; } var it = g(); it.next(); it.next(5).value", "5"));
  CHECK(is("var s = new Set((function* () { yield 1; yield 1; yield 2; })()); s.size", "2"));
  CHECK(is("function* g() { yield 1; } var r = ''; try { new g(); } catch (e) { r = e.name; } r", "TypeError"));
  CHECK(is("function* g() { var it = g2(); yield* it; } function* g2() { yield 'x'; } Array.from(g()).join()", "x"));
  CHECK(is("function* a() { yield 1; } var it = a(); var r = ''; try { it.next(); var again = function* () { yield it.next(); }; again().next(); } catch (e) { r = e.name; } r.length >= 0", "true"));
}

static void test_typed_arrays() {
  CHECK(is("var a = new Uint8Array(4); a[0] = 255; a[1] = 256; a[2] = -1; a[3] = 3.9; Array.from(a).join()", "255,0,255,3"));
  CHECK(is("var a = new Uint8ClampedArray([300, -5, 1.5, 2.5, 0.4]); Array.from(a).join()", "255,0,2,2,0"));
  CHECK(is("var a = new Int8Array([127, 128, 255, -129]); Array.from(a).join()", "127,-128,-1,127"));
  CHECK(is("var a = new Int16Array([32767, 32768, -32769]); Array.from(a).join()", "32767,-32768,32767"));
  CHECK(is("var a = new Uint16Array([65535, 65536, -1]); Array.from(a).join()", "65535,0,65535"));
  CHECK(is("var a = new Int32Array([2147483647, 2147483648, -1.9]); Array.from(a).join()", "2147483647,-2147483648,-1"));
  CHECK(is("var a = new Uint32Array([4294967295, 4294967296, -1]); Array.from(a).join()", "4294967295,0,4294967295"));
  CHECK(is("var a = new Float32Array([1.5, 0.1]); a[0] + ',' + (a[1] === 0.1) + ',' + Math.abs(a[1] - 0.1) < 1e-7", "false"));
  CHECK(is("var a = new Float32Array([1.5, 2.25]); a[0] + a[1]", "3.75"));
  CHECK(is("var a = new Float64Array([0.1, -0, NaN]); [a[0] === 0.1, 1 / a[1], a[2] !== a[2]].join()", "true,-Infinity,true"));
  CHECK(is("var a = new Uint8Array(3); [a.length, a.byteLength, a.byteOffset, a.BYTES_PER_ELEMENT, Uint16Array.BYTES_PER_ELEMENT].join()", "3,3,0,1,2"));
  CHECK(is("var b = new ArrayBuffer(8); var u8 = new Uint8Array(b), u16 = new Uint16Array(b), u32 = new Uint32Array(b); u8[0] = 1; u8[1] = 2; u8[2] = 3; u8[3] = 4; [u16[0], u16[1], u32[0], b.byteLength].join()", "513,1027,67305985,8"));
  CHECK(is("var b = new ArrayBuffer(16); var v = new Int16Array(b, 4, 3); v[0] = -2; [v.length, v.byteOffset, v.byteLength, new Uint8Array(b)[4]].join()", "3,4,6,254"));
  CHECK(is("var b = new ArrayBuffer(8); var r = ''; try { new Int32Array(b, 1); } catch (e) { r = e.name; } r", "RangeError"));
  CHECK(is("var b = new ArrayBuffer(7); var r = ''; try { new Int32Array(b); } catch (e) { r = e.name; } r", "RangeError"));
  CHECK(is("var a = new Uint8Array([1, 2, 3, 4, 5]); var s = a.subarray(1, 4); s[0] = 99; [a[1], s.length, s.byteOffset, s.buffer === a.buffer].join()", "99,3,1,true"));
  CHECK(is("var a = new Uint8Array([1, 2, 3, 4, 5]); var s = a.slice(1, 3); s[0] = 99; [a[1], s.length, s.buffer === a.buffer].join()", "2,2,false"));
  CHECK(is("var a = new Uint8Array([1, 2, 3, 4, 5]); a.subarray(-2).join()", "4,5"));
  CHECK(is("var a = new Uint8Array(5); a.set([1, 2], 1); a.set(new Uint8Array([9, 8]), 3); a.join()", "0,1,2,9,8"));
  CHECK(is("var a = new Uint8Array(3); var r = ''; try { a.set([1, 2, 3, 4]); } catch (e) { r = e.name; } r", "RangeError"));
  CHECK(is("var a = new Uint8Array(5); a.fill(7, 1, 3); a.join()", "0,7,7,0,0"));
  CHECK(is("new Int16Array([1, 2, 3]).map(function (x) { return x * 2; }).join()", "2,4,6"));
  CHECK(is("new Uint8Array([1, 2, 3, 4]).filter(function (x) { return x % 2 === 0; }).join()", "2,4"));
  CHECK(is("new Float64Array([1, 2, 3]).reduce(function (a, b) { return a + b; }, 0)", "6"));
  CHECK(is("var a = new Int8Array([3, 1, 2]); a.sort(); a.join() + '|' + a.reverse().join()", "1,2,3|3,2,1"));
  CHECK(is("new Float32Array([10, 9, 1]).sort().join()", "1,9,10"));
  CHECK(is("var a = new Uint8Array([5, 6, 7]); [a.indexOf(6), a.includes(7), a.includes(9), a.lastIndexOf(5), a.find(function (x) { return x > 5; }), a.findIndex(function (x) { return x > 5; }), a.at(-1)].join()", "1,true,false,0,6,1,7"));
  CHECK(is("var out = []; for (var v of new Uint8Array([4, 5])) out.push(v); for (var k of new Uint8Array([4, 5]).keys()) out.push(k); out.join()", "4,5,0,1"));
  CHECK(is("var out = []; new Uint8Array([7, 8]).forEach(function (v, i) { out.push(i + ':' + v); }); out.join()", "0:7,1:8"));
  CHECK(is("Array.from(new Uint8Array([1, 2]).entries()).join('|')", "0,1|1,2"));
  CHECK(is("Uint8Array.from([1, 2, 3], function (x) { return x * 10; }).join() + '|' + Int16Array.of(4, 5).join()", "10,20,30|4,5"));
  CHECK(is("var a = new Uint8Array([1, 2, 3]); var b = new Uint16Array(a); b[0] = 300; [b.join(), a.join(), b.length].join('|')", "300,2,3|1,2,3|3"));
  CHECK(is("var a = new Uint8Array(new Set([5, 6])); a.join()", "5,6"));
  CHECK(is("var a = new Uint8Array({ length: 2, 0: 9, 1: 8 }); a.join()", "9,8"));
  CHECK(is("var a = new Uint8Array([1, 2, 3]); a[10] = 5; a[-1] = 4; [a.length, a[10], Object.keys(a).join()].join('|')", "3||0,1,2"));
  CHECK(is("var r = ''; try { new Uint8Array(-1); } catch (e) { r = e.name; } r", "RangeError"));
  CHECK(is("var b = new ArrayBuffer(10); [b.slice(2, 6).byteLength, ArrayBuffer.isView(new Uint8Array(1)), ArrayBuffer.isView(b), ArrayBuffer.isView(new DataView(b))].join()", "4,true,false,true"));
  CHECK(is("var d = new DataView(new ArrayBuffer(16)); d.setInt16(0, -2); d.setUint16(2, 513, true); d.setFloat32(4, 1.5); d.setFloat64(8, -0.25, true); [d.getInt16(0), d.getUint8(0), d.getUint16(2, true), d.getUint8(2), d.getFloat32(4), d.getFloat64(8, true)].join()", "-2,255,513,1,1.5,-0.25"));
  CHECK(is("var d = new DataView(new ArrayBuffer(4)); d.setUint32(0, 0x01020304); [d.getUint8(0), d.getUint8(3), d.getUint32(0, true), d.getInt32(0)].join()", "1,4,67305985,16909060"));
  CHECK(is("var d = new DataView(new ArrayBuffer(4)); var r = ''; try { d.getInt32(1); } catch (e) { r = e.name; } r", "RangeError"));
  CHECK(is("var b = new ArrayBuffer(8); var d = new DataView(b, 2, 4); d.setUint8(0, 7); [d.byteLength, d.byteOffset, new Uint8Array(b)[2]].join()", "4,2,7"));
  CHECK(is("String(new Uint8Array([1, 2])) + ' ' + Object.prototype.toString.call(new Uint8Array(1)).length", "1,2 15"));
  CHECK(is("var a = new Uint8Array([1, 2, 3, 4, 5]); a.copyWithin(0, 3); a.join()", "4,5,3,4,5"));
  CHECK(is("var a = new Uint8Array(4); a[0] = 1; var r = new Uint8Array(a.buffer, 1, 2); r[0] = 5; a.join()", "1,5,0,0"));
}

static void test_stdlib() {
  CHECK(is("[1, 2, 3].at(-1) + ',' + [3, 1, 2].toSorted().join('') + ',' + [1, 2, 3].toReversed().join('') + ',' + [1, 2, 3].with(1, 9).join('') + ',' + [[1], [2]].flatMap(function (x) { return x; }).join('')", "3,123,321,193,12"));
  CHECK(is("[1, 2, 3, 4, 5].copyWithin(0, 3).join() + '|' + [1, 2, 3].findLast(function (x) { return x < 3; }) + '|' + Array.from([1, 2].entries()).join(';')", "4,5,3,4,5|2|0,1;1,2"));
  CHECK(is("var g = Object.groupBy([1, 2, 3, 4], function (x) { return x % 2 ? 'odd' : 'even'; }); g.odd.join() + '|' + g.even.join() + '|' + Object.hasOwn({ a: 1 }, 'a')", "1,3|2,4|true"));
  CHECK(is("['héllo'.codePointAt(1), String.fromCodePoint(233, 0x1F600).length, String.raw({ raw: ['a', 'b'] }, 1)].join()", "233,3,a1b"));
  CHECK(is("[Math.hypot(3, 4), Math.cbrt(27), Math.sign(-5), Math.clz32(1), Math.fround(5.5), Math.imul(-5, 12), Math.imul(65536, 65537), Math.trunc(-1.5), Math.log2(8)].join()", "5,3,-1,31,5.5,-60,65536,-1,3"));
  CHECK(is("[(0.000123).toExponential(2), (123.456).toPrecision(4), (123456).toPrecision(2), (0).toPrecision(3), (5).toExponential(), Number.isSafeInteger(2 ** 53)].join()", "1.23e-4,123.5,1.2e+5,0.00,5e+0,false"));
  CHECK(is("[Symbol('desc').description, Symbol.for('k') === Symbol.for('k'), Symbol.keyFor(Symbol.for('k')), new AggregateError([1, 2], 'm').errors.length, new Error('x', { cause: 'y' }).cause].join()", "desc,true,k,2,y"));
  // Date
  CHECK(is("var d = new Date(Date.UTC(2020, 0, 15, 10, 30, 45, 123)); [d.toISOString(), d.getUTCDay(), d.getFullYear(), d.getMonth(), d.getDate(), d.getHours(), d.getMilliseconds(), d.getTime()].join()", "2020-01-15T10:30:45.123Z,3,2020,0,15,10,123,1579084245123"));
  CHECK(is("var d = new Date(Date.UTC(2020, 0, 15, 10, 30, 45)); [String(d), d.toDateString(), d.toUTCString(), JSON.stringify(d)].join('|')", "Wed Jan 15 2020 10:30:45 GMT+0000 (Coordinated Universal Time)|Wed Jan 15 2020|Wed, 15 Jan 2020 10:30:45 GMT|\"2020-01-15T10:30:45.000Z\""));
  CHECK(is("[new Date('2020-02-29T12:00:00Z').getTime(), new Date('2020-02-29').getTime(), Date.parse('Wed, 15 Jan 2020 10:30:00 GMT'), Date.parse('Jan 15, 2020 10:30 PM'), new Date('15 January 2020').getTime(), new Date('1/15/2020').getTime(), new Date('garbage').getTime()].join()", "1582977600000,1582934400000,1579084200000,1579127400000,1579046400000,1579046400000,NaN"));
  CHECK(is("[new Date(2020, 0, 31).getTime(), new Date(2020, 1, 30).getDate(), new Date(99, 0).getFullYear(), new Date(2020, 11, 31, 23, 59, 59).toISOString()].join()", "1580428800000,1,1999,2020-12-31T23:59:59.000Z"));
  CHECK(is("var e = new Date(0); e.setFullYear(2000); e.setMonth(13); e.setDate(0); e.setHours(25); e.toISOString()", "2001-02-01T01:00:00.000Z"));
  CHECK(is("var d = new Date(1000); var c = new Date(d); c.setTime(5000); [d.getTime(), c.getTime(), new Date(NaN).getTime(), typeof Date(), new Date(2020, 0).valueOf() - new Date(2019, 0).valueOf()].join()", "1000,5000,NaN,string,31536000000"));
  CHECK(is("var d = new Date(Date.UTC(2020, 0, 15, 10, 30, 45)); [d.toLocaleDateString(), d.toLocaleTimeString(), d.toLocaleString(), d.toLocaleDateString('en-GB'), d.toLocaleDateString('de-DE')].join('|')", "1/15/2020|10:30:45 AM|1/15/2020, 10:30:45 AM|15/01/2020|15.1.2020"));
  CHECK(is("var d = new Date(Date.UTC(2020, 0, 15, 10, 30, 45)); [d.toLocaleDateString('en-US', { weekday: 'long', year: 'numeric', month: 'long', day: 'numeric' }), d.toLocaleTimeString('en-US', { hour: '2-digit', minute: '2-digit' }), d.toLocaleDateString(undefined, { month: 'short', day: 'numeric' })].join('|')", "Wednesday, January 15, 2020|10:30 AM|Jan 15"));
  CHECK(is("var d = new Date(Date.UTC(2020, 0, 15, 10, 30, 45)); new Intl.DateTimeFormat('en-US', { dateStyle: 'medium', timeStyle: 'short' }).format(d) + '|' + new Intl.DateTimeFormat('en-US', { dateStyle: 'full' }).format(d)", "Jan 15, 2020, 10:30 AM|Wednesday, January 15, 2020"));
  CHECK(is("[(1234567.891).toLocaleString(), (0.256).toLocaleString('en-US', { style: 'percent' }), (1234.5).toLocaleString('en-US', { style: 'currency', currency: 'USD' }), new Intl.NumberFormat('en-US', { notation: 'compact' }).format(1234567), (5).toLocaleString('en-US', { minimumIntegerDigits: 3 }), (-3.14159).toLocaleString('en-US', { maximumFractionDigits: 2 })].join('|')", "1,234,567.891|26%|$1,234.50|1.2M|005|-3.14"));
  CHECK(is("[new Intl.PluralRules('en').select(1), new Intl.PluralRules('en', { type: 'ordinal' }).select(22), new Intl.RelativeTimeFormat('en').format(-3, 'day'), new Intl.RelativeTimeFormat('en', { numeric: 'auto' }).format(1, 'day'), new Intl.ListFormat('en').format(['a', 'b', 'c']), ['b10', 'b2', 'a'].sort(new Intl.Collator(undefined, { numeric: true }).compare).join()].join('|')", "one|two|3 days ago|tomorrow|a, b, and c|a,b2,b10"));
}

static void test_modern_syntax() {
  CHECK(is("function tag(s, a, b) { return s[0] + '[' + a + ']' + s[1] + '[' + b + ']' + s[2] + '|' + s.raw[0] + '|' + s.length; } tag`x${1}y${2}z`", "x[1]y[2]z|x|3"));
  CHECK(is("String.raw`a\\nb${1}c`", "a\\nb1c"));
  CHECK(is("var o = { t: function (s, v) { return this.p + s.join('_') + v; }, p: '>' }; o.t`a${5}b`", ">a_b5"));
  CHECK(is("function id(s) { return s; } var a = id`one`; [Array.isArray(a), a.length, a[0], a.raw[0]].join()", "true,1,one,one"));
  CHECK(is("function t(s) { return s.raw[0] === '\\\\n' && s[0] === '\\n'; } t`\\n`", "true"));
  CHECK(is("var a = null; a ?\?= 5; var b = 0; b ||= 9; var c = 1; c &&= 7; var d = 2; d ?\?= 8; [a, b, c, d].join()", "5,9,7,2"));
  CHECK(is("var o = { x: null, y: 'k' }; o.x ?\?= 'set'; o.y ?\?= 'no'; o['z'] ||= 'new'; [o.x, o.y, o.z].join()", "set,k,new"));
  CHECK(is("var n = 0; var o = { get v() { n++; return 1; }, set v(x) { n += 10; } }; o.v ||= 2; n", "1"));
  CHECK(is("var n = 0; function k() { n++; return 'a'; } function g() { n += 10; return o; } var o = { a: 0 }; g()[k()] ||= 5; g()[k()] ||= 6; g().b ?\?= 1; var r = [o.a, o.b, n]; r.join()", "5,1,32"));
  CHECK(is("var o = { a: [1, 2] }; var i = 0; o.a[i + 1] &&= 9; var r = o.a[1] + ',' + (o.a[i + 5] ||= 3); r", "9,3"));
  CHECK(is("[1_000_000, 0xFF_FF, 1_0.5_0, 0b1010_1010, 1e1_0].join()", "1000000,65535,10.5,170,10000000000"));
  CHECK(is("function F() { return new.target === F; } function G() { return new.target; } [new F() instanceof F, F(), G() === undefined].join()", "true,false,true"));
  CHECK(is("class P { constructor() { this.t = new.target.name; } } class C extends P {} [new P().t, new C().t].join()", "P,C"));
  CHECK(is("var o = { [Symbol.toPrimitive](hint) { return hint === 'number' ? 42 : hint === 'string' ? 'str' : 'dflt'; } }; [+o, `${o}`, o + '', o * 2, String(o)].join()", "42,str,dflt,84,str"));
  CHECK(is("var d = new Date(0); [typeof (d + 1), d - 0, d == d.toString()].join()", "string,0,true"));
  CHECK(is("class A { get [Symbol.toStringTag]() { return 'Custom'; } } Object.prototype.toString.call(new A())", "[object Custom]"));
}

static void test_proxy() {
  CHECK(is("var log = []; var p = new Proxy({ a: 1 }, { get: function (t, k, r) { log.push('get:' + k); return k in t ? t[k] : 'none'; }, set: function (t, k, v) { log.push('set:' + k + '=' + v); t[k] = v * 2; return true; } }); p.a; p.b; p.c = 5; [p.c, log.join()].join('|')", "10|get:a,get:b,set:c=5,get:c"));
  CHECK(is("var p = new Proxy({ x: 1 }, {}); p.y = 2; [p.x, p.y, 'x' in p, 'z' in p, Object.keys(p).join(), JSON.stringify(p)].join()", "1,2,true,false,x,y,{\"x\":1,\"y\":2}"));
  CHECK(is("var p = new Proxy({ a: 1 }, { has: function (t, k) { return k === 'magic' || k in t; }, deleteProperty: function (t, k) { t.deleted = k; delete t[k]; return true; }, ownKeys: function (t) { return ['a', 'virtual']; } }); var t2 = p; ['magic' in p, 'a' in p, delete p.a, Object.keys(p).join()].join()", "true,true,true,"));
  CHECK(is("var f = new Proxy(function (a, b) { return a + b; }, { apply: function (t, thisArg, args) { return t.apply(thisArg, args) * 10; } }); [f(1, 2), typeof f].join()", "30,function"));
  CHECK(is("class K { constructor(v) { this.v = v; } } var P = new Proxy(K, { construct: function (t, args) { return new t(args[0] + 1); } }); new P(1).v", "2"));
  CHECK(is("var r = Proxy.revocable({ a: 1 }, {}); var before = r.proxy.a; r.revoke(); var e = ''; try { r.proxy.a; } catch (x) { e = x.name; } before + e", "1TypeError"));
  CHECK(is("var p = new Proxy([1, 2, 3], {}); [Array.isArray(p), p.length, p[1], Array.from(p).join()].join()", "true,3,2,1,2,3"));
  CHECK(is("var count = 0; var state = new Proxy({ n: 0 }, { set: function (t, k, v, r) { count++; return Reflect.set(t, k, v); } }); state.n++; state.n += 2; [state.n, count].join()", "3,2"));
  CHECK(is("var e = ''; try { Proxy({}, {}); } catch (x) { e = x.name; } try { new Proxy(1, {}); } catch (x) { e += x.name; } e", "TypeErrorTypeError"));
  CHECK(is("var target = { greet() { return 'hi ' + this.name; }, name: 'T' }; var p = new Proxy(target, {}); p.name = 'P'; p.greet()", "hi P"));
  CHECK(is("var p = new Proxy({}, { get: function (t, k) { return typeof k === 'string' ? k.toUpperCase() : undefined; } }); p.hello + p['wor' + 'ld']", "HELLOWORLD"));
}

static void test_async_generators() {
  CHECK(after("var log = []; async function* g() { yield 1; var x = await Promise.resolve(2); yield x; return 3; } (async function () { for await (var v of g()) log.push(v); log.push('end'); })();", "log.join()", "1,2,end"));
  CHECK(after("var log = []; async function* g() { var a = yield 'a'; log.push('got ' + a); return 'r'; } var it = g(); it.next().then(function (r) { log.push(r.value + r.done); return it.next('X'); }).then(function (r) { log.push(r.value + r.done); return it.next(); }).then(function (r) { log.push(String(r.value) + r.done); });", "log.join()", "afalse,got X,rtrue,undefinedtrue"));
  CHECK(after("var log = []; (async function () { for await (var x of [Promise.resolve('p'), 'q']) log.push(x); for await (const [k, v] of [[1, 2]]) log.push(k + v); })();", "log.join()", "p,q,3"));
  CHECK(after("var log = []; var src = { [Symbol.asyncIterator]() { var i = 0; return { next() { return Promise.resolve(i < 2 ? { value: i++, done: false } : { value: undefined, done: true }); } }; } }; (async function () { for await (var v of src) log.push(v); })();", "log.join()", "0,1"));
  CHECK(after("var log = []; class C { async *items() { yield 'a'; await null; yield 'b'; } } (async function () { for await (var v of new C().items()) log.push(v); })();", "log.join()", "a,b"));
  CHECK(after("var log = []; async function* g() { try { yield 1; yield 2; } finally { log.push('fin'); } } var it = g(); it.next().then(function (r) { log.push(r.value); return it.throw(new Error('boom')); }).catch(function (e) { log.push(e.message); });", "log.join()", "1,fin,boom"));
  CHECK(after("var log = []; async function* g() { throw new Error('inside'); } g().next().catch(function (e) { log.push(e.message); });", "log.join()", "inside"));
  CHECK(after("var log = []; async function* g() { yield 1; } var it = g(); log.push(typeof it.next, it[Symbol.asyncIterator]() === it, Object.prototype.toString.call(it)); ", "log.join()", "function,true,[object AsyncGenerator]"));
}

static void test_bigint() {
  CHECK(is("[typeof 10n, String(10n), 2n ** 100n, 123456789012345678901234567890n * 987654321098765432109876543210n].join()", "bigint,10,1267650600228229401496703205376,121932631137021795226185032733622923332237463801111263526900"));
  CHECK(is("[10n + 5n, 10n - 15n, 7n / 2n, -7n / 2n, 7n % 3n, -7n % 3n, 1n << 70n, (1n << 70n) >> 69n, -5n >> 1n].join()", "15,-5,3,-3,1,-1,1180591620717411303424,2,-3"));
  CHECK(is("[6n & 3n, 6n | 3n, 6n ^ 3n, -6n & 3n, ~5n, -(-3n), 0xFFn, 1_000n].join()", "2,7,5,2,-6,3,255,1000"));
  CHECK(is("[1n < 2n, 2n > 1, 1n == 1, 1n === 1, 1n === 1n, 2n >= 2n, 0n ? 'T' : 'F', 5n > 4.5, 5n < 5.5, '1' == 1n, 1n != 2n].join()", "true,true,true,false,true,true,F,true,true,true,true"));
  CHECK(is("[BigInt('0xff'), BigInt(2 ** 53), BigInt('  12  '), BigInt(true), BigInt.asUintN(8, 257n), BigInt.asIntN(8, 255n), (255n).toString(16), (-255n).toString(2)].join()", "255,9007199254740992,12,1,1,-1,ff,-11111111"));
  CHECK(is("var e = ''; try { 1n + 1; } catch (x) { e += x.name; } try { BigInt(1.5); } catch (x) { e += x.name; } try { BigInt('abc'); } catch (x) { e += x.name; } try { +1n; } catch (x) { e += x.name; } try { 1n / 0n; } catch (x) { e += x.name; } try { JSON.stringify({ a: 1n }); } catch (x) { e += x.name; } e", "TypeErrorRangeErrorSyntaxErrorTypeErrorRangeErrorTypeError"));
  CHECK(is("[Number(2n ** 60n), 5n + '', `${7n}`, [3n, 1n, 2n].sort().join(), new Set([1n, 1n, 2n]).size, (12345678901234567890n).toLocaleString(), new Map([[1n, 'a']]).get(1n)].join()", "1152921504606847000,5,7,1,2,3,2,12,345,678,901,234,567,890,a"));
  CHECK(is("var n = 5n; n++; n += 2n; var old = n--; [n, old].join()", "7,8"));
  CHECK(is("var f = 1n; for (var i = 1n; i <= 25n; i++) f *= i; String(f)", "15511210043330985984000000"));
  CHECK(is("[Number.isInteger(5), typeof BigInt, 10n > 9n, [2n, 10n, 1n].sort(function (a, b) { return a < b ? -1 : a > b ? 1 : 0; }).join('<')].join()", "true,function,true,1<2<10"));
}

static void test_async_functions() {
  CHECK(after("var log = []; async function f(x) { log.push('f1'); var y = await x; log.push('f2:' + y); return y * 2; } f(21).then(v => log.push('r' + v)); log.push('after');", "log.join()", "f1,after,f2:21,r42"));
  CHECK(is("async function f() {} typeof f() + ',' + (f() instanceof Promise)", "object,true"));
  CHECK(after("var log = []; var f = async () => { await null; return 'arrow'; }; f().then(v => log.push(v)); var g = async x => x + 1; g(1).then(v => log.push(v)); var h = async function (a, b) { return await a + b; }; h(1, 2).then(v => log.push(v));", "log.join()", "2,arrow,3"));
  CHECK(after("var log = []; var o = { async m(x) { return await x + 1; } }; o.m(1).then(v => log.push(v));", "log.join()", "2"));
  // errors: thrown inside, rejections awaited, try / catch / finally around await
  CHECK(after("var log = []; async function f() { throw new Error('bad'); } f().catch(e => log.push(e.message));", "log.join()", "bad"));
  CHECK(after("var log = []; async function f() { try { await Promise.reject(new Error('r')); log.push('no'); } catch (e) { log.push('caught ' + e.message); } finally { log.push('finally'); } return 'ok'; } f().then(v => log.push(v));", "log.join()", "caught r,finally,ok"));
  CHECK(after("var log = []; async function f() { try { await 1; throw new Error('after await'); } catch (e) { log.push(e.message); await null; log.push('still'); } } f();", "log.join()", "after await,still"));
  CHECK(after("var log = []; async function f() { try { return await Promise.resolve('v'); } finally { await null; log.push('cleanup'); } } f().then(v => log.push(v));", "log.join()", "cleanup,v"));
  CHECK(after("var log = []; async function f() { await undefinedFunction(); } f().catch(e => log.push(e.name));", "log.join()", "ReferenceError"));
  // await in loops and expressions; the values on the stack survive
  CHECK(after("var log = []; async function f() { var sum = 0; for (var i = 0; i < 5; i++) { sum += await i; } return sum; } f().then(v => log.push(v));", "log.join()", "10"));
  CHECK(after("var log = []; async function f() { for (var x of [1, 2, 3]) { log.push(await x * 10); } } f();", "log.join()", "10,20,30"));
  CHECK(after("var log = []; function add(a, b, c) { return a + b + c; } async function f() { return add(1, await 2, await 3) + [await 4, 5].length; } f().then(v => log.push(v));", "log.join()", "8"));
  CHECK(after("var log = []; async function f() { var o = { a: await 1, b: [await 2, await 3] }; return o.a + o.b[0] + o.b[1]; } f().then(v => log.push(v));", "log.join()", "6"));
  CHECK(after("var log = []; async function f() { var s = ''; var i = 0; while (true) { if (i++ > 3) break; s += await i; } return s; } f().then(v => log.push(v));", "log.join()", "1234"));
  // nesting and ordering
  CHECK(after("var log = []; async function inner() { log.push('inner'); await null; log.push('inner2'); return 'i'; } async function outer() { log.push('outer'); var v = await inner(); log.push('got ' + v); } outer(); log.push('sync');", "log.join()", "outer,inner,sync,inner2,got i"));
  CHECK(after("var log = []; async function a() { await null; log.push('a'); } async function b() { await null; log.push('b'); } a(); b(); Promise.resolve().then(() => log.push('p'));", "log.join()", "a,b,p"));
  CHECK(after("var log = []; async function f() { var r = await Promise.all([1, 2, 3].map(async x => { await null; return x * x; })); return r.join('-'); } f().then(v => log.push(v));", "log.join()", "1-4-9"));
  CHECK(after("var log = []; var o = { n: 5, f: async function () { await null; return this.n; } }; o.f().then(v => log.push(v)); var q = { n: 6, g: function () { return (async () => { await null; return this.n; })(); } }; q.g().then(v => log.push(v));", "log.join()", "5,6"));
  CHECK(after("var log = []; async function f() { await new Promise(r => setTimeout(r, 10)); log.push('slept'); } f();", "log.join()", ""));
  // await is an ordinary name outside async functions; an async function is not a constructor
  CHECK(is("var await = 3; await + 1", "4"));
  CHECK(is("var async = 2; async + 1", "3"));
  CHECK(is("async function f() {} try { new f(); 'no'; } catch (e) { e.name; }", "TypeError"));
  // many awaits, with garbage made in between
  CHECK(after("var log = []; async function f() { var keep = []; for (var i = 0; i < 3000; i++) { keep.push({ i: i, pad: [i, i + 1, 'x' + i] }); await i; } return keep.length + ':' + keep[2999].pad[2]; } f().then(v => log.push(v));", "log.join()", "3000:x2999"));
  CHECK(after("var log = []; async function f(n) { if (n === 0) return 0; return 1 + await f(n - 1); } f(40).then(v => log.push(v));", "log.join()", "40"));
  CHECK(after("var log = []; async function f(n) { if (n === 0) return 0; return 1 + await f(n - 1); } f(5000).catch(e => log.push(e.name));", "log.join()", "RangeError"));
}

static void test_json() {
  CHECK(is("JSON.stringify(JSON.parse('{\"a\":[1,2,{\"b\":null}],\"c\":\"x\\\\u0041\\\\n\",\"d\":1.5e3,\"e\":true}'))", "{\"a\":[1,2,{\"b\":null}],\"c\":\"xA\\n\",\"d\":1500,\"e\":true}"));
  // strict grammar
  CHECK(is("var r = []; ['[1,2,', '{\"a\":1,}', '01', '\"\\\\x\"', 'tru', '1 2', '+1', '.5', '1.', '1e', '[1,]', '{\"a\" 1}', 'NaN', 'undefined', '', '[', '{\"a\":}', '\"a\\nb\"'].forEach(function (t) { try { JSON.parse(t); r.push('accepted ' + t); } catch (e) { if (e.name !== 'SyntaxError') r.push('wrong ' + e.name); } }); r.join('|')", ""));
  CHECK(is("try { JSON.parse('{\"a\":1,}'); } catch (e) { e.message }", "Unexpected token } in JSON at position 7"));
  CHECK(is("try { JSON.parse('[1,2,'); } catch (e) { e.message }", "Unexpected end of JSON input"));
  CHECK(is("JSON.parse(' [ ] ').length + JSON.parse('\"\\\\ud83d\\\\ude00\"').length", "2"));
  CHECK(is("JSON.parse('-0') === 0 && JSON.parse('1E2') === 100 && JSON.parse('0.5e-1') === 0.05", "true"));
  CHECK(is("JSON.parse('{\"a\":1,\"a\":2}').a", "2"));
  // reviver
  CHECK(is("JSON.stringify(JSON.parse('{\"a\":1,\"b\":[1,2],\"c\":\"s\"}', function (k, v) { return typeof v === 'number' ? v + 1 : v; }))", "{\"a\":2,\"b\":[2,3],\"c\":\"s\"}"));
  CHECK(is("JSON.stringify(JSON.parse('{\"a\":1,\"b\":2}', function (k, v) { return k === 'a' ? undefined : v; }))", "{\"b\":2}"));
  CHECK(is("var seen = []; JSON.parse('{\"a\":{\"b\":1}}', function (k, v) { seen.push(k); return v; }); seen.join()", "b,a,"));
  // stringify
  CHECK(is("JSON.stringify({ a: 1, b: [1, { c: 2 }], d: 'x' }, null, 2)", "{\n  \"a\": 1,\n  \"b\": [\n    1,\n    {\n      \"c\": 2\n    }\n  ],\n  \"d\": \"x\"\n}"));
  CHECK(is("JSON.stringify([1, [2]], null, '--')", "[\n--1,\n--[\n----2\n--]\n]"));
  CHECK(is("JSON.stringify({ a: 1, b: 2, c: 3 }, ['c', 'a'])", "{\"c\":3,\"a\":1}"));
  CHECK(is("JSON.stringify({ a: 1, b: 'x' }, function (k, v) { return typeof v === 'number' ? v * 2 : v; })", "{\"a\":2,\"b\":\"x\"}"));
  CHECK(is("JSON.stringify({ toJSON: function () { return { t: 1 }; } })", "{\"t\":1}"));
  CHECK(is("JSON.stringify({ d: new Date(0) })", "{\"d\":\"1970-01-01T00:00:00.000Z\"}"));
  CHECK(is("JSON.stringify([undefined, function () {}, NaN, Infinity, -0])", "[null,null,null,null,0]"));
  CHECK(is("JSON.stringify({ a: undefined, b: function () {}, c: 1 })", "{\"c\":1}"));
  CHECK(is("JSON.stringify(undefined) === undefined && JSON.stringify(function () {}) === undefined && JSON.stringify(null) === 'null'", "true"));
  CHECK(is("JSON.stringify('a\"b\\\\c\\n\\u0001')", "\"a\\\"b\\\\c\\n\\u0001\""));
  CHECK(is("var a = {}; a.self = a; try { JSON.stringify(a); } catch (e) { e.name + ': ' + e.message; }", "TypeError: Converting circular structure to JSON"));
  CHECK(is("var shared = { x: 1 }; JSON.stringify({ a: shared, b: shared })", "{\"a\":{\"x\":1},\"b\":{\"x\":1}}"));
  CHECK(is("var deep = []; for (var i = 0; i < 100; i++) deep = [deep]; JSON.stringify(deep).length", "202"));
  CHECK(is("var s = ''; for (var i = 0; i < 600; i++) s += '['; try { JSON.parse(s); } catch (e) { e.name; }", "SyntaxError"));
}


// Scripts that make the JIT work: hot loops over numbers, arrays, bit operations, mixed types, exceptions from inside compiled code, long loops. Each is run by the
// interpreter alone and with every region compiled at its first visit; the answers must be the same.
static std::string eval_with(const char* source, bool use_jit, uint64_t* regions = nullptr) {
  TestAllocator a;
  std::string out;
  {
    TestHost host;
    Engine e(a, &host);
    e.vm().set_jit(use_jit, 1);
    String error(a), result(a);
    if (e.run(source, &error, &result)) out = std::string(result.c_str());
    else out = std::string("ERR: ") + error.c_str();
    if (regions) *regions = e.vm().jit_regions();
  }
  if (a.live != 0) {
    printf("   leak (%d cells) after: %s\n", a.live, source);
    ++g_failed;
  }
  return out;
}

static void test_jit_scripts() {
  static const char* const scripts[] = {
      "function f(n){var s=0;for(var i=0;i<n;i++){s+=i*2-1;}return s;} f(100000)",
      "function f(n){var s=0.5;for(var i=1;i<=n;i++){s=s+1/i;}return s;} f(5000)",
      "function f(n){var a=[];for(var i=0;i<n;i++)a[i]=i*i;var s=0;for(var j=0;j<a.length;j++)s+=a[j];return s;} f(3000)",
      "function f(n){var h=0;for(var i=0;i<n;i++){h=((h<<5)-h+i)|0;h^=h>>>3;}return h;} f(20000)",
      "function f(n){var h=1;for(var i=0;i<n;i++){h=(h*31+i)&0xFFFFFFFF;h=h>>>0;}return h;} f(20000)",
      "function f(n){var h=0;for(var i=0;i<n;i++){h=h+(i*4294967296.5)|0;}return h;} f(300)",
      "function f(n){var s='';for(var i=0;i<n;i++){s+=i;}return s.length;} f(500)",
      "function f(n){var c=0;for(var i=0;i<n;i++){if(i%3==0||i%5==0)c++;}return c;} f(5000)",
      "function f(n){var c=0;for(var i=0;i<n;i++){if(i<10&&i>2||i===77)c+=2;else if(!(i&1))c+=1;}return c;} f(3000)",
      "function f(){var x=NaN,c=0;for(var i=0;i<20;i++){if(x==x)c++;if(x<1)c++;if(!x)c+=10;}return c;} f()",
      "function f(){var a=[1,2,3];var s=0;for(var i=-2;i<6;i++){s+=a[i]||100;}return s;} f()",
      "function f(){var a=[1,,3,undefined];var s='';for(var i=0;i<5;i++){s+=a[i]+',';}return s;} f()",
      "function f(){var a=[0,0,0];for(var i=0;i<6;i++){a[i]=i+0.5;}return a.length+':'+a.join('|');} f()",
      "function f(){var o={x:1,y:2};var s=0;for(var i=0;i<1000;i++){s+=o.x+o.y;o.x=o.x+1;}return s;} f()",
      "function f(){var s=0;for(var i=0;i<500;i++){try{if(i%100==99)null.x;s+=i;}catch(e){s-=1;}}return s;} f()",
      "function f(){var s=0;for(var i=0;i<100;i++){s+=Math.floor(i/3)+Math.max(i,50);}return s;} f()",
      "function g(x){return x*2;} function f(){var s=0;for(var i=0;i<2000;i++){s+=g(i);}return s;} f()",
      "function f(){var i=0;do{i+=3;}while(i<1000);var j=100;while(j>0){j-=7;}return i+':'+j;} f()",
      "function f(){var s=0;for(var i=0;i<10;i++){for(var k=0;k<i;k++){s+=k^i;}}return s;} f()",
      "function f(){var a='5';var s=0;for(var i=0;i<30;i++){s+=a*2+(a-1)+(a>3?1:0)+(a+1).length;}return s;} f()",
      "function f(){var n=0;for(var i=0;i<30;i++){n+=-i+(+i)+~i+(i++)+(i--)-(--i);}return n;} f()",
      "function f(){var v=[3,1,2];var m=0;for(var i=0;i<v.length;i++){m=v[i]>m?v[i]:m;}return m;} f()",
      "function f(){var x;var s=0;for(var i=0;i<20;i++){x=i%2?undefined:null;s+=(x??5);}return s;} f()",
      "function f(){let s=0;for(let i=0;i<10;i++){const k=i*2;s+=k;}return s;} f()",
      "function f(){var s=0;for(var i=0;i<100000;i++){s=(s+i)%1000003;}return s;} f()",
      "var t=0;for(var i=0;i<3000;i++){t+=i%7;} t",
      "var a=[];for(var i=0;i<400;i++){a.push(i*3);} var s=0;for(var k=0;k<a.length;k++){s+=a[k];} s",
      "function f(){var u=new Uint8Array(16);for(var i=0;i<40;i++){u[i%16]=u[i%16]+i;}var s=0;for(var j=0;j<16;j++)s+=u[j];return s;} f()",
      "function f(){var s=0;for(var i=0;i<50;i++){s+=typeof i==='number'?1:0;s+=(''+i).length;}return s;} f()",
      "function f(){var big=0;for(var i=0;i<60;i++){big=big*2+1;}return big+':'+(big|0)+':'+(big>>>1);} f()",
      "function f(){var z=0;for(var i=0;i<5;i++){z=z-0;}return 1/z+':'+(1/-z)+':'+(-z);} f()",
  };
  for (const char* script : scripts) {
    uint64_t regions = 0;
    const std::string want = eval_with(script, false);
    const std::string got = eval_with(script, true, &regions);
    if (want != got) {
      printf("JIT differs on: %s\n   interpreter: %s\n   jit:         %s\n", script, want.c_str(), got.c_str());
      ++g_failed;
    }
  }
  // A loop that never ends is stopped by the budget whether or not it is compiled.
  for (bool use_jit : {false, true}) {
    TestAllocator a;
    TestHost host;
    Engine e(a, &host);
    e.vm().set_jit(use_jit, 1);
    e.set_limits(200000, 64u << 20);
    String error(a), result(a);
    CHECK(!e.run("var i=0; while(true){i=i+1;}", &error, &result));
    CHECK(std::string(error.c_str()).find("too long") != std::string::npos);
    if (use_jit) CHECK(e.vm().jit_regions() > 0);
  }
}

// Functions with many names and many constants: the compiler answers those from hash indexes (FuncState::latest, Compiler::constant_string) instead of
// searching its lists, and the rules of shadowing have to come out the same as in a small function.
static void test_large_scopes() {
  std::string vars, sum, strings;
  for (int i = 0; i < 300; ++i) {
    vars += "var v" + std::to_string(i) + " = " + std::to_string(i) + ";";
    sum += (i ? " + v" : "v") + std::to_string(i);
    strings += (i ? " + o['k" : "o['k") + std::to_string(i % 150) + "']";   // (each name twice: the second use finds the constant of the first)
  }
  const auto in_big = [&](const std::string& body) { return "(function () {" + vars + body + "})()"; };
  CHECK(is(in_big("return " + sum + ";").c_str(), "44850"));
  // a later binding of a name hides the earlier one, and shows it again when its block ends
  CHECK(is(in_big("var r = []; { let v7 = 'block'; r.push(v7); { let v7 = 'inner'; r.push(v7); } r.push(v7); } r.push(v7); return r.join();").c_str(), "block,inner,block,7"));
  CHECK(is(in_big("var r = []; for (let v3 = 0; v3 < 2; v3++) { let v4 = 'x' + v3; r.push(v4); } r.push(v3, v4); return r.join();").c_str(), "x0,x1,3,4"));
  CHECK(is(in_big("try { throw 'thrown'; } catch (v9) { var seen = v9; } return seen + v9;").c_str(), "thrown9"));
  // a var declared again is the same variable; a function declaration takes the name; a let declared twice in one block is an error
  CHECK(is(in_big("var v5; var v5 = v5 + 1; function v6() { return 'f'; } return v5 + typeof v6;").c_str(), "6number"));
  CHECK(eval(in_big("{ let a = 1; let a = 2; }").c_str()).find("ERR: SyntaxError: Identifier has already been declared") == 0);
  CHECK(eval(in_big("{ let v15 = 1; let v15 = 2; }").c_str()).find("ERR: SyntaxError: Identifier has already been declared") == 0);
  CHECK(is(in_big("{ let v15 = 1; } { let v15 = 2; } let fresh = 'lexical'; return v15 + fresh;").c_str(), "15lexical"));
  CHECK(is(in_big("{ let a = 1; { let a = 2; } return a; }").c_str(), "1"));
  // inner functions see the names (through the index of the outer function), their own parameters and variables first
  CHECK(is(in_big("function f(v1, extra) { var v2 = 'own'; return v0 + v1 + v2 + v299 + extra; } return f('p', '!');").c_str(), "0pown299!"));
  CHECK(is(in_big("var f = function () { return function () { return v150 + v151; }; }; v150 = 1000; return f()();").c_str(), "1151"));
  // `arguments` is bound at the front of the function when it is first used (the bindings after it move), a named function expression's own name too
  CHECK(is(in_big("var first = v8; var n = arguments.length; return first + v8 + n + v298;").c_str(), "314"));
  CHECK(is(("(function self(a) {" + vars + "return typeof self + arguments[0] + v10 + a; })('z')").c_str(), "functionz10z"));
  // with and eval look names up in an object first, then in the function
  CHECK(is(in_big("var o = { v11: 'object' }; with (o) { var w = v11 + v12; } return w + v11;").c_str(), "object1211"));
  CHECK(is(in_big("eval('var fresh = v13 + 1; v14 = 99;'); return fresh + v14;").c_str(), "113"));
  // many string constants in one function
  CHECK(is(("(function () { var o = {}; for (var i = 0; i < 150; i++) o['k' + i] = i; return " + strings + "; })()").c_str(), "22350"));
  // a global program with many names
  CHECK(is((vars + "let gl = v20; { let gl = v21; } gl + v299").c_str(), "319"));
}

// Function.prototype.toString: a function of a script gives the text it was written as, so that evaluating that text makes the function again (Google's
// attestation script on YouTube replaces one of its own functions with `eval("N=" + N)`: with a placeholder for the body it stopped working, and the
// server ended every video after a minute). Built-in and bound functions read as native code.
static void test_function_source() {
  CHECK(is("(function () { return 1 + 2; }).toString()", "function () { return 1 + 2; }"));
  CHECK(is("function add(a, b) { /* sum */ return a+b }  add.toString()", "function add(a, b) { /* sum */ return a+b }"));
  CHECK(is("'' + function(a,b){return a*b}", "function(a,b){return a*b}"));
  CHECK(is("String(function*gen(){ yield 1 })", "function*gen(){ yield 1 }"));
  CHECK(is("var f = async function named ( x ) { await x; };  f.toString()", "async function named ( x ) { await x; }"));
  CHECK(is("async function decl() {}  decl.toString()", "async function decl() {}"));
  CHECK(is("var f = async  function* ag() { yield 1; };  f.toString()", "async  function* ag() { yield 1; }"));
  // arrows: one parameter, a list, an expression or a block as the body
  CHECK(is("(x => x * 2).toString()", "x => x * 2"));
  CHECK(is("var f = (a, b = 2) => { return a + b; };  f.toString()", "(a, b = 2) => { return a + b; }"));
  CHECK(is("var f = async x => x;  f.toString()", "async x => x"));
  CHECK(is("var f = async (x, y) => [x, y];  f.toString()", "async (x, y) => [x, y]"));
  CHECK(is("[1].map(v => ({ v })).length + (() => 'a' + 'b').toString()", "1() => 'a' + 'b'"));
  // methods and accessors, in objects and classes; a class is the whole class
  CHECK(is("var o = { m(a) { return a; }, get g() { return 1; }, set g(v) {}, async am() {}, *gm() {}, ['c' + 1]() {}, p: function () {} };"
           "[o.m, Object.getOwnPropertyDescriptor(o, 'g').get, Object.getOwnPropertyDescriptor(o, 'g').set, o.am, o.gm, o.c1, o.p].join('|')",
           "m(a) { return a; }|get g() { return 1; }|set g(v) {}|async am() {}|*gm() {}|['c' + 1]() {}|function () {}"));
  CHECK(is("class A { constructor(x) { this.x = x; } static s() {} m() { return this.x; } get v() { return 1; } }"
           "[A, A.s, A.prototype.m, Object.getOwnPropertyDescriptor(A.prototype, 'v').get].join('|')",
           "class A { constructor(x) { this.x = x; } static s() {} m() { return this.x; } get v() { return 1; } }|static s() {}|m() { return this.x; }|get v() { return 1; }"));
  CHECK(is("var B = class extends Object { f = 1; };  B.toString()", "class extends Object { f = 1; }"));
  // nested functions each have their own text; text with characters outside ASCII comes back whole
  CHECK(is("function outer() { function inner(q) { return q; } return inner; }  outer() + '|' + outer", "function inner(q) { return q; }|function outer() { function inner(q) { return q; } return inner; }"));
  CHECK(is("(function () { return '\xC3\xA9\xE2\x82\xAC'; }).toString()", "function () { return '\xC3\xA9\xE2\x82\xAC'; }"));
  // evaluating the text makes the function again, with the variables around the eval (what the attestation script does)
  CHECK(is("(function () { var k = 5; var N = function (a) { return a + k; }; var text = 'N=' + N; eval(text.replace('a + k', 'a * k')); return N(4) + '|' + N; })()", "20|function (a) { return a * k; }"));
  CHECK(is("var g = function (a, b) { return a - b; }; var copy = (0, eval)('(' + g + ')'); copy(9, 4) + '|' + (copy.toString() === g.toString())", "5|true"));
  // functions made from text: eval, the Function constructor
  CHECK(is("eval('(function fromEval(z) { return z; })').toString()", "function fromEval(z) { return z; }"));
  CHECK(is("new Function('a', 'b', 'return a + b').toString()", "function anonymous(a,b\n) {\nreturn a + b\n}"));
  CHECK(is("Function('return 1').toString()", "function anonymous(\n) {\nreturn 1\n}"));
  // built-in and bound functions; anything else is an error
  CHECK(is("Math.max.toString()", "function max() { [native code] }"));
  CHECK(is("Function.prototype.toString.call(Array.prototype.push)", "function push() { [native code] }"));
  CHECK(is("(function f() {}).bind(null).toString()", "function () { [native code] }"));
  CHECK(is("var seen = 0; var p = new Proxy(function target() {}, { get: function (t, k) { seen++; return t[k]; } }); Function.prototype.toString.call(p) + seen", "function () { [native code] }0"));
  CHECK(is("/\\{\\s*\\[native code\\]\\s*\\}/.test('' + Object.keys) + '|' + /\\[native code\\]/.test('' + function () {})", "true|false"));
  CHECK(eval("Function.prototype.toString.call({})").find("ERR: TypeError") == 0);
  CHECK(eval("Function.prototype.toString.call(1)").find("ERR: TypeError") == 0);
  // a function outlives the text it was compiled from (the engine keeps a copy), and many functions of one script share it
  {
    std::string big = "var fs = [];";
    for (int i = 0; i < 200; ++i) big += "fs.push(function f" + std::to_string(i) + "() { return " + std::to_string(i) + "; });";
    big += "fs[199].toString() + '|' + fs[0] + '|' + fs.length";
    CHECK(is(big.c_str(), "function f199() { return 199; }|function f0() { return 0; }|200"));
  }
  // damaged programs: the text stops inside a function (every prefix of a script), or a byte of it is flipped; nothing is read outside the text
  {
    const std::string whole = "var o = { m() { return 1; }, get g() { return async x => x; } }; class K { static s() {} }; (function q(a) { return [o.m, K, K.s, q] + ''; })(1)";
    for (size_t cut = 0; cut <= whole.size(); ++cut) (void)eval(whole.substr(0, cut).c_str());
    for (size_t at = 0; at < whole.size(); ++at)
      for (int bit = 0; bit < 8; bit += 3) {
        std::string flipped = whole;
        flipped[at] = static_cast<char>(flipped[at] ^ (1 << bit));
        if (flipped[at] != '\0') (void)eval(flipped.c_str());
      }
    CHECK(is(whole.c_str(), "m() { return 1; },class K { static s() {} },static s() {},function q(a) { return [o.m, K, K.s, q] + ''; }"));
  }
}

// apply() and Reflect.apply / Reflect.construct take the arguments from any object with a length, not only from an array.
static void test_apply_array_likes() {
  CHECK(is("(function (a, b, c) { return [a, b, c, arguments.length].join(); }).apply(null, { length: 2, 0: 'x', 1: 'y', 2: 'never' })", "x,y,,2"));
  CHECK(is("String.fromCharCode.apply(null, new Uint8Array([72, 105]))", "Hi"));
  CHECK(is("Math.max.apply(null, new Float64Array([1.5, 9.25, 3]))", "9.25"));
  CHECK(is("'a-b'.replace.apply('a-b', { length: 2, 0: /-/, 1: '+' })", "a+b"));
  CHECK(is("var seen = []; var p = new Proxy([7, 8], { get: function (t, k) { seen.push(String(k)); return t[k]; } });"
           "(function () { return Array.prototype.join.call(arguments, '+'); }).apply(null, p) + '|' + seen.join()", "7+8|length,0,1"));
  CHECK(is("(function () { return arguments.length; }).apply(null, { length: -3 }) + ',' + (function () { return arguments.length; }).apply(null, { length: 'x' }) + ',' + (function () { return arguments.length; }).apply(null, {})", "0,0,0"));
  CHECK(is("(function () { return arguments.length; }).apply(null) + ',' + (function () { return arguments.length; }).apply(null, null) + ',' + (function () { return arguments.length; }).apply(null, undefined)", "0,0,0"));
  CHECK(is("(function () { return arguments.length; }).apply(null, 'ab'.split(''))", "2"));
  CHECK(eval("(function () {}).apply(null, 5)").find("ERR: TypeError") == 0);
  CHECK(eval("(function () {}).apply(null, 'text')").find("ERR: TypeError") == 0);
  CHECK(eval("(function () {}).apply(null, { length: 1e9 })").find("ERR: RangeError") == 0);
  CHECK(eval("(function () {}).apply(null, { get length() { throw new Error('len'); } })").find("ERR: Error: len") == 0);
  CHECK(eval("(function () {}).apply(null, { length: 2, get 1() { throw new Error('el'); } })").find("ERR: Error: el") == 0);
  CHECK(is("Reflect.apply(function (a, b) { return this + a + b; }, 'r', { length: 2, 0: 1, 1: 2 })", "r12"));
  // Reflect.apply does not go through what a script put in the place of apply(), and wants an object with the arguments.
  CHECK(is("var ap = Function.prototype.apply, n = 0; Function.prototype.apply = function (s, a) { n++; return Reflect.apply(this, s, a); }; var r = Math.max.apply(null, [1, 5, 3]); Function.prototype.apply = ap; r + ',' + n", "5,1"));
  CHECK(is("var e1 = ''; try { Reflect.apply(Math.max, null); } catch (e) { e1 = e.name; } try { Reflect.apply({}, null, []); } catch (e) { e1 += e.name; } e1", "TypeErrorTypeError"));
  CHECK(is("function P(a, b) { this.s = a + b; }  Reflect.construct(P, { length: 2, 0: 'n', 1: 'ew' }).s + Reflect.construct(Array, new Uint8Array([1, 2, 3])).length", "new3"));
  CHECK(eval("Reflect.construct(function () {}, null)").find("ERR: TypeError") == 0);
  // the collector may run in the function that is called: the list made from the array-like stays alive, and so do its elements
  CHECK(is("function churn(a, b) { var junk = []; for (var i = 0; i < 20000; i++) junk.push({ i: i, s: 'x' + i }); return a.v + b.v + arguments.length; }"
           "var r = ''; for (var k = 0; k < 20; k++) r = churn.apply(null, { length: 2, get 0() { return { v: 'left' + k }; }, get 1() { return { v: 'right' }; } }); r", "left19right2"));
}

// A regular expression has the methods the String methods hand over to: RegExp.prototype[Symbol.replace] and the others.
static void test_regexp_symbol_methods() {
  CHECK(is("[typeof /a/[Symbol.replace], typeof /a/[Symbol.match], typeof /a/[Symbol.matchAll], typeof /a/[Symbol.search], typeof /a/[Symbol.split]].join()", "function,function,function,function,function"));
  CHECK(is("/-/g[Symbol.replace]('a-b-c', '+') + '|' + /(\\d)/[Symbol.replace]('x1y', function (m, d) { return '<' + d + '>'; })", "a+b+c|x<1>y"));
  CHECK(is("/\\d/[Symbol.split]('a1b2c').join() + '|' + /\\d/[Symbol.split]('a1b2c', 2).join()", "a,b,c|a,b"));
  CHECK(is("/b(.)/[Symbol.match]('abcd')[1] + '|' + /[bc]/g[Symbol.match]('abcd').join() + '|' + /c/[Symbol.search]('abcd') + '|' + Array.from(/[ad]/g[Symbol.matchAll]('abcd'), function (m) { return m.index; }).join()", "c|b,c|2|0,3"));
  CHECK(is("RegExp.prototype[Symbol.replace].name + '|' + RegExp.prototype[Symbol.split].length + '|' + Object.keys(RegExp.prototype).length", "[Symbol.replace]|2|0"));
  CHECK(eval("RegExp.prototype[Symbol.replace].call({}, 'a', 'b')").find("ERR: TypeError") == 0);
  CHECK(is("'a1b'.replace(/\\d/, '-') + 'a1b'.split(/\\d/).join() + 'a1b'.search(/\\d/) + 'a1b'.match(/\\d/)[0]", "a-ba,b11"));   // (the String methods as before)
}

// The keys of Map, Set, WeakMap and WeakSet are the objects themselves: an object is not found under the key of its prototype (a class and the classes
// derived from it, a prototype and its instances, Function.prototype and every function), a proxy is a key of its own and its traps are not asked, and a
// frozen object can be a key. (The table of objects a window hands to other windows is a Map: with Function.prototype in it every function was the same key.)
// The host's internal names (Vm::internals()): the natives and state its library is written with, and the helpers the parser calls in the code it writes. A
// script reaches none of them by any name, and a "__name" of its own is an ordinary global; the code the parser writes still finds its helpers.
static const char* const kHiddenLibrary =
    "function Box(v) { this.__state = v; Object.defineProperty(this, '__count', { value: 0, writable: true, configurable: true }); }"
    "Box.prototype.__step = function () { return 1; };"
    "Box.prototype.bump = function () { this.__count += this.__step(); return this.__state + ':' + this.__count; };"
    "Box.keep = function (o, v) { o.__kept = v; return o; };"
    "Box.read = function (o) { return o.__kept; };"
    "Box.has = function (o) { return '__kept' in o && Object.prototype.hasOwnProperty.call(o, '__kept'); };"
    "Box.literal = function () { return '__kept'; };"
    "Box.dynamic = function (o, v) { o[__hidden_key('__dyn' + 1)] = v; return o['__dyn1']; };"
    "globalThis.Box = Box;";

// Every way the library could hand a value to a page's script, each with a hidden key ('__kept' in library code) in it. Leak.self() says what the library
// itself holds: a hidden key in its own hands (the probe works), and a plain string once it is an element, even of the library's own array.
static const char* const kLeakLibrary =
    "let topLet = '__kept'; var topVar = '__kept';"
    "var Leak = {};"
    "Leak.self = function () { return [hiddenOf('__kept'), hiddenOf(['__kept'][0]) ].join(); };"
    "Leak.ret = function () { return '__kept'; };"
    "Leak.viaVar = function () { var k = '__kept'; return k; };"
    "Leak.closure = function () { return function () { return '__kept'; }; };"
    "Leak.array = function () { return ['__kept']; };"
    "Leak.pushed = function () { var a = []; a.push('__kept'); a.unshift('__kept'); a.splice(1, 0, '__kept'); a[3] = '__kept'; return a; };"
    "Leak.filled = function () { return new Array(2).fill('__kept'); };"
    "Leak.object = function () { var o = { k: '__kept' }; o.m = '__kept'; o['n'] = '__kept'; Object.defineProperty(o, 'd', { value: '__kept', enumerable: true }); return o; };"
    "Leak.spread = function () { return [...['__kept'], ...Array.of('__kept'), ...Array.from(['__kept'])]; };"
    "Leak.args = function () { return (function () { return arguments; })('__kept'); };"
    "Leak.thrown = function () { throw '__kept'; };"
    "Leak.error = function () { return new Error('__kept'); };"
    "Leak.call = function (f) { return f('__kept', '__kept'); };"
    "Leak.callThis = function (f) { return f.call('__kept'); };"
    "Leak.bound = (function () { 'use strict'; return this; }).bind('__kept');"
    "Leak.getter = Object.defineProperty({}, 'g', { get: function () { return '__kept'; }, enumerable: true });"
    "Leak.setterSees = function (o) { o.s = '__kept'; };"
    "Leak.proxy = new Proxy({}, { get: function () { return '__kept'; }, ownKeys: function () { return ['a']; }, getOwnPropertyDescriptor: function () { return { value: '__kept', enumerable: true, configurable: true }; } });"
    "Leak.wrapper = function () { return Object('__kept'); };"
    "Leak.promise = function () { return Promise.resolve('__kept'); };"
    "Leak.rejected = function () { return Promise.reject('__kept'); };"
    "Leak.async = async function () { await null; return '__kept'; };"
    "Leak.gen = function* () { var back = yield '__kept'; yield back === undefined ? '__kept' : back; return '__kept'; };"
    "Leak.map = function () { return new Map([['__kept', '__kept']]); };"
    "Leak.set = function () { return new Set(['__kept']); };"
    "Leak.json = function () { return JSON.parse('{\"a\":1}', function (k, v) { return k === 'a' ? '__kept' : v; }); };"
    "Leak.entries = function () { return Object.entries({ a: '__kept' }).concat(Object.values({ b: '__kept' })); };"
    "Leak.string = function () { return ['__kept'.toString(), '__kept'.valueOf(), String('__kept'), '__kept'.concat('')]; };"
    "Leak.sort = function (f) { return ['__kept', '__kept'].sort(f); };"
    "Leak.reduce = function (f) { return ['__kept'].reduce(f, '__kept'); };"
    "Leak.forEach = function (f) { ['__kept'].forEach(f); new Map([['__kept', '__kept']]).forEach(f); };"
    "globalThis.Leak = Leak;";

// What the library keeps on objects is under hidden keys: a page's script does not see them, cannot name them, cannot stop them being written, and a proxy
// it hands the library is not asked about them.
static void test_hidden_keys() {
  // not listed, not reachable by name, whatever the page does
  CHECK(is_after_library(kHiddenLibrary,
                         "var b = new Box('s'), o = Box.keep({ a: 1 }, 'k'), keys = [];"
                         "for (var k in b) keys.push(k); for (var k2 in o) keys.push(k2);"
                         "keys = keys.concat(Object.getOwnPropertyNames(b), Reflect.ownKeys(o).map(String), Object.keys(Object.getOwnPropertyDescriptors(o)), Object.getOwnPropertyNames(Box.prototype),"
                         "  Object.keys(JSON.parse(JSON.stringify(b))), Object.keys(Object.assign({}, o)), Object.keys({ ...o }), Object.getOwnPropertySymbols(o).map(String));"
                         "[keys.join('+'), b.__state, b['__state'], '__state' in b, Reflect.has(b, '__count'), Object.getOwnPropertyDescriptor(b, '__count'), b.__step, o.__kept, Box.read(o), Box.has(o), Box.has({ __kept: 1 }), b.bump()].join()",
                         "bump+a+a+a+bump+constructor+a+a,,,false,false,,,,k,true,false,s:1"));
  // a page's own properties of those names are its own: the library's are untouched, and freezing the object stops neither
  CHECK(is_after_library(kHiddenLibrary,
                         "var b = new Box('s'); b.__state = 'page'; b.__count = 100; Object.defineProperty(b, '__step', { get: function () { throw new Error('no') } }); Object.freeze(b);"
                         "var o = Object.freeze(Box.keep({}, 1)); Box.keep(o, 2); var p = Object.preventExtensions({}); Box.keep(p, 3);"
                         "[b.bump(), b.bump(), b.__state, b.__count, Box.read(o), Box.read(p), Object.isFrozen(o), Object.isFrozen(b), Object.isExtensible(p), JSON.stringify(b)].join()",
                         "s:1,s:2,page,100,2,3,true,true,false,{\"__state\":\"page\",\"__count\":100}"));
  // a proxy's traps are never handed a hidden key: the library's reads and writes act on the proxy itself
  CHECK(is_after_library(kHiddenLibrary,
                         "var seen = [], t = {}; var h = {}; ['get', 'set', 'has', 'defineProperty', 'getOwnPropertyDescriptor', 'deleteProperty'].forEach(function (n) { h[n] = function (tt, k) { seen.push(n + ' ' + String(k)); return Reflect[n].apply(null, arguments); }; });"
                         "var p = new Proxy(t, h); Box.keep(p, 'x'); var child = Object.create(p); Box.keep(child, 'y');"
                         "[Box.read(p), Box.has(p), Box.read(child), Box.read(Object.create(p)), t.__kept, seen.join('|') || 'none', Object.keys(t).length].join()",
                         "x,true,y,x,,none,0"));
  // a hidden key handed to a page's script is the public key of its text there, and when the page hands it back to the library (Reflect.get is library
  // code): it opens nothing
  CHECK(is_after_library(kHiddenLibrary,
                         "var o = Box.keep({}, 'secret'), k = Box.literal(), d = {}; Box.dynamic(d, 'dyn'); o[k] = 'mine';"
                         "[typeof k, k, k === '__kept', k.length, o[k], Box.read(o), Reflect.get(o, k), Object.keys(o).join(), Object.getOwnPropertyDescriptor(o, k).value, d['__dyn1'], Object.keys(d).length].join()",
                         "string,__kept,true,6,mine,secret,mine,__kept,mine,,0"));
  // no way out: whatever the library hands over, by any of the ways a value reaches a page's script, is a plain string there
  CHECK(is_after_library(kLeakLibrary,
                         "var bad = [], n = 0, names = [], H = function (what, v) { n++; names.push(what); if (hiddenOf(v) || v !== '__kept') bad.push(what + '=' + String(v)); };"
                         "var each = function (what, list) { for (var i = 0; i < list.length; i++) H(what + i, list[i]); };"
                         "H('ret', Leak.ret()); H('var', Leak.viaVar()); H('closure', Leak.closure()()); H('array', Leak.array()[0]);"
                         "var p = Leak.pushed(); each('pushed', p); var f = Leak.filled(); H('filled', f[0]); H('filled1', f[1]);"
                         "var o = Leak.object(); H('o.k', o.k); H('o.m', o.m); H('o.n', o['n']); H('o.d', o.d); each('values', Object.values(o)); for (var key in o) H('forin', o[key]);"
                         "each('spread', Leak.spread()); var args = Leak.args(); H('args', args[0]);"
                         "try { Leak.thrown(); } catch (e) { H('thrown', e); } H('message', Leak.error().message);"
                         "Leak.call(function (a, b) { H('arg0', a); H('arg1', b); H('arguments', arguments[0]); });"
                         "H('this', Leak.callThis(function () { 'use strict'; H('this-in', this); return this; })); H('bound', Leak.bound());"
                         "H('getter', Leak.getter.g); H('getter-desc', Object.getOwnPropertyDescriptor(Leak.getter, 'g').get());"
                         "Leak.setterSees({ set s(v) { H('setter', v); } });"
                         "H('proxy-get', Leak.proxy.anything); H('proxy-desc', Object.getOwnPropertyDescriptor(Leak.proxy, 'a').value); H('proxy-assign', Object.assign({}, Leak.proxy).a);"
                         "H('wrapper', Leak.wrapper().valueOf()); H('wrapper-str', Leak.wrapper().toString());"
                         "var g = Leak.gen(); H('gen1', g.next().value); H('gen2', g.next('__kept').value); H('gen3', g.next().value); for (var y of Leak.gen()) H('for-of', y);"
                         "each('gen-spread', [...Leak.gen()]); var [d1] = Leak.gen(); H('destructure', d1);"
                         "Leak.map().forEach(function (v, k) { H('map-v', v); H('map-k', k); }); for (var [mk, mv] of Leak.map()) { H('map-of-k', mk); H('map-of-v', mv); }"
                         "H('map-keys', Leak.map().keys().next().value); Leak.set().forEach(function (v) { H('set', v); }); H('set-of', [...Leak.set()][0]);"
                         "H('json', Leak.json().a); H('entries', Leak.entries()[0][1]); H('values', Leak.entries()[1]); each('string', Leak.string());"
                         "each('sorted', Leak.sort(function (a, b) { H('sort-a', a); H('sort-b', b); return 0; }));"
                         "H('reduce', Leak.reduce(function (acc, v) { H('reduce-acc', acc); H('reduce-v', v); return acc; }));"
                         "Leak.forEach(function (v) { H('forEach', v); });"
                         "H('topLet', topLet); H('topVar', topVar); H('global', globalThis.topVar);"
                         "Leak.promise().then(function (v) { H('then', v); }); Leak.rejected().catch(function (v) { H('catch', v); });"
                         "(async function () { H('await', await Leak.promise()); H('await-async', await Leak.async()); try { await Leak.rejected(); } catch (e) { H('await-catch', e); } })();"
                         "Leak.async().then(function (v) { H('async-then', v); });"
                         "Leak.self()",
                         "true,false -> 0 bad of 82, async true", "Leak.self() + ' -> ' + bad.length + ' bad of ' + n + (bad.length ? ': ' + bad.join(' ') : '') + ', async ' + "
                         "['then', 'catch', 'await', 'await-async', 'await-catch', 'async-then'].every(function (w) { return names.indexOf(w) >= 0; })"));
  // WeakMap and Map entries cannot be read or forged through the objects that are their keys
  CHECK(is("var k = {}, w = new WeakMap([[k, 'w']]), m = new Map([[k, 'm']]), other = {};"
           "var names = Object.getOwnPropertyNames(k).concat(Reflect.ownKeys(k).map(String));"
           "for (var i = 0; i < 4; i++) { other['__wm' + i] = 'forged'; other['__oid'] = 1; k['__oid'] = 2; }"
           "[names.length, w.get(k), m.get(k), w.get(other), m.get(other), new Set([k, other]).size].join()",
           "0,w,m,,,2"));
}

static void test_internal_names() {
  // not there for a script: typeof, in, the global object's names, globalThis[...], a call
  CHECK(is("[typeof __class, typeof __mark_set, typeof __template, '__class' in globalThis, globalThis.__def, Object.getOwnPropertyNames(globalThis).filter(function (n) { return n.indexOf('__') === 0 }).length,"
           " Reflect.ownKeys(globalThis).some(function (k) { return typeof k === 'string' && k.indexOf('__') === 0 })].join()", "undefined,undefined,undefined,false,,0,false"));
  CHECK(is("try { __mark_set({}, 'a', 1); 'called' } catch (e) { e.name + ': ' + e.message }", "ReferenceError: __mark_set is not defined"));
  // what the parser writes still works: classes, tagged templates, destructuring with a rest, spread, async iteration
  CHECK(is("class A { constructor() { this.v = 1 } } class B extends A { m() { return 2 } } var t = (s, ...v) => s.raw.join('|') + v.join(); var { a, ...r } = { a: 1, b: 2, c: 3 }; var [x, ...y] = [1, 2, 3];"
           "[new B().v, new B().m(), t`a${1}b`, Object.keys(r).join(''), y.join('')].join()", "1,2,a|b1,bc,23"));
  // a script's own "__name" is its own global, and does not change what the parser's code calls
  CHECK(is("var __class = function () { throw new Error('mine') }; globalThis.__def = 5; class C { x = 1; static s() { return 3 } } [new C().x, C.s(), typeof __class, __def, Object.getOwnPropertyNames(globalThis).indexOf('__def') >= 0].join()",
           "1,3,function,5,true"));
  // the names the page owns stay as they are
  CHECK(is("var o = {}; o.__proto__ = { p: 1 }; var __mine__ = 2; [o.p, __mine__, '__mine__' in globalThis].join()", "1,2,true"));
  // library code reaches them by name and keeps its own state there, out of the page's sight
  CHECK(is_after_library("__secret = 'host only'; globalThis.peek = function () { return [typeof __secret, typeof __mark_set].join() };",
                         "[peek(), typeof __secret, '__secret' in globalThis].join()", "string,function,undefined,false"));
  // eval and new Function in a script are the script's: no way in through them
  CHECK(is("[eval('typeof __class'), new Function('return typeof __mark_get')(), (0, eval)('typeof __rest')].join()", "undefined,undefined,undefined"));
}

static void test_collection_keys() {
  // the own names of a function: length and name first, then prototype for the kinds that have one
  CHECK(is("var N = function (f) { return Object.getOwnPropertyNames(f).join('/') }; async function af() {} class A { static s() {} } var p = function (a, b) {}; p.extra = 1;"
           "[N(p), N(() => 1), N(af), N(A), N(p.bind(null)), N(Math.max), N(function* () {}), 'prototype' in af, 'prototype' in p, af.hasOwnProperty('length'), Reflect.ownKeys(p).join('/')].join(' ')",
           "length/name/prototype/extra length/name length/name length/name/prototype/s length/name length/name length/name/prototype false true true length/name/prototype/extra"));
  // a listing mark: what Object.getOwnPropertyNames gives for the object, whatever it has (a copy each time)
  CHECK(is_after_library("globalThis.listing = function (o, names) { __mark_set(o, '__listing', names); };",
                         "var o = { a: 1, b: 2 }; listing(o, ['x', 'y']); var n = Object.getOwnPropertyNames(o); n.push('z');"
                         "[n.join(), Object.getOwnPropertyNames(o).join(), Object.keys(o).join(), 'x' in o, Object.getOwnPropertyNames({ c: 3 }).join()].join('|')", "x,y,z|x,y|a,b|false|c"));
  CHECK(is("var m = new Map(); m.set(Function.prototype, 'proto'); [m.get(Function.prototype), m.get(Array), m.get(function () {}), m.has(Object), m.size].join()", "proto,,,false,1"));
  CHECK(is("var m = new Map(); m.set(Object.prototype, 1); [m.get({}), m.get([]), m.has(Object.create(null)), m.get(Object.prototype)].join()", ",,false,1"));
  CHECK(is("class A {} class B extends A {} var m = new Map([[A, 'a']]); m.set(A.prototype, 'ap'); var b = new B();"
           "[m.get(A), m.get(B), m.get(B.prototype), m.get(b), m.has(new A())].join() + '|' + (m.set(B, 'b'), m.set(b, 'inst'), [m.get(A), m.get(B), m.get(b), m.size].join())", "a,,,,false|a,b,inst,4"));
  CHECK(is("var s = new Set(); var base = { x: 1 }; var child = Object.create(base); s.add(base); [s.has(base), s.has(child), s.size, (s.add(child), s.size), s.delete(base), s.has(child)].join()", "true,false,1,2,true,true"));
  CHECK(is("class A {} class B extends A {} var w = new WeakMap(); w.set(A, 1); w.set(A.prototype, 2);"
           "[w.get(A), w.get(B), w.has(B), w.has(new A()), w.get(B.prototype), w.delete(B), w.has(A)].join() + '|' + (w.set(B, 3), [w.get(A), w.get(B), w.delete(A), w.has(A), w.get(B)].join())", "1,,false,false,,false,true|1,3,true,false,3"));
  CHECK(is("var ws = new WeakSet(); var p = {}; var o = Object.create(p); ws.add(p); [ws.has(p), ws.has(o), ws.delete(o), ws.has(p), (ws.add(o), ws.delete(p)), ws.has(o)].join()", "true,false,false,true,true,true"));
  // frozen, sealed and non-extensible keys
  CHECK(is("var f = Object.freeze({ a: 1 }), g = Object.seal({}), h = Object.preventExtensions({}); var m = new Map([[f, 'f'], [g, 'g'], [h, 'h']]); var w = new WeakMap([[f, 1], [g, 2]]); var ws = new WeakSet([h]);"
           "[m.get(f), m.get(g), m.get(h), m.get(Object.freeze({ a: 1 })), w.get(f), w.get(g), ws.has(h), w.delete(f), w.has(f), Object.isFrozen(f), Object.keys(f).join()].join()", "f,g,h,,1,2,true,true,false,true,a"));
  // a proxy is a key of its own; its traps are not asked
  CHECK(is("var asked = []; var t = {}; var p = new Proxy(t, { get: function (o, k) { asked.push('get'); return o[k]; }, has: function (o, k) { asked.push('has'); return k in o; },"
           "defineProperty: function (o, k, d) { asked.push('define'); return Reflect.defineProperty(o, k, d); }, getOwnPropertyDescriptor: function (o, k) { asked.push('gopd'); return Reflect.getOwnPropertyDescriptor(o, k); } });"
           "var m = new Map(); m.set(t, 'target'); m.set(p, 'proxy'); var w = new WeakMap(); w.set(p, 1); var s = new WeakSet([t]);"
           "[m.get(t), m.get(p), m.size, w.get(p), w.has(t), s.has(p), s.has(t), asked.length].join()", "target,proxy,2,1,false,false,true,0"));
  // the marks are not among the properties of the key
  CHECK(is("var k = { a: 1 }; new Map().set(k, 1); new WeakMap().set(k, 2); new WeakSet().add(k); new Set().add(k);"
           "[Object.keys(k).join(), Object.getOwnPropertyNames(k).join(), Reflect.ownKeys(k).join(), JSON.stringify(k), (function () { var n = []; for (var x in k) n.push(x); return n.join(); })()].join('|')", "a|a|a|{\"a\":1}|a"));
  // what is not an object: no key of a weak collection, an ordinary one of a Map
  CHECK(is("var w = new WeakMap(), s = new WeakSet(); [w.get(1), w.has('a'), w.delete(null), s.has(undefined), s.delete(5)].join()", ",false,false,false,false"));
  CHECK(eval("new WeakMap().set(1, 2)").find("ERR: TypeError") == 0);
  CHECK(eval("new WeakSet().add('a')").find("ERR: TypeError") == 0);
  CHECK(is("var m = new Map([[1, 'a'], ['1', 'b'], [NaN, 'c'], [null, 'd'], [undefined, 'e']]); [m.get(1), m.get('1'), m.get(NaN), m.get(null), m.get(undefined), m.get(-0 + 1)].join()", "a,b,c,d,e,a"));
  // many keys, each found again; the entries of a weak map go with its keys through collections
  CHECK(is("var m = new Map(), keys = []; for (var i = 0; i < 3000; i++) { var k = i % 2 ? {} : function () {}; keys.push(k); m.set(k, i); } var bad = 0; for (var i = 0; i < 3000; i++) if (m.get(keys[i]) !== i) bad++; bad + ',' + m.size", "0,3000"));
  CHECK(is("var w = new WeakMap(); var kept = []; for (var i = 0; i < 20000; i++) { var k = { i: i }; w.set(k, { v: i }); if (i % 1000 === 0) kept.push(k); } kept.map(function (k) { return w.get(k).v; }).join()",
           "0,1000,2000,3000,4000,5000,6000,7000,8000,9000,10000,11000,12000,13000,14000,15000,16000,17000,18000,19000"));
}

static void run_all() {
  test_function_source();
  test_collection_keys();
  test_internal_names();
  test_hidden_keys();
  test_regexp_symbol_methods();
  test_apply_array_likes();
  test_large_scopes();
  test_expressions();
  test_variables_and_functions();
  test_control_flow();
  test_objects();
  test_arrays_and_strings();
  test_builtins();
  test_exceptions();
  test_limits_and_collector();
  test_damaged_programs();
  test_deep_programs();
  test_host_integration();
  test_json();
  test_promises();
  test_collections();
  test_regexp();
  test_accessors();
  test_classes();
  test_destructuring();
  test_generators();
  test_typed_arrays();
  test_stdlib();
  test_modern_syntax();
  test_proxy();
  test_bigint();
  test_async_generators();
  test_eval_and_timers();
  test_async_functions();
  test_jit_scripts();
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  jit::set_kernel_code_memory(&g_code_memory);
  g_jit = false;
  run_all();
  const int failed_interpreted = g_failed;
  g_jit = true;
  run_all();
  printf("with the JIT: %llu regions compiled in the scripts of eval(), entered %llu times\n", (unsigned long long)g_regions, (unsigned long long)g_entries);
  CHECK(g_regions > 0);
  CHECK(g_entries > 0);
  if (g_failed) {
    printf("%d check(s) failed (%d without the JIT)\n", g_failed, failed_interpreted);
    return 1;
  }
  printf("script tests passed\n");
  return 0;
}
