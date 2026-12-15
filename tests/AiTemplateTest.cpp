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

// Host-side tests for the template language of language models (src/Ai/Template.hpp). What is expected was not made by the code under test: the expressions
// that are Python as well (kExpressions) were evaluated by Python, the rest was worked out by hand from Jinja2's documented behaviour. The templates in
// tests/data/ai are those of the models they are named after (Apache-2.0). Damaged templates and a memory that runs out are tried at the end.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <initializer_list>
#include "Ai/Template.hpp"

using namespace ai;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int64_t live = 0;
  int64_t left = -1;   // allocations until they fail (-1: never)
  void* allocate(uint64_t size) override {
    if (left == 0) return nullptr;
    if (left > 0) --left;
    void* p = malloc(size);
    live += p != nullptr;
    return p;
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) --live;
    free(p);
  }
};

static TestAllocator g_pool;
static constexpr TemplateClock kClock = {2026, 12, 5, 6, 15, 4, 9};      // a Saturday

struct Expected {
  const char* source;
  const char* result;
};
struct Case {
  int line;
  const char* source;
  const char* variables;      // JSON
  const char* result;
};

static void show(const char* what, StringView text) { printf("  %s: [%.*s]\n", what, static_cast<int>(text.size()), text.data()); }

// Renders `source`; the result, or the error after "!".
static void render(StringView source, StringView variables, String* out, const TemplateClock& clock = kClock) {
  ChatTemplate chat(g_pool);
  String error(g_pool);
  const Value values = parse_json(g_pool, variables);
  CHECK(values.is_object());
  if (chat.parse(source, &error) && chat.render(values, clock, out, &error)) return;
  CHECK(!error.empty());
  out->clear();
  CHECK(out->push_back('!') && out->append(error));
}
static void check(int line, StringView source, StringView variables, StringView want) {
  String out(g_pool);
  render(source, variables, &out);
  if (out == want) return;
  printf("FAILED line %d\n", line);
  show("template", source);
  show("got", out);
  show("want", want);
  ++g_failed;
}

// ---- expressions, as Python evaluates them

static const char kExpressionVariables[] =
    "{\"a\": [3, 1, 2], \"d\": {\"x\": 1, \"y\": {\"z\": [1, 2, null]}, \"it\": \"it's\"}, \"s\": \"Hello, Wörld! \", \"t\": \" \\n a b  c\\t\", \"n\": null, \"e\": \"\", \"big\": 9007199254740993, \"f\": 2.675, \"w\": \"naïve 日本語 text\", \"q\": \"a\\\"b'c\\\\d\\n\"}";
static const Expected kExpressions[] = {
    {"1 + 2 * 3 - 4",
     "3"},
    {"(1 + 2) * 3",
     "9"},
    {"7 // 2, -7 // 2, 7 // -2, -7 // -2",
     "(3, -4, -4, 3)"},
    {"7 % 3, -7 % 3, 7 % -3, -7 % -3",
     "(1, 2, -2, -1)"},
    {"7 / 2, 6 / 2, -1 / 3",
     "(3.5, 3.0, -0.3333333333333333)"},
    {"7.5 // 2, -7.5 // 2, 7.5 % 2, -7.5 % 2, 5.5 % -2, 0.3 % 0.1, 1.0 // 0.1",
     "(3.0, -4.0, 1.5, 0.5, -0.5, 0.09999999999999998, 9.0)"},
    {"2 ** 10, 2 ** -1, 2.0 ** 3, 4 ** 0.5, (-3) ** 3",
     "(1024, 0.5, 8.0, 2.0, -27)"},
    {"9223372036854775807, -9223372036854775807 - 1, (-9223372036854775807 - 1) % -1",
     "(9223372036854775807, -9223372036854775808, 0)"},
    {"0.1 + 0.2, 1e16, 1e15, 123456789012345680.0, 1e-4, 1e-5, 1.5e300, 1e22, 100.0, 0.5, 1.25e-7, 5e-324",
     "(0.30000000000000004, 1e+16, 1000000000000000.0, 1.2345678901234568e+17, 0.0001, 1e-05, 1.5e+300, 1e+22, 100.0, 0.5, 1.25e-07, 5e-324)"},
    {"1 == 1.0, 1 != 2, True == 1, 'a' == 'b', [1, 2] == [1, 2], (1, 2) == [1, 2], {'a': 1, 'b': 2} == {'b': 2, 'a': 1}, None == None",
     "(True, True, True, False, True, False, True, True)"},
    {"1 < 2 < 3, 1 < 2 > 5, 3 >= 3.0, 'a' < 'b', 'a' < 'B', [1, 2] < [1, 3], (1,) < (1, 0), 'Z' <= 'a'",
     "(True, False, True, True, False, True, True, True)"},
    {"1 in a, 5 in a, 5 not in a, 'x' in d, 'q' not in d, 'lo' in s, '' in s, 1 in (1, 2)",
     "(True, False, True, True, True, True, True, True)"},
    {"not 1 == 2, not (1 and 0), 1 and 0 or 5, '' or 'x', 'x' and 'y', None or 0, not not 1",
     "(True, True, 5, 'x', 'y', 0, True)"},
    {"a[0], a[-1], a[1:], a[:-1], a[::-1], a[::2], a[5:], a[-100:2], a[2:0:-1], a[-1:-3:-1], a[100:0:-2], a[:1:-1]",
     "(3, 2, [1, 2], [3, 1], [2, 1, 3], [3, 2], [], [3, 1], [2, 1], [2, 1], [2], [2])"},
    {"s[0], s[-1], s[7:12], s[::-1], s[8], w[::3], w[2:9], w[-5:], w[6:3:-1], s[1:1], w[-1:0:-4]",
     "('H', ' ', 'Wörld', ' !dlröW ,olleH', 'ö', 'nv日 x', 'ïve 日本語', ' text', '日 e', '', 't  a')"},
    {"d['x'], d['y']['z'][1], d.get('q'), d.get('q', 7), d.get('x')",
     "(1, 2, None, 7, 1)"},
    {"d",
     "{'x': 1, 'y': {'z': [1, 2, None]}, 'it': \"it's\"}"},
    {"a * 2, 'ab' * 3, 2 * 'x', [0] * 0, 'x' * -1, a + [9], (1,) + (2, 3)",
     "([3, 1, 2, 3, 1, 2], 'ababab', 'xx', [], '', [3, 1, 2, 9], (1, 2, 3))"},
    {"[True, None, 1.0, 'a', \"it's\", 'a\"b', [], {}, (), (1,), (1, 2), {'k': (1, 'é')}]",
     "[True, None, 1.0, 'a', \"it's\", 'a\"b', [], {}, (), (1,), (1, 2), {'k': (1, 'é')}]"},
    {"[q, s, w, t, '\\x01\\x7f​ é']",
     "['a\"b\\'c\\\\d\\n', 'Hello, Wörld! ', 'naïve 日本語 text', ' \\n a b  c\\t', '\\x01\\x7f\\u200b\\xa0é']"},
    {"q",
     "a\"b'c\\d\n"},
    {"t.strip(), t.lstrip(), t.rstrip(), '--a-b--'.strip('-'), 'abcba'.strip('ab'), 'abcba'.lstrip('ba'), 'abcba'.rstrip('xa'), s.rstrip(), 'ééaé'.strip('é')",
     "('a b  c', 'a b  c\\t', ' \\n a b  c', 'a-b', 'c', 'cba', 'abcb', 'Hello, Wörld!', 'a')"},
    {"t.split(), t.split(None, 1), t.split(' '), 'a,b,,c'.split(','), 'a,b,,c'.split(',', 1), 'a<>b<>c'.split('<>'), ''.split(), ''.split(','), 'abc'.split('abc')",
     "(['a', 'b', 'c'], ['a', 'b  c\\t'], ['', '\\n', 'a', 'b', '', 'c\\t'], ['a', 'b', '', 'c'], ['a', 'b,,c'], ['a', 'b', 'c'], [], [''], ['', ''])"},
    {"t.rsplit(), t.rsplit(None, 1), 'a,b,,c'.rsplit(',', 1), 'a,b,c'.rsplit(','), 'aaa'.rsplit('aa'), 'aaa'.split('aa'), 'x y'.rsplit('-', 1)",
     "(['a', 'b', 'c'], [' \\n a b', 'c'], ['a,b,', 'c'], ['a', 'b', 'c'], ['a', ''], ['', 'a'], ['x y'])"},
    {"'a\\nb\\r\\nc\\rd\\n'.splitlines(), 'a\\n\\nb'.splitlines(True), ''.splitlines()",
     "(['a', 'b', 'c', 'd'], ['a\\n', '\\n', 'b'], [])"},
    {"s.startswith('Hello'), s.startswith('x'), s.startswith(('x', 'He')), s.endswith('! '), s.endswith(('a', 'b')), s.startswith('W', 7), s.endswith('lo', 0, 5), s.startswith('')",
     "(True, False, True, True, False, True, True, True)"},
    {"s.upper(), s.lower(), s.swapcase(), 'straße'.upper(), 'hello wORLD foo-bar 3d it\\'s'.title(), 'hELLO World'.capitalize(), 'élan'.capitalize(), 'ΑΒΓ жук'.upper(), 'ÀÉÎ ЖУК'.lower()",
     "('HELLO, WÖRLD! ', 'hello, wörld! ', 'hELLO, wÖRLD! ', 'STRASSE', \"Hello World Foo-Bar 3D It'S\", 'Hello world', 'Élan', 'ΑΒΓ ЖУК', 'àéî жук')"},
    {"'aXbXc'.replace('X', '--'), 'aXbXc'.replace('X', '', 1), 'abc'.replace('', '-'), 'aaa'.replace('aa', 'b'), 'abc'.replace('', '-', 2), 'é'.replace('', '.')",
     "('a--b--c', 'abXc', '-a-b-c-', 'ba', '-a-bc', '.é.')"},
    {"', '.join(['a', 'b']), ''.join([]), '-'.join('abc'), '/'.join(d)",
     "('a, b', '', 'a-b-c', 'x/y/it')"},
    {"s.find('o'), s.find('W'), s.find('zz'), s.rfind('l'), s.find('o', 5), s.find('', 3), s.index('r'), 'aaaa'.count('aa'), 'abc'.count(''), 'banana'.count('a', 2), 'abc'.find('', 9)",
     "(4, 7, -1, 10, -1, 3, 9, 2, 4, 2, -1)"},
    {"'12'.isdigit(), '1a'.isdigit(), ''.isdigit(), 'ab'.isalpha(), '日本'.isalpha(), 'a1'.isalnum(), ' \\t'.isspace(), 'AB1'.isupper(), 'ab1'.islower(), '12'.isupper(), 'aB'.islower()",
     "(True, False, False, True, True, True, True, True, True, False, False)"},
    {"'abc'.removeprefix('ab'), 'abc'.removesuffix('bc'), 'abc'.removeprefix('x'), '42'.zfill(5), '-42'.zfill(5), 'ab'.center(7, '*'), 'abc'.center(6, '*'), 'abc'.center(8), 'a'.ljust(3, '.'), 'a'.rjust(3)",
     "('c', 'a', 'abc', '00042', '-0042', '***ab**', '*abc**', '  abc   ', 'a..', '  a')"},
    {"'a=b=c'.partition('='), 'a=b=c'.rpartition('='), 'abc'.partition('='), 'abc'.rpartition('=')",
     "(('a', '=', 'b=c'), ('a=b', '=', 'c'), ('abc', '', ''), ('', '', 'abc'))"},
    {"'%s is %d years, %.2f %5s|%-5s|%05d|%x|%%|%r' % ('Bob', 42, 3.14159, 'ab', 'cd', 42, 255, 'q')",
     "Bob is 42 years, 3.14    ab|cd   |00042|ff|%|'q'"},
    {"'%s' % 'x', '%s' % a, '%(x)s-%(it)s' % d, '%+d % d' % (5, 5), '%.0f %.0f %.0f' % (0.5, 1.5, 2.5), '%.1f' % 0.25, '%.3s|' % 'abcdef', '%6.2f|' % 2.675, '%o %X' % (8, 255), '%i' % 3.99",
     "('x', '[3, 1, 2]', \"1-it's\", '+5  5', '0 2 2', '0.2', 'abc|', '  2.67|', '10 FF', '3')"},
    {"'{} and {}'.format(1, 'two'), '{1}{0}'.format('a', 'b'), '{x}:{y!r}'.format(x=1, y='z'), '{{}}'.format(), '{0[1]} {1[x]}'.format(a, d)",
     "('1 and two', 'ba', \"1:'z'\", '{}', '1 1')"},
    {"'{:>5}|{:<5}|{:^6}|{:*^7}|{:05d}|{:.2f}|{:,}|{:+d}|{:x}|{:5}|{:5}|'.format('a', 'b', 'cd', 'ef', 42, 3.14159, 1234567, 5, 255, 42, 'ab')",
     "    a|b    |  cd  |**ef***|00042|3.14|1,234,567|+5|ff|   42|ab   |"},
    {"'{:.1%} {:08.3f} {:,.2f} {:.2} {:b}'.format(0.256, -3.14159, 1234567.891, 'abcdef', 5)",
     "25.6% -003.142 1,234,567.89 ab 101"},
    {"-a[0], +a[1], -2.5, - 3 + 5, -(1 + 2), -0.0",
     "(-3, 1, -2.5, 2, -3, -0.0)"},
    {"1 if a else 2, 1 if n else 2, 'a' if 0 else 'b' if 0 else 'c'",
     "(1, 2, 'c')"},
    {"'a' 'b' \"c\", 'tab\\there', 'unié\\x41\\101', 'back\\\\slash', 'q\\'q', \"d\\\"d\", 'keep\\d'",
     "('abc', 'tab\\there', 'uniéAA', 'back\\\\slash', \"q'q\", 'd\"d', 'keep\\\\d')"},
    {"1_000, 0x1F, 0b101, 0o17, 1_0.5, 2e3",
     "(1000, 31, 5, 15, 10.5, 2000.0)"},
    {"big, big + 1, big * 2, f, f * 2, 1.0, 3.0 * 2, 10 / 4",
     "(9007199254740993, 9007199254740994, 18014398509481986, 2.675, 5.35, 1.0, 6.0, 2.5)"},
    {"{'a': 1, 2: 'b', None: 3, 1.5: 4, (1, 2): 5}, {'a': 1, 'a': 2}, {1: 'x'}[1], {1: 'x'}[1.0], {(1, 2): 'p'}[(1, 2)]",
     "({'a': 1, 2: 'b', None: 3, 1.5: 4, (1, 2): 5}, {'a': 2}, 'x', 'x', 'p')"},
    {"d.items(), d.keys(), d.values()",
     "([('x', 1), ('y', {'z': [1, 2, None]}), ('it', \"it's\")], ['x', 'y', 'it'], [1, {'z': [1, 2, None]}, \"it's\"])"},
    {"a.index(2), a.count(1), (1, 2, 1).count(1), (5, 6).index(6)",
     "(2, 1, 2, 1)"},
    {"1 is not none",
     "True"},
};

static void test_expressions() {
  String source(g_pool);
  for (const Expected& e : kExpressions) {
    source.clear();
    CHECK(source.append("{{ ") && source.append(e.source) && source.append(" }}"));
    check(__LINE__, source, kExpressionVariables, e.result);
  }
}

// ---- the language

static const Case kLanguage[] = {
    // Blanks around tags: trim_blocks, lstrip_blocks and the signs.
    {__LINE__, "a\n", "{}", "a"},
    {__LINE__, "a\n\n", "{}", "a\n"},
    {__LINE__, "a\r\nb\rc\r\n", "{}", "a\nb\nc"},
    {__LINE__, "{% if 1 %}\nx\n{% endif %}\ny", "{}", "x\ny"},
    {__LINE__, "  {% if 1 %}\n  x\n  {% endif %}\n  y", "{}", "  x\n  y"},
    {__LINE__, "a  {% if 1 %}  b  {% endif %}  c", "{}", "a    b    c"},
    {__LINE__, "a \n {%- if 1 -%} \n b \n {%- endif -%} \n c", "{}", "abc"},
    {__LINE__, "a\n  {%+ if 1 %}b{% endif +%}\nc", "{}", "a\n  b\nc"},
    {__LINE__, "  {{ 1 }}\n  {{- 2 -}}  \n 3", "{}", "  123"},
    {__LINE__, "{{ 1 }}\n", "{}", "1"},
    {__LINE__, "{{ 1 }}\n\n{{ 2 }}", "{}", "1\n\n2"},
    {__LINE__, "a\n  {# note #}\nb {# c -#} \n d{#- e #} f", "{}", "a\nb d f"},
    {__LINE__, "{% if 1 %}\n\n{% endif %}x", "{}", "\nx"},
    {__LINE__, "{#-#}a{##}b", "{}", "ab"},
    {__LINE__, "{% raw %}{{ x }} {% if %}{% endraw %}!", "{}", "{{ x }} {% if %}!"},
    {__LINE__, "{%- raw -%}  {{ x }}  {%- endraw -%}  !", "{}", "{{ x }}!"},
    {__LINE__, "a { b } {a} %} }}", "{}", "a { b } {a} %} }}"},
    {__LINE__, "{{ {'a': {'b': 1}} }}", "{}", "{'a': {'b': 1}}"},
    {__LINE__, "{{ '}}' }}{{ \"%}\" }}", "{}", "}}%}"},
    {__LINE__, "{{-1}}", "{}", "1"},
    {__LINE__, "{{ 'a\nb' }}", "{}", "a\nb"},
    // if
    {__LINE__, "{% if a %}1{% elif b %}2{% elif c %}3{% else %}4{% endif %}", "{\"b\": 0, \"c\": [0]}", "3"},
    {__LINE__, "{% if a %}1{% elif b %}2{% else %}4{% endif %}", "{\"b\": \"\"}", "4"},
    {__LINE__, "{{ 1 if false }}|{{ (1 if false) is defined }}", "{}", "|False"},
    // for
    {__LINE__, "{% for x in xs %}{{ loop.index }}{{ loop.index0 }}{{ loop.revindex }}{{ loop.revindex0 }}{{ loop.first }}{{ loop.last }}{{ loop.length }}:{{ x }};{% endfor %}", "{\"xs\": [\"a\", \"b\"]}",
     "1021TrueFalse2:a;2110FalseTrue2:b;"},
    {__LINE__, "{% for x in [1,2,3] %}{{ loop.previtem }}<{{ x }}>{{ loop.nextitem }} {% endfor %}", "{}", "<1>2 1<2>3 2<3> "},
    {__LINE__, "{% for x in [1,2,3,4] if x % 2 == 0 %}{{ loop.index }}/{{ loop.length }}={{ x }}{{ ',' if not loop.last }}{% endfor %}", "{}", "1/2=2,2/2=4"},
    {__LINE__, "{% for x in [] %}a{% else %}none{% endfor %}{% for x in [1] if x > 1 %}a{% else %}none{% endfor %}{% for x in nothing %}a{% else %}u{% endfor %}", "{}", "nonenoneu"},
    {__LINE__, "{% for k, v in d.items() %}{{ k }}={{ v }};{% endfor %}{% for k in d %}{{ k }}{% endfor %}", "{\"d\": {\"b\": 1, \"a\": 2}}", "b=1;a=2;ba"},
    {__LINE__, "{% for a, (b, c) in [(1, (2, 3)), [4, 'xy']] %}{{ a }}{{ b }}{{ c }} {% endfor %}", "{}", "123 4xy "},
    {__LINE__, "{% for c in 'aéz' %}{{ c }}.{% endfor %}", "{}", "a.é.z."},
    {__LINE__, "{% for x in range(10) %}{% if x == 2 %}{% continue %}{% endif %}{% if x == 4 %}{% break %}{% endif %}{{ x }}{% endfor %}", "{}", "013"},
    {__LINE__, "{% for x in 1, 2 %}{% for y in 'ab' %}{{ loop.index }}{{ x }}{{ y }}{% endfor %}{{ loop.index }}|{% endfor %}", "{}", "11a21b1|12a22b2|"},
    {__LINE__, "{% for x in [1,2,3] %}{{ loop.cycle('odd', 'even') }} {{ loop.changed(x > 1) }} {% endfor %}", "{}", "odd True even True odd False "},
    {__LINE__, "{% for n in t recursive %}{{ loop.depth }}{{ n.v }}{% if n.c %}({{ loop(n.c) }}){% endif %}{% endfor %}", "{\"t\": [{\"v\": \"a\", \"c\": [{\"v\": \"b\"}, {\"v\": \"c\"}]}, {\"v\": \"d\"}]}", "1a(2b2c)1d"},
    {__LINE__, "{% set l = [1] %}{% for x in l %}{{ x }}{% if x < 4 %}{% set _ = l.append(x + 1) %}{% endif %}{% endfor %}", "{}", "1234"},
    // set and scopes
    {__LINE__, "{% set x = 1 %}{% for i in [1, 2] %}{{ x }}{% set x = x + i %}{{ x }} {% endfor %}{{ x }}", "{}", "12 13 1"},
    {__LINE__, "{% set ns = namespace(n=0, s='a') %}{% for i in range(4) %}{% set ns.n = ns.n + i %}{% endfor %}{{ ns.n }}{{ ns.s }}{{ ns.zz is defined }}{{ ns['n'] }}", "{}", "6aFalse6"},
    {__LINE__, "{% if true %}{% set x = 5 %}{% endif %}{{ x }}", "{}", "5"},
    {__LINE__, "{% set a, b = 1, 'z' %}{{ a }}{{ b }}{% set (c, d) = [b, a] %}{{ c }}{{ d }}", "{}", "1zz1"},
    {__LINE__, "{% set t = 1, %}{{ t }}{% set u = () %}{{ u }}", "{}", "(1,)()"},
    {__LINE__, "{% set x %}\na{{ 1 + 1 }}\n{% endset %}[{{ x }}]{% set y | upper | trim %} abc {% endset %}[{{ y }}]", "{}", "[a2\n][ABC]"},
    {__LINE__, "{% set x = 1 %}{% set y %}{% set x = 2 %}{{ x }}{% endset %}{{ x }}{{ y }}", "{}", "12"},
    {__LINE__, "{% with a = 1, b = 2 %}{{ a }}{{ b }}{% set c = 3 %}{% endwith %}{{ a }}{{ c }}", "{}", "12"},
    {__LINE__, "{% filter upper | replace('B', '-') %}abc{{ 'd' }}{% endfilter %}", "{}", "A-CD"},
    {__LINE__, "{% generation %}a{{ 1 }}{% endgeneration %}b", "{}", "a1b"},
    {__LINE__, "{% set l = [] %}{% do l.append(1) %}{% do l.extend([2, 3]) %}{% do l.insert(0, 9) %}{{ l }}{{ l.pop() }}{{ l.pop(0) }}{{ l }}", "{}", "[9, 1, 2, 3]39[1, 2]"},
    {__LINE__, "{% set d = {} %}{% do d.update({'a': 1}) %}{% do d.update(b=2) %}{{ d }}{{ d.pop('a') }}{{ d.setdefault('c', 3) }}{{ d }}", "{}", "{'a': 1, 'b': 2}13{'b': 2, 'c': 3}"},
    // macros
    {__LINE__, "{% macro m(a, b='x', c=a) %}{{ a }}{{ b }}{{ c }};{% endmacro %}{{ m(1) }}{{ m(1, 2, 3) }}{{ m(c=5, a=4) }}{{ m() }}", "{}", "1x1;123;4x5;x;"},
    {__LINE__, "{%- macro m(n) -%}{% if n > 0 %}{{ n }}{{ m(n - 1) }}{% endif %}{%- endmacro -%}{{ m(3) }}", "{}", "321"},
    {__LINE__, "{% macro m() %}{{ y }}{% endmacro %}{% set y = 7 %}{{ m() }}{% for y in [1] %}{{ m() }}{% endfor %}", "{}", "77"},
    {__LINE__, "{% macro m(a) %}{{ a }}{{ varargs }}{{ kwargs }}{% endmacro %}{{ m(1, 2, 3, k=4) }}", "{}", "1(2, 3){'k': 4}"},
    {__LINE__, "{% macro box(t) %}<{{ t }}>{{ caller() }}</{{ t }}>{% endmacro %}{% call box('b') %}in{{ 1 }}{% endcall %}", "{}", "<b>in1</b>"},
    {__LINE__, "{% macro each(l) %}{% for x in l %}{{ caller(x) }}{% endfor %}{% endmacro %}{% call(v) each([1, 2]) %}[{{ v }}]{% endcall %}", "{}", "[1][2]"},
    {__LINE__, "{% set ns = namespace() %}{% for i in [1, 2] %}{% macro m() %}{{ i }}{% endmacro %}{% if i == 1 %}{% set ns.m = m %}{% endif %}{% endfor %}{{ ns.m() }}", "{}", "1"},
    {__LINE__, "{% macro m(a, b) %}{{ a }}{{ b }}{% endmacro %}{{ m(*[1, 2]) }}{{ m(**{'b': 1, 'a': 2}) }}", "{}", "1221"},
    // undefined and none
    {__LINE__, "[{{ x }}{{ d.x }}{{ d['x'] }}{{ l[5] }}{{ none.x }}{{ 'a' ~ x ~ 1 }}{{ x|length }}{{ x|default('D') }}{{ ''|default('E') }}{{ ''|default('F', true) }}{{ none|d('G') }}]", "{\"d\": {}, \"l\": []}", "[a10DFNone]"},
    {__LINE__, "{{ x is defined }}{{ x is undefined }}{{ x == y }}{{ x == none }}{{ not x }}{{ 'a' in x }}{{ d.a is none }}{{ d.a is not none }}", "{\"d\": {\"a\": null}}", "FalseTrueTrueFalseTrueFalseTrueFalse"},
    {__LINE__, "{{ none }}{{ true }}{{ false }}{{ True }}{{ None }}{{ 1.0 }}{{ l }}", "{\"l\": [null, true, 1.5, \"x\"]}", "NoneTrueFalseTrueNone1.0[None, True, 1.5, 'x']"},
    // An attribute is a method first, an index a member first.
    {__LINE__, "{{ d['items'] }}{{ d.items() }}{{ d.name }}{{ d.get('keys') }}", "{\"d\": {\"items\": 1, \"name\": \"n\"}}", "1[('items', 1), ('name', 'n')]nNone"},
    {__LINE__, "{{ l.0.a }}{{ l[0]['a'] }}{{ l[-1].a }}", "{\"l\": [{\"a\": 1}, {\"a\": 2}]}", "112"},
    // Operators that Python does not have, and how filters and tests bind.
    {__LINE__, "{{ 1 ~ 2 + 3 }}", "{}", "!line 1: unsupported operand types for +: 'str' and 'int'"},
    {__LINE__, "{{ 'a' ~ 1 ~ none ~ [1] }}{{ 2 * 3 ~ 4 }}", "{}", "a1None[1]64"},
    {__LINE__, "{{ 'n' + 5 | string + 'x' }}{{ -5 | abs }}{{ 'a' + 'b' | upper }}", "{}", "n5x5aB"},
    {__LINE__, "{{ not x is defined }}{{ 4 is divisibleby 2 }}{{ 4 is divisibleby(3) }}{{ 1 + 1 is number }}{{ 3 is odd and 2 is even }}", "{}", "TrueTrueFalse2True"},
    {__LINE__, "{{ 2 ** 3 ** 2 }}{{ -2 ** 2 }}", "{}", "644"},
    // Tests
    {__LINE__, "{{ 1 is integer }}{{ true is integer }}{{ 1.5 is float }}{{ 1 is float }}{{ true is boolean }}{{ 'a' is string }}{{ 1 is string }}{{ {} is mapping }}{{ [] is mapping }}", "{}", "TrueFalseTrueFalseTrueTrueFalseTrueFalse"},
    {__LINE__, "{{ [] is sequence }}{{ 'a' is sequence }}{{ {} is sequence }}{{ 1 is sequence }}{{ 1 is iterable }}{{ 'a' is iterable }}{{ true is true }}{{ 1 is true }}{{ false is false }}", "{}", "TrueTrueTrueFalseFalseTrueTrueFalseTrue"},
    {__LINE__, "{{ 1 is eq 1 }}{{ 1 is equalto 2 }}{{ 1 is ne 2 }}{{ 1 is lt 2 }}{{ 1 is gt(2) }}{{ 2 is ge 2 }}{{ 2 is le 1 }}{{ 1 is in [1] }}{{ 'ab' is lower }}{{ 'AB' is upper }}{{ range is callable }}{{ 5 is not none }}", "{}",
     "TrueFalseTrueTrueFalseTrueFalseTrueTrueTrueTrueTrue"},
    // Filters
    {__LINE__, "{{ d|tojson }}|{{ d|tojson(indent=2) }}|{{ []|tojson(indent=2) }}{{ {}|tojson }}", "{\"d\": {\"b\": [1, 2.0, null, true], \"a\": {\"é\": \"<'\\\"\\n\\u0001\"}, \"c\": []}}",
     "{\"b\": [1, 2.0, null, true], \"a\": {\"é\": \"<'\\\"\\n\\u0001\"}, \"c\": []}|"
     "{\n  \"b\": [\n    1,\n    2.0,\n    null,\n    true\n  ],\n  \"a\": {\n    \"é\": \"<'\\\"\\n\\u0001\"\n  },\n  \"c\": []\n}|[]{}"},
    {__LINE__, "{{ d|tojson(ensure_ascii=true) }}{{ d|tojson(separators=(',', ':')) }}{{ {'b': 1, 'a': 2}|tojson(sort_keys=true) }}{{ {1: 2, none: 3}|tojson }}", "{\"d\": [\"é\U0001F600\", 1]}",
     "[\"\\u00e9\\ud83d\\ude00\", 1][\"é\U0001F600\",1]{\"a\": 2, \"b\": 1}{\"1\": 2, \"null\": 3}"},
    {__LINE__, "{{ ' a '|trim }}{{ 'xax'|trim('x') }}{{ [1,2]|length }}{{ 'éé'|count }}{{ 'a'|upper }}{{ 'A'|lower }}{{ 'ab cd-ef (gh'|title }}{{ 'aB'|capitalize }}", "{}", "aa22AaAb Cd-Ef (GhAb"},
    {__LINE__, "{{ [1,'a',none]|join(', ') }}{{ us|join('/', attribute='n') }}{{ 'abc'|join('.') }}{{ [1,2]|join }}", "{\"us\": [{\"n\": 1}, {\"n\": 2}]}", "1, a, None1/2a.b.c12"},
    {__LINE__, "{{ [1,2]|first }}{{ [1,2]|last }}{{ 'abc'|first }}{{ []|first }}{{ 'ab'|list }}{{ {'a': 1}|list }}{{ 12|string|length }}", "{}", "12a['a', 'b']['a']2"},
    {__LINE__, "{{ '42'|int }}{{ ' -7 '|int }}{{ '3.9'|int }}{{ 'x'|int }}{{ 'x'|int(5) }}{{ 'ff'|int(base=16) }}{{ 2.9|int }}{{ -2.9|int }}{{ none|int }}{{ true|int }}", "{}", "42-7305" "2552" "-201"},
    {__LINE__, "{{ '1.5'|float }} {{ 2|float }} {{ 'x'|float }} {{ 'x'|float(1) }} {{ '1e3'|float }} {{ '-inf'|float }}", "{}", "1.5 2.0 0.0 1 1000.0 -inf"},
    {__LINE__, "{{ 42.55|round }} {{ 42.55|round(1, 'floor') }} {{ 2.675|round(2) }} {{ 2.5|round }} {{ 3.5|round }} {{ 42|round }} {{ 1.2|round(0, 'ceil') }} {{ -1.25|round(1) }} {{ 1234|round(-2) }} {{ 0.1|round(5) }}", "{}",
     "43.0 42.5 2.67 2.0 4.0 42 2.0 -1.2 1200 0.1"},
    {__LINE__, "{{ -3|abs }}{{ -3.5|abs }}{{ 'aXbX'|replace('X', '-') }}{{ 'aXbX'|replace('X', '-', 1) }}{{ 'abc'|reverse }}{{ [1,2]|reverse|list }}", "{}", "33.5a-b-a-bXcba[2, 1]"},
    {__LINE__, "{{ ['b','A','c']|sort }}{{ ['b','A','c']|sort(case_sensitive=true, reverse=true) }}{{ us|sort(attribute='n')|map(attribute='v')|list }}{{ [3,1,2]|sort(true) }}", "{\"us\": [{\"n\": 2, \"v\": \"x\"}, {\"n\": 1, \"v\": \"y\"}, {\"n\": 2, \"v\": \"z\"}]}",
     "['A', 'b', 'c']['c', 'b', 'A']['y', 'x', 'z'][3, 2, 1]"},
    {__LINE__, "{{ ['a','A','b','a']|unique|list }}{{ ['a','A']|unique(true)|list }}{{ [3,1,2]|min }}{{ [3,1,2]|max }}{{ ['b','C']|max }}{{ [1,2.5]|sum }}{{ us|sum(attribute='n') }}{{ us|sum('n', 10) }}", "{\"us\": [{\"n\": 2}, {\"n\": 3}]}",
     "['a', 'b']['a', 'A']13C3.5515"},
    {__LINE__, "{{ us|map(attribute='n')|list }}{{ us|map(attribute='q', default='-')|join }}{{ ['a','b']|map('upper')|join }}{{ ['1','2']|map('int')|sum }}{{ ['ab']|map('replace', 'a', 'c')|first }}{{ us|map(attribute='d.e')|first }}", "{\"us\": [{\"n\": 2, \"d\": {\"e\": 9}}]}",
     "[2]-AB3cb9"},
    {__LINE__, "{{ [0,1,'',2]|select|list }}{{ [0,1,2,3]|select('odd')|list }}{{ [0,1,2,3]|reject('odd')|list }}{{ [1,5]|select('gt', 2)|list }}{{ [0,1]|reject|list }}", "{}", "[1, 2][1, 3][0, 2][5][0]"},
    {__LINE__, "{{ us|selectattr('role', 'equalto', 'user')|map(attribute='c')|join }}{{ us|rejectattr('role', '==', 'user')|map(attribute='c')|join }}{{ us|selectattr('x')|list|length }}{{ us|selectattr('x', 'defined')|list|length }}{{ us|rejectattr('x')|list|length }}",
     "{\"us\": [{\"role\": \"user\", \"c\": \"a\", \"x\": 0}, {\"role\": \"tool\", \"c\": \"b\"}, {\"role\": \"user\", \"c\": \"c\", \"x\": 1}]}", "acb122"},
    {__LINE__, "{{ {'a': 1}|items|list }}{{ {'b': 1, 'A': 2}|dictsort }}{{ {'b': 1, 'a': 2}|dictsort(by='value', reverse=true) }}", "{}", "[('a', 1)][('A', 2), ('b', 1)][('a', 2), ('b', 1)]"},
    {__LINE__, "{{ [1,2,3]|batch(2)|list }}{{ [1,2,3]|batch(2, 0)|list }}{{ [1,2,3,4]|slice(3)|list }}{{ [1,2,3,4]|slice(3, 'x')|list }}", "{}", "[[1, 2], [3]][[1, 2], [3, 0]][[1, 2], [3], [4]][[1, 2], [3, 'x'], [4, 'x']]"},
    {__LINE__, "{% for k, g in us|groupby('r') %}{{ k }}:{{ g|map(attribute='n')|join(',') }};{% endfor %}", "{\"us\": [{\"r\": \"b\", \"n\": 1}, {\"r\": \"a\", \"n\": 2}, {\"r\": \"b\", \"n\": 3}]}", "a:2;b:1,3;"},
    {__LINE__, "{{ '<a href=\"x\">&\\''|e }}{{ '<'|safe }}{{ '<'|escape }}", "{}", "&lt;a href=&#34;x&#34;&gt;&amp;&#39;<&lt;"},
    {__LINE__, "{{ 'a\\nb\\n\\nc'|indent }}|{{ 'a\\n\\nb'|indent(2, true, true) }}|{{ 'a\\n'|indent(1) }}|{{ 'a\\nb'|indent('> ') }}", "{}", "a\n    b\n\n    c|  a\n  \n  b|a\n|a\n> b"},
    {__LINE__, "{{ 'one two three four'|truncate(10) }}|{{ 'one two three four'|truncate(10, true) }}|{{ 'one two'|truncate(5) }}|{{ 'one two three'|wordcount }}|{{ 'ab'|center(6) }}|{{ '%s-%s'|format(1, 'b') }}", "{}",
     "one...|one two...|one two|3|  ab  |1-b"},
    {__LINE__, "{{ [1,2]|map('string')|join('+') }}{{ 'x'|attr('nope') is defined }}{{ {'a': 1}|attr('a') is defined }}", "{}", "1+2FalseFalse"},
    // Functions
    {__LINE__, "{{ range(3) }}{{ range(1, 4)|list }}{{ range(5, 0, -2)|list }}{{ range(3, 0)|list }}{{ dict(a=1, b='x') }}{{ dict({'q': 1}, r=2) }}{{ dict([('a', 1)]) }}", "{}", "[0, 1, 2][1, 2, 3][5, 3, 1][]{'a': 1, 'b': 'x'}{'q': 1, 'r': 2}{'a': 1}"},
    {__LINE__, "{{ strftime_now('%Y-%m-%d %H:%M:%S|%B %b %A %a|%d %-d %e|%I %p|%y %j|%%|%q') }}", "{}", "2026-12-05 15:04:09|December Dec Saturday Sat|05 5  5|03 PM|26 339|%|%q"},
    {__LINE__, "{% set j = joiner(', ') %}{% for x in 'abc' %}{{ j() }}{{ x }}{% endfor %}{% set c = cycler('a', 'b') %}{{ c.next() }}{{ c.next() }}{{ c.next() }}{{ c.current }}", "{}", "a, b, caba" "b"},
    {__LINE__, "{{ strftime_now is defined }}{{ foo is defined }}{% set range = 3 %}{{ range }}", "{}", "TrueFalse3"},
    // A macro that calls a filter block inside a filter block: the inner text does not take the outer one's place.
    {__LINE__, "{% macro m() %}{% filter upper %}x{% endfilter %}{% endmacro %}{% filter replace('a', m()) %}a{% endfilter %}", "{}", "X"},
    {__LINE__, "{{ x.y.z }}{{ 'a'.upper().lower() }}{{ ('a' ~ 'b').upper() }}{{ [1,2][0] }}{{ {'a': 5}.a }}", "{\"x\": {\"y\": {\"z\": 1}}}", "1aAB15"},
};

static const Case kErrors[] = {
    {__LINE__, "a\n{{ raise_exception('Only ' ~ 'this') }}", "{}", "!Only this"},
    {__LINE__, "{% if 1 %}\n\n{{ x.y }}{% endif %}", "{}", "!line 3: 'x' is undefined"},
    {__LINE__, "{{ d.x.y }}", "{\"d\": {}}", "!line 1: 'dict object' has no attribute 'x'"},
    {__LINE__, "{{ 'a' + x }}", "{}", "!line 1: 'x' is undefined"},
    {__LINE__, "{{ 'a' + 1 }}", "{}", "!line 1: unsupported operand types for +: 'str' and 'int'"},
    {__LINE__, "{{ 1 // 0 }}", "{}", "!line 1: division by zero"},
    {__LINE__, "{{ 1 % 0 }}", "{}", "!line 1: division by zero"},
    {__LINE__, "{{ 1 / 0.0 }}", "{}", "!line 1: division by zero"},
    {__LINE__, "{{ (-9223372036854775807 - 1) // -1 }}", "{}", "!line 1: a number that is too large"},
    {__LINE__, "{{ -(-9223372036854775807 - 1) }}", "{}", "!line 1: a number that is too large"},
    {__LINE__, "{{ (-9223372036854775807 - 1)|abs }}", "{}", "!line 1: a number that is too large"},
    {__LINE__, "{{ 9223372036854775807 + 1 }}", "{}", "!line 1: a number that is too large"},
    {__LINE__, "{{ 10 ** 30 }}", "{}", "!line 1: a number that is too large"},
    {__LINE__, "{{ 1e300|int }}", "{}", "!line 1: cannot convert this float to an integer"},
    {__LINE__, "{{ 99999999999999999999 }}", "{}", "!line 1: a number that is too large: 99999999999999999999"},
    {__LINE__, "{{ 1 < 'a' }}", "{}", "!line 1: 'int' and 'str' cannot be compared"},
    {__LINE__, "{{ 1 in 5 }}", "{}", "!line 1: argument of type 'int' is not iterable"},
    {__LINE__, "{{ 1 in 'a1' }}", "{}", "!line 1: 'in <string>' requires string as left operand, not int"},
    {__LINE__, "{% for x in 5 %}{% endfor %}", "{}", "!line 1: 'int' object is not iterable"},
    {__LINE__, "{% for a, b in [[1]] %}{% endfor %}", "{}", "!line 1: not enough values to unpack"},
    {__LINE__, "{{ x() }}", "{}", "!line 1: 'x' is undefined"},
    {__LINE__, "{{ 'a'() }}", "{}", "!line 1: 'str' object is not callable"},
    {__LINE__, "{{ 'a'.nope() }}", "{}", "!line 1: 'str object' has no attribute 'nope'"},
    {__LINE__, "{{ 1|nope }}", "{}", "!line 1: No filter named 'nope'"},
    {__LINE__, "{{ 1 is nope }}", "{}", "!line 1: No test named 'nope'"},
    {__LINE__, "{% if false %}{{ 1|nope }}{% endif %}ok", "{}", "ok"},
    {__LINE__, "{{ x|tojson }}", "{}", "!line 1: 'x' is undefined"},
    {__LINE__, "{{ range|tojson }}", "{}", "!line 1: Object of type function is not JSON serializable"},
    {__LINE__, "{{ {[]: 1} }}", "{}", "!line 1: unhashable type: 'list'"},
    {__LINE__, "{{ [1][::0] }}", "{}", "!line 1: slice step cannot be zero"},
    {__LINE__, "{{ range(1, 5, 0) }}", "{}", "!line 1: range() arg 3 must not be zero"},
    {__LINE__, "{{ range(1, 2, 3, 4) }}", "{}", "!line 1: range() was given too many arguments"},
    {__LINE__, "{{ 'a'.replace('b') }}", "{}", "!line 1: replace() is missing an argument"},
    {__LINE__, "{{ 'a'|trim(q=1) }}", "{}", "!line 1: trim() got an unexpected argument 'q'"},
    {__LINE__, "{% set d = {} %}{% set d.x = 1 %}", "{}", "!line 1: only the attributes of a namespace can be set"},
    {__LINE__, "{% macro m() %}{% endmacro %}{{ m(1) }}", "{}", "!line 1: macro 'm' was given an argument it does not take"},
    // Not valid templates.
    {__LINE__, "a\n{% if 1 %}\nb", "{}", "!line 3: the template ends, but a block is open: missing endif"},
    {__LINE__, "{% endif %}", "{}", "!line 1: unknown statement 'endif'"},
    {__LINE__, "{% for x in y %}{% endif %}", "{}", "!line 1: unknown statement 'endif'"},
    {__LINE__, "{{ 1 ", "{}", "!line 1: the template ends inside a tag"},
    {__LINE__, "{{ 'a }}", "{}", "!line 1: a text without its closing quote"},
    {__LINE__, "{# a", "{}", "!line 1: a comment without its #}"},
    {__LINE__, "{% raw %}a", "{}", "!line 1: raw without endraw"},
    {__LINE__, "{{ }}", "{}", "!line 1: the tag ends too early"},
    {__LINE__, "{{ 1 2 }}", "{}", "!line 1: unexpected '2'"},
    {__LINE__, "{{ (1 }}", "{}", "!line 1: unexpected '}'"},
    {__LINE__, "{{ 1 + }}", "{}", "!line 1: the tag ends where a value is expected"},
    {__LINE__, "{{ a ! b }}", "{}", "!line 1: unexpected '!'"},
    {__LINE__, "{% include 'x' %}", "{}", "!line 1: unknown statement 'include'"},
    {__LINE__, "{% break %}", "{}", "!line 1: break outside of a loop"},
    {__LINE__, "{% for x in [1] %}{% macro m() %}{% break %}{% endmacro %}{% endfor %}", "{}", "!line 1: break outside of a loop"},
    {__LINE__, "{% set none = 1 %}", "{}", "!line 1: unexpected 'none'"},
};

static void test_language() {
  for (const Case& c : kLanguage) check(c.line, c.source, c.variables, c.result);
  for (const Case& c : kErrors) check(c.line, c.source, c.variables, c.result);
}

// ---- the templates of models

static void read_file(const char* name, String* out) {
  char path[256];
  snprintf(path, sizeof path, "tests/data/ai/%s", name);
  FILE* f = fopen(path, "rb");
  CHECK(f != nullptr);
  if (!f) return;
  char part[4096];
  for (size_t n; (n = fread(part, 1, sizeof part, f)) > 0;) CHECK(out->append(StringView(part, n)));
  fclose(f);
}

#define TOOLS "[{\"type\": \"function\", \"function\": {\"name\": \"get_weather\", \"description\": \"The weather\", \"parameters\": {\"type\": \"object\", \"properties\": {\"city\": {\"type\": \"string\"}}, \"required\": [\"city\"]}}}]"
#define TOOL "{\"type\": \"function\", \"function\": {\"name\": \"get_weather\", \"description\": \"The weather\", \"parameters\": {\"type\": \"object\", \"properties\": {\"city\": {\"type\": \"string\"}}, \"required\": [\"city\"]}}}"
#define TOOL_CALL "{\"role\": \"assistant\", \"content\": \"\", \"tool_calls\": [{\"id\": \"call12345\", \"type\": \"function\", \"function\": {\"name\": \"get_weather\", \"arguments\": {\"city\": \"Paris\"}}}]}"
#define TOOL_RESULT "{\"role\": \"tool\", \"tool_call_id\": \"call12345\", \"name\": \"get_weather\", \"content\": \"{\\\"temp\\\": 18}\"}"
#define SYSTEM_MESSAGE "{\"role\": \"system\", \"content\": \"Be brief.\"}"
#define USER_MESSAGE "{\"role\": \"user\", \"content\": \"Weather in Paris?\"}"

static const char kConversation[] = "{\"messages\": [" SYSTEM_MESSAGE ", " USER_MESSAGE ", " TOOL_CALL ", " TOOL_RESULT
    ", {\"role\": \"assistant\", \"content\": \"It is 18 degrees.\"}, {\"role\": \"user\", \"content\": \"Thanks!\"}], \"tools\": " TOOLS
    ", \"add_generation_prompt\": true, \"bos_token\": \"<s>\", \"eos_token\": \"</s>\"}";

#define QWEN_TOOLS "# Tools\n\nYou may call one or more functions to assist with the user query.\n\nYou are provided with function signatures within <tools></tools> XML tags:\n<tools>\n" TOOL \
    "\n</tools>\n\nFor each function call, return a json object with function name and arguments within <tool_call></tool_call> XML tags:\n<tool_call>\n" \
    "{\"name\": <function-name>, \"arguments\": <args-json-object>}\n</tool_call><|im_end|>\n"

static void test_qwen() {
  String source(g_pool);
  read_file("qwen3.jinja", &source);
  check(__LINE__, source, kConversation,
        "<|im_start|>system\nBe brief.\n\n" QWEN_TOOLS
        "<|im_start|>user\nWeather in Paris?<|im_end|>\n"
        "<|im_start|>assistant\n<tool_call>\n{\"name\": \"get_weather\", \"arguments\": {\"city\": \"Paris\"}}\n</tool_call><|im_end|>\n"
        "<|im_start|>user\n<tool_response>\n{\"temp\": 18}\n</tool_response><|im_end|>\n"
        "<|im_start|>assistant\nIt is 18 degrees.<|im_end|>\n"
        "<|im_start|>user\nThanks!<|im_end|>\n"
        "<|im_start|>assistant\n");
  // In the middle of using tools: the reasoning since the last question stays, two results share one turn, arguments may be text.
  check(__LINE__, source,
        "{\"messages\": [" USER_MESSAGE ", {\"role\": \"assistant\", \"content\": \"<think>\\nLook it up.\\n</think>\\n\\nChecking.\", \"tool_calls\": [{\"name\": \"a\", \"arguments\": \"{}\"}, {\"function\": {\"name\": \"b\", \"arguments\": {\"n\": [1, 2.5]}}}]}, "
        TOOL_RESULT ", " TOOL_RESULT "], \"tools\": " TOOLS ", \"add_generation_prompt\": true, \"enable_thinking\": false}",
        "<|im_start|>system\n" QWEN_TOOLS
        "<|im_start|>user\nWeather in Paris?<|im_end|>\n"
        "<|im_start|>assistant\n<think>\nLook it up.\n</think>\n\nChecking.\n<tool_call>\n{\"name\": \"a\", \"arguments\": {}}\n</tool_call>\n<tool_call>\n{\"name\": \"b\", \"arguments\": {\"n\": [1, 2.5]}}\n</tool_call><|im_end|>\n"
        "<|im_start|>user\n<tool_response>\n{\"temp\": 18}\n</tool_response>\n<tool_response>\n{\"temp\": 18}\n</tool_response><|im_end|>\n"
        "<|im_start|>assistant\n<think>\n\n</think>\n\n");
  // An earlier answer loses its reasoning.
  check(__LINE__, source,
        "{\"messages\": [" SYSTEM_MESSAGE ", " USER_MESSAGE ", {\"role\": \"assistant\", \"content\": \"<think>\\nHm.\\n</think>\\n\\nSunny.\"}, {\"role\": \"user\", \"content\": \"Ok\"}]}",
        "<|im_start|>system\nBe brief.<|im_end|>\n<|im_start|>user\nWeather in Paris?<|im_end|>\n<|im_start|>assistant\nSunny.<|im_end|>\n<|im_start|>user\nOk<|im_end|>\n");
}

static void test_granite() {
  String source(g_pool);
  read_file("granite-moe.jinja", &source);
  check(__LINE__, source, "{\"messages\": [" USER_MESSAGE "], \"tools\": " TOOLS ", \"add_generation_prompt\": true}",
        "<|start_of_role|>system<|end_of_role|>Knowledge Cutoff Date: April 2024.\nToday's Date: December 05, 2026.\nYou are Granite, developed by IBM."
        " You are a helpful AI assistant with access to the following tools. When a tool is required to answer the user's query, respond with <|tool_call|> followed by a JSON list of tools used."
        " If a tool does not exist in the provided list of tools, notify the user that you do not have the ability to fulfill the request.<|end_of_text|>\n"
        "<|start_of_role|>tools<|end_of_role|>[\n    {\n        \"type\": \"function\",\n        \"function\": {\n            \"name\": \"get_weather\",\n            \"description\": \"The weather\",\n"
        "            \"parameters\": {\n                \"type\": \"object\",\n                \"properties\": {\n                    \"city\": {\n                        \"type\": \"string\"\n"
        "                    }\n                },\n                \"required\": [\n                    \"city\"\n                ]\n            }\n        }\n    }\n]<|end_of_text|>\n"
        "<|start_of_role|>user<|end_of_role|>Weather in Paris?<|end_of_text|>\n<|start_of_role|>assistant<|end_of_role|>");
  check(__LINE__, source,
        "{\"messages\": [" SYSTEM_MESSAGE ", " USER_MESSAGE "], \"documents\": [{\"text\": \"One.\"}, {\"text\": \"Two.\"}], \"controls\": {\"length\": \"short\"}, \"add_generation_prompt\": true}",
        "<|start_of_role|>system<|end_of_role|>Be brief.<|end_of_text|>\n<|start_of_role|>documents<|end_of_role|>Document 0\nOne.\n\nDocument 1\nTwo.<|end_of_text|>\n"
        "<|start_of_role|>user<|end_of_role|>Weather in Paris?<|end_of_text|>\n<|start_of_role|>assistant {\"length\": \"short\"}<|end_of_role|>");
  check(__LINE__, source, "{\"messages\": [" USER_MESSAGE "]}",
        "<|start_of_role|>system<|end_of_role|>Knowledge Cutoff Date: April 2024.\nToday's Date: December 05, 2026.\nYou are Granite, developed by IBM. You are a helpful AI assistant.<|end_of_text|>\n"
        "<|start_of_role|>user<|end_of_role|>Weather in Paris?<|end_of_text|>\n");
}

static void test_smollm() {
  String source(g_pool);
  read_file("smollm2.jinja", &source);
  check(__LINE__, source, "{\"messages\": [" USER_MESSAGE "], \"add_generation_prompt\": true}",
        "<|im_start|>system\nYou are a helpful AI assistant named SmolLM, trained by Hugging Face<|im_end|>\n<|im_start|>user\nWeather in Paris?<|im_end|>\n<|im_start|>assistant\n");
  check(__LINE__, source, "{\"messages\": [" SYSTEM_MESSAGE ", " USER_MESSAGE "]}", "<|im_start|>system\nBe brief.<|im_end|>\n<|im_start|>user\nWeather in Paris?<|im_end|>\n");
}

// Templates in the manner of other families, for the features theirs use.
static const char kLlamaStyle[] = R"({{- bos_token }}
{%- if custom_tools is defined %}
    {%- set tools = custom_tools %}
{%- endif %}
{%- if not date_string is defined %}
    {%- set date_string = strftime_now("%d %b %Y") %}
{%- endif %}
{%- if not tools is defined %}
    {%- set tools = none %}
{%- endif %}
{%- if messages[0]['role'] == 'system' %}
    {%- set system_message = messages[0]['content']|trim %}
    {%- set messages = messages[1:] %}
{%- else %}
    {%- set system_message = "" %}
{%- endif %}
{{- "<|start_header_id|>system<|end_header_id|>\n\n" }}
{{- "Today Date: " + date_string + "\n\n" }}
{%- if tools is not none %}
    {{- 'Respond in the format {"name": function name, "parameters": dictionary of argument name and its value}.' }}
    {%- for t in tools %}
        {{- t | tojson(indent=4) }}
        {{- "\n\n" }}
    {%- endfor %}
{%- endif %}
{{- system_message }}
{{- "<|eot_id|>" }}
{%- for message in messages %}
    {%- if not (message.role == 'ipython' or message.role == 'tool' or 'tool_calls' in message) %}
        {{- '<|start_header_id|>' + message['role'] + '<|end_header_id|>\n\n'+ message['content'] | trim + '<|eot_id|>' }}
    {%- elif 'tool_calls' in message %}
        {%- if not message.tool_calls|length == 1 %}
            {{- raise_exception("This model only supports single tool-calls at once!") }}
        {%- endif %}
        {%- set tool_call = message.tool_calls[0].function %}
        {{- '<|start_header_id|>assistant<|end_header_id|>\n\n' -}}
        {{- '{"name": "' + tool_call.name + '", ' }}
        {{- '"parameters": ' }}
        {{- tool_call.arguments | tojson }}
        {{- "}" }}
        {{- "<|eot_id|>" }}
    {%- elif message.role == "tool" or message.role == "ipython" %}
        {{- "<|start_header_id|>ipython<|end_header_id|>\n\n" }}
        {%- if message.content is mapping or message.content is iterable and message.content is not string %}
            {{- message.content | tojson }}
        {%- else %}
            {{- message.content }}
        {%- endif %}
        {{- "<|eot_id|>" }}
    {%- endif %}
{%- endfor %}
{%- if add_generation_prompt %}
    {{- '<|start_header_id|>assistant<|end_header_id|>\n\n' }}
{%- endif %}
)";

static const char kMistralStyle[] = R"({%- if messages[0]["role"] == "system" %}
    {%- set system_message = messages[0]["content"] %}
    {%- set loop_messages = messages[1:] %}
{%- else %}
    {%- set loop_messages = messages %}
{%- endif %}
{%- set user_messages = loop_messages | selectattr("role", "equalto", "user") | list %}

{%- set ns = namespace() %}
{%- set ns.index = 0 %}
{%- for message in loop_messages %}
    {%- if not (message.role == "tool" or (message.tool_calls is defined and message.tool_calls is not none)) %}
        {%- if (message["role"] == "user") != (ns.index % 2 == 0) %}
            {{- raise_exception("After the optional system message, conversation roles must alternate user/assistant/user/assistant/...") }}
        {%- endif %}
        {%- set ns.index = ns.index + 1 %}
    {%- endif %}
{%- endfor %}

{{- bos_token }}
{%- for message in loop_messages %}
    {%- if message["role"] == "user" %}
        {%- if tools is not none and (message == user_messages[-1]) %}
            {{- "[AVAILABLE_TOOLS] [" }}
            {%- for tool in tools %}
                {%- set tool = tool.function %}
                {{- '{"type": "function", "function": {' }}
                {%- for key, val in tool.items() if key != "return" %}
                    {%- if val is string %}
                        {{- '"' + key + '": "' + val + '"' }}
                    {%- else %}
                        {{- '"' + key + '": ' + val|tojson }}
                    {%- endif %}
                    {%- if not loop.last %}
                        {{- ", " }}
                    {%- endif %}
                {%- endfor %}
                {{- "}}" }}
                {%- if not loop.last %}
                    {{- ", " }}
                {%- else %}
                    {{- "]" }}
                {%- endif %}
            {%- endfor %}
            {{- "[/AVAILABLE_TOOLS]" }}
        {%- endif %}
        {%- if loop.last and system_message is defined %}
            {{- "[INST] " + system_message + "\n\n" + message["content"] + "[/INST]" }}
        {%- else %}
            {{- "[INST] " + message["content"] + "[/INST]" }}
        {%- endif %}
    {%- elif message.tool_calls is defined and message.tool_calls is not none %}
        {{- "[TOOL_CALLS] [" }}
        {%- for tool_call in message.tool_calls %}
            {%- set out = tool_call.function|tojson %}
            {{- out[:-1] }}
            {%- if not tool_call.id is defined or tool_call.id|length != 9 %}
                {{- raise_exception("Tool call IDs should be alphanumeric strings with length 9!") }}
            {%- endif %}
            {{- ', "id": "' + tool_call.id + '"}' }}
            {%- if not loop.last %}
                {{- ", " }}
            {%- else %}
                {{- "]" + eos_token }}
            {%- endif %}
        {%- endfor %}
    {%- elif message["role"] == "assistant" %}
        {{- " " + message["content"]|trim + eos_token}}
    {%- elif message["role"] == "tool" %}
        {{- '[TOOL_RESULTS] {"content": ' + message.content|string + ", " }}
        {{- '"call_id": "' + message.tool_call_id + '"}[/TOOL_RESULTS]' }}
    {%- else %}
        {{- raise_exception("Only user and assistant roles are supported!") }}
    {%- endif %}
{%- endfor %}
)";

static const char kGemmaStyle[] = R"({{ bos_token }}
{%- if messages[0]['role'] == 'system' -%}
    {%- if messages[0]['content'] is string -%}
        {%- set first_user_prefix = messages[0]['content'] + '

' -%}
    {%- else -%}
        {%- set first_user_prefix = messages[0]['content'][0]['text'] + '

' -%}
    {%- endif -%}
    {%- set loop_messages = messages[1:] -%}
{%- else -%}
    {%- set first_user_prefix = "" -%}
    {%- set loop_messages = messages -%}
{%- endif -%}
{%- for message in loop_messages -%}
    {%- if (message['role'] == 'user') != (loop.index0 % 2 == 0) -%}
        {{ raise_exception("Conversation roles must alternate user/assistant/user/assistant/...") }}
    {%- endif -%}
    {%- if (message['role'] == 'assistant') -%}
        {%- set role = "model" -%}
    {%- else -%}
        {%- set role = message['role'] -%}
    {%- endif -%}
    {{ '<start_of_turn>' + role + '
' + (first_user_prefix if loop.first else "") }}
    {%- if message['content'] is string -%}
        {{ message['content'] | trim }}
    {%- elif message['content'] is iterable -%}
        {%- for item in message['content'] -%}
            {%- if item['type'] == 'image' -%}
                {{ '<start_of_image>' }}
            {%- elif item['type'] == 'text' -%}
                {{ item['text'] | trim }}
            {%- endif -%}
        {%- endfor -%}
    {%- else -%}
        {{ raise_exception("Invalid content type") }}
    {%- endif -%}
    {{ '<end_of_turn>
' }}
{%- endfor -%}
{%- if add_generation_prompt -%}
    {{'<start_of_turn>model
'}}
{%- endif -%}
)";

static void test_styles() {
  check(__LINE__, kLlamaStyle, kConversation,
        "<s><|start_header_id|>system<|end_header_id|>\n\nToday Date: 05 Dec 2026\n\n"
        "Respond in the format {\"name\": function name, \"parameters\": dictionary of argument name and its value}."
        "{\n    \"type\": \"function\",\n    \"function\": {\n        \"name\": \"get_weather\",\n        \"description\": \"The weather\",\n        \"parameters\": {\n            \"type\": \"object\",\n"
        "            \"properties\": {\n                \"city\": {\n                    \"type\": \"string\"\n                }\n            },\n            \"required\": [\n                \"city\"\n            ]\n"
        "        }\n    }\n}\n\nBe brief.<|eot_id|>"
        "<|start_header_id|>user<|end_header_id|>\n\nWeather in Paris?<|eot_id|>"
        "<|start_header_id|>assistant<|end_header_id|>\n\n{\"name\": \"get_weather\", \"parameters\": {\"city\": \"Paris\"}}<|eot_id|>"
        "<|start_header_id|>ipython<|end_header_id|>\n\n{\"temp\": 18}<|eot_id|>"
        "<|start_header_id|>assistant<|end_header_id|>\n\nIt is 18 degrees.<|eot_id|>"
        "<|start_header_id|>user<|end_header_id|>\n\nThanks!<|eot_id|>"
        "<|start_header_id|>assistant<|end_header_id|>\n\n");
  check(__LINE__, kLlamaStyle, "{\"messages\": [{\"role\": \"assistant\", \"tool_calls\": []}]}", "!This model only supports single tool-calls at once!");
  check(__LINE__, kMistralStyle, kConversation,
        "<s>[INST] Weather in Paris?[/INST][TOOL_CALLS] [{\"name\": \"get_weather\", \"arguments\": {\"city\": \"Paris\"}, \"id\": \"call12345\"}]</s>"
        "[TOOL_RESULTS] {\"content\": {\"temp\": 18}, \"call_id\": \"call12345\"}[/TOOL_RESULTS] It is 18 degrees.</s>"
        "[AVAILABLE_TOOLS] [{\"type\": \"function\", \"function\": {\"name\": \"get_weather\", \"description\": \"The weather\", \"parameters\": {\"type\": \"object\", \"properties\": {\"city\": {\"type\": \"string\"}}, \"required\": [\"city\"]}}}]"
        "[/AVAILABLE_TOOLS][INST] Be brief.\n\nThanks![/INST]");
  check(__LINE__, kMistralStyle, "{\"messages\": [" USER_MESSAGE ", " USER_MESSAGE "], \"tools\": null}",
        "!After the optional system message, conversation roles must alternate user/assistant/user/assistant/...");
  check(__LINE__, kGemmaStyle,
        "{\"bos_token\": \"<bos>\", \"add_generation_prompt\": true, \"messages\": [" SYSTEM_MESSAGE ", {\"role\": \"user\", \"content\": [{\"type\": \"image\"}, {\"type\": \"text\", \"text\": \" What is it? \"}]}, "
        "{\"role\": \"assistant\", \"content\": \" A cat. \"}]}",
        "<bos><start_of_turn>user\nBe brief.\n\n<start_of_image>What is it?<end_of_turn>\n<start_of_turn>model\nA cat.<end_of_turn>\n<start_of_turn>model\n");
  check(__LINE__, kGemmaStyle, "{\"messages\": [" TOOL_RESULT "]}", "!Conversation roles must alternate user/assistant/user/assistant/...");
}

// ---- limits

static bool mentions(StringView source, StringView word) {
  String out(g_pool);
  render(source, "{}", &out);
  if (out.view().starts_with('!') && out.view().contains(word)) return true;
  show("template", source.first(source.size() < 80 ? source.size() : 80));
  show("got", out.view().first(out.size() < 200 ? out.size() : 200));
  return false;
}
static void repeated(StringView before, StringView part, uint32_t count, StringView after, String* out) {
  out->clear();
  CHECK(out->append(before));
  for (uint32_t i = 0; i < count; ++i) CHECK(out->append(part));
  CHECK(out->append(after));
}

static void test_limits() {
  String source(g_pool), out(g_pool);
  // Nesting of every kind.
  for (const char* part : {"(", "[", "-", "not ", "{1:", "a if ", "a[", "f(", "x|f("}) {
    repeated("{{ ", part, 5000, "", &source);
    CHECK(mentions(source, "nested too deeply"));
  }
  repeated("", "{% if 1 %}", 5000, "", &source);
  CHECK(mentions(source, "nested too deeply"));
  repeated("{% for ", "(", 5000, "", &source);
  CHECK(mentions(source, "nested too deeply"));
  for (const char* part : {" + 1", ".a", "|abs", "[0]", "()", " and 1", " ~ 1", " is defined"}) {
    repeated("{{ 1", part, 5000, " }}", &source);
    CHECK(mentions(source, "too long or nested too deeply"));
  }
  repeated("{{ 1", " + 1", 200, " }}", &source);      // (what a real template may have)
  check(__LINE__, source, "{}", "201");
  repeated("{{ [1", ", 1", 20000, "]|length }}", &source);
  check(__LINE__, source, "{}", "20001");
  // Going on for ever.
  CHECK(mentions("{% macro m() %}{{ m() }}{% endmacro %}{{ m() }}", "nested too deeply"));
  CHECK(mentions("{% macro m() %}{{ ['']|map('string')|map('replace', '', caller())|join }}{% endmacro %}{% macro n() %}{% call m() %}{{ n() }}{% endcall %}{% endmacro %}{{ n() }}", "nested too deeply"));
  CHECK(mentions("{% for x in [1] recursive %}{{ loop([1]) }}{% endfor %}", "nested too deeply"));
  CHECK(mentions("{% for a in range(100000) %}{% for b in range(100000) %}{% endfor %}{% endfor %}", "too many steps"));
  CHECK(mentions("{% set l = [1] %}{% for x in l %}{% do l.append(x) %}{% endfor %}", "too many steps"));
  CHECK(mentions("{% set s = 'a' * 1000000 %}{% for x in range(100000) %}{{ 'b' in s }}{% endfor %}", "too many steps"));
  CHECK(mentions("{% set s = 'a' * 100000 %}{{ s.find('a' * 50000 ~ 'b') }}{{ s.rfind('b' ~ 'a' * 50000) }}", "too many steps"));
  // Large results.
  CHECK(mentions("{{ range(10 ** 12) }}", "too long"));
  CHECK(mentions("{{ 'a' * 10 ** 12 }}", "too long"));
  CHECK(mentions("{{ [1] * 9223372036854775807 }}", "too long"));
  CHECK(mentions("{% for x in range(100) %}{{ 'a' * 1000000 }}{% endfor %}", "the text is too long"));
  CHECK(mentions("{% set ns = namespace(s='a') %}{% for x in range(64) %}{% set ns.s = ns.s ~ ns.s %}{% endfor %}", "out of memory"));
  CHECK(mentions("{{ 'a'.center(10 ** 15) }}", "too many steps"));
  CHECK(mentions("{{ '%999999999999d' % 1 }}", "not supported"));
  // Lists in themselves, and ones too deep to write or compare. Freeing them must not recurse.
  CHECK(mentions("{% set l = [] %}{% do l.append(l) %}{{ l }}", "nested too deeply"));
  CHECK(mentions("{% set l = [] %}{% do l.append(l) %}{{ l|tojson }}", "nested too deeply"));
  CHECK(mentions("{% set l = [] %}{% do l.append(l) %}{% set m = [] %}{% do m.append(m) %}{{ l == m }}", "nested too deeply"));
  CHECK(mentions("{% set ns = namespace(l=[]) %}{% for x in range(100000) %}{% set ns.l = [ns.l] %}{% endfor %}{{ ns.l }}", "nested too deeply"));
  CHECK(mentions("{% set ns = namespace(l=[1]) %}{% for x in range(60) %}{% set ns.l = [ns.l, ns.l] %}{% endfor %}{{ ns.l == 1 }}{{ ns.l|tojson }}", "too many steps"));
  // Not a template.
  ChatTemplate chat(g_pool);
  String error(g_pool);
  CHECK(!chat.render(Value::object(g_pool), kClock, &out, &error) && error == "there is no template");
  CHECK(chat.parse("", &error) && chat.render(Value::object(g_pool), kClock, &out, &error) && out.empty());
  CHECK(!chat.parse("{{", nullptr) && !chat.render(Value(), kClock, &out, nullptr));
  // One template, several renders, with variables that are not an object.
  CHECK(chat.parse("{{ x }}{% set x = 1 %}", &error) && chat.render(Value(), kClock, &out, &error) && out.empty() && chat.render(Value(), kClock, &out, &error) && out.empty());
  // Text that is not UTF-8 passes through.
  Value variables = Value::object(g_pool);
  CHECK(variables.set_text("x", "a\xFF\xC3(\xE2\x82") && chat.parse("{{ x }}{{ x|length }}{{ x[::-1] }}{{ x|tojson }}{{ x.strip('a') }}", &error) && chat.render(variables, kClock, &out, &error));
  CHECK(out == "a\xFF\xC3(\xE2\x82" "6\x82\xE2(\xC3\xFF" "a\"a\xFF\xC3(\xE2\x82\"\xFF\xC3(\xE2\x82");
  // The caller's values stay as they are.
  const Value shared = parse_json(g_pool, "{\"l\": [1]}");
  CHECK(chat.parse("{% do l.append(2) %}{{ l }}", &error) && chat.render(shared, kClock, &out, &error) && out == "[1, 2]" && shared.get("l").size() == 1);
}

// ---- damage

static void try_damaged(StringView source, const Value& variables) {
  ChatTemplate chat(g_pool);
  String out(g_pool), error(g_pool);
  if (chat.parse(source, &error)) {
    const bool ok = chat.render(variables, kClock, &out, &error);
    CHECK(ok || (!error.empty() && out.empty()));
  } else {
    CHECK(!error.empty());
  }
}
static void test_damage(StringView source, StringView json) {
  const Value variables = parse_json(g_pool, json);
  for (uint64_t i = 0; i <= source.size(); ++i) {      // (a copy of the exact size, so that the sanitizer sees a read past the end)
    String cut(g_pool);
    CHECK(cut.assign(source.first(i)));
    try_damaged(cut, variables);
  }
  String copy(g_pool);
  CHECK(copy.assign(source));
  uint32_t random = 12345;
  for (uint64_t i = 0; i < source.size(); ++i)
    for (uint32_t k = 0; k < 2; ++k) {
      random = random * 1103515245 + 12345;
      copy.set(i, static_cast<char>(source[i] ^ (1 << (random >> 16 & 7))));
      try_damaged(copy, variables);
      copy.set(i, source[i]);
    }
}
static void test_no_memory(StringView source, StringView json) {
  const Value variables = parse_json(g_pool, json);
  TestAllocator pool;
  bool done = false;
  for (int64_t n = 0; !done && n < 100000; n += 1 + n / 64) {
    pool.left = n;
    {
      ChatTemplate chat(pool);
      String out(pool);
      done = chat.parse(source, nullptr) && chat.render(variables, kClock, &out, nullptr);
      CHECK(done || out.empty());
    }
    CHECK(pool.live == 0);
  }
  CHECK(done);
}

int main() {
  test_expressions();
  test_language();
  test_qwen();
  test_granite();
  test_smollm();
  test_styles();
  test_limits();
  for (const char* name : {"qwen3.jinja", "granite-moe.jinja", "smollm2.jinja"}) {
    String source(g_pool);
    read_file(name, &source);
    test_damage(source, kConversation);
    test_no_memory(source, kConversation);
  }
  for (const char* source : {kLlamaStyle, kMistralStyle, kGemmaStyle}) {
    test_damage(source, kConversation);
  }
  for (const Case& c : kLanguage) test_damage(c.source, c.variables);
  test_no_memory("{% macro m(a, b=[1]) %}{% for x in a|sort %}{{ x ~ b }}{% endfor %}{% endmacro %}{{ m('cab') }}{{ {'a': 1}|tojson(indent=2) }}{{ 'a,b'.split(',')|map('upper')|join }}", "{}");
  CHECK(g_pool.live == 0);
  if (g_failed) {
    printf("%d FAILED\n", g_failed);
    return 1;
  }
  printf("all template tests passed\n");
  return 0;
}
