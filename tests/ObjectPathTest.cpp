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

// Host-side tests for the walk of object names (src/Process/ObjectPath.*): flat names, directories, links, the syntax errors, truncated and bit-flipped names.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <map>
#include "Process/ObjectPath.hpp"

void bounds_violation(const char*, uint64_t, uint64_t) { abort(); }

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

using namespace process::objpath;

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t align) override { return aligned_alloc(align, (size + align - 1) / align * align); }
  void deallocate(void* p) override { free(p); }
};
static TestAllocator g_alloc;

struct Fake : ILookup {
  struct Item { EntryKind kind; uint8_t object_kind; std::string text; };
  std::map<std::string, Item> entries;
  void add_dir(const std::string& flat, const std::string& path) { entries[flat] = Item{EntryKind::Directory, 0, path}; }
  void add_link(const std::string& flat, const std::string& target) { entries[flat] = Item{EntryKind::Link, 0, target}; }
  void add_object(const std::string& flat) { entries[flat] = Item{EntryKind::Object, 1, std::string()}; }
  Found find(StringView flat, bool case_insensitive, Entry* out) override {
    auto it = entries.find(std::string(flat.data(), flat.size()));
    if (it == entries.end() && case_insensitive) {
      for (it = entries.begin(); it != entries.end() && !StringView(it->first.data(), it->first.size()).equals_ignore_case(flat); ++it) {}
    }
    if (it == entries.end()) return Found::No;
    out->reset();
    out->kind = it->second.kind;
    out->object_kind = it->second.object_kind;
    if (!out->text.assign(StringView(it->second.text.data(), it->second.text.size())) || !out->flat.assign(StringView(it->first.data(), it->first.size()))) return Found::NoMemory;
    return Found::Yes;
  }
};

static Resolved walk(Fake& f, const char* name, const char* root = nullptr, bool ci = false, bool open_link = false) {
  ResolveRequest rq;
  rq.has_root = root != nullptr;
  if (root) rq.root_path = root;
  rq.name_given = name != nullptr;
  if (name) rq.name = name;
  rq.case_insensitive = ci;
  rq.open_link = open_link;
  Resolved r(g_alloc);
  resolve(f, rq, &r);
  return r;
}
static bool same(const Resolved& r, const char* flat) { return r.flat.view() == StringView(flat); }

static void test_flat_names() {
  Path p(g_alloc);
  String buf(g_alloc);
  CHECK(p.parse("\\BaseNamedObjects\\a\\b"));
  CHECK(p.to_flat(&buf) && buf.view() == "a\\b");
  CHECK(p.parse("\\basenamedobjects\\a") && p.to_flat(&buf) && buf.view() == "a");
  CHECK(p.parse("\\Sessions\\1\\BaseNamedObjects\\x") && p.to_flat(&buf) && buf.view() == "\x01x");
  CHECK(p.parse("\\??\\PIPE\\x") && p.to_flat(&buf) && buf.view() == "\\??\\PIPE\\x");
  CHECK(p.parse("\\") && p.to_flat(&buf) && buf.view() == "\\");
  CHECK(!p.parse("\\\\a") && !p.parse("\\a\\") && !p.parse("a"));
  CHECK(flat_to_path("x\\y", &p) && p.format() == "\\BaseNamedObjects\\x\\y");
  CHECK(flat_to_path("\x01z", &p) && p.format() == "\\Sessions\\1\\BaseNamedObjects\\z");
  CHECK(flat_to_path("", &p) && p.format() == "\\BaseNamedObjects");
  StringView dir, leaf;
  split_flat("a\\b\\c", &dir, &leaf);
  CHECK(dir == "a\\b" && leaf == "c");
  split_flat("c", &dir, &leaf);
  CHECK(dir.empty() && leaf == "c");
  split_flat("\x01""c", &dir, &leaf);
  CHECK(dir == StringView("\x01", 1) && leaf == "c");
  split_flat("\\??\\x", &dir, &leaf);
  CHECK(dir == "\\??" && leaf == "x");
  split_flat("\\x", &dir, &leaf);
  CHECK(dir == "\\" && leaf == "x");
}

static void test_syntax() {
  Fake f;
  f.add_dir("d", "\\BaseNamedObjects\\d");
  CHECK(walk(f, "BaseNamedObjects").status == kStatusPathSyntaxBad);
  CHECK(walk(f, "").status == kStatusPathSyntaxBad);
  CHECK(walk(f, nullptr).status == kStatusPathSyntaxBad);
  CHECK(walk(f, "\\BaseNamedObjects\\").status == kStatusNameInvalid);
  CHECK(walk(f, "\\\\BaseNamedObjects").status == kStatusNameInvalid);
  CHECK(walk(f, "\\BaseNamedObjects\\\\x").status == kStatusNameInvalid);
  CHECK(walk(f, "\\BaseNamedObjects\\nothing\\").status == kStatusPathNotFound);
  CHECK(walk(f, "\\BaseNamedObjects\\d\\").status == kStatusNameInvalid);
  CHECK(walk(f, "\\BaseNamedObjects\\nothing\\x").status == kStatusPathNotFound);
  // with a root directory
  const char* base = "\\BaseNamedObjects";
  CHECK(walk(f, "\\", base).status == kStatusPathSyntaxBad);
  CHECK(walk(f, "\\x", base).status == kStatusPathSyntaxBad);
  CHECK(walk(f, nullptr, base).status == kStatusNameInvalid);
  CHECK(walk(f, "x\\", base).status == kStatusPathNotFound);
  Resolved r = walk(f, "", base);
  CHECK(r.status == 0 && r.is_root && r.entry.kind == EntryKind::Directory && r.entry.builtin);
}

static void test_walk() {
  Fake f;
  f.add_dir("d", "\\BaseNamedObjects\\d");
  f.add_object("d\\obj");
  f.add_object("top");
  Resolved r = walk(f, "\\BaseNamedObjects\\d\\obj");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Object && same(r, "d\\obj"));
  r = walk(f, "\\BaseNamedObjects\\d\\free");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::None && same(r, "d\\free"));
  r = walk(f, "d\\obj", "\\BaseNamedObjects");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Object && same(r, "d\\obj"));
  r = walk(f, "obj", "\\BaseNamedObjects\\d");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Object && same(r, "d\\obj"));
  r = walk(f, "\\BaseNamedObjects\\top\\x");
  CHECK(r.status == kStatusTypeMismatch);
  r = walk(f, "\\BaseNamedObjects\\d");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Directory && !r.entry.builtin);
  r = walk(f, "\\");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Directory && r.entry.builtin && same(r, "\\"));
  // built-in names: case matters unless asked
  r = walk(f, "\\BASENamedObjects\\top");
  CHECK(r.status == kStatusPathNotFound);
  r = walk(f, "\\BASENamedObjects\\top", nullptr, true);
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Object && same(r, "top"));
  // a name found in another case has the spelling it was made with
  r = walk(f, "\\BaseNamedObjects\\TOP", nullptr, true);
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Object && same(r, "top"));
  r = walk(f, "\\BaseNamedObjects\\TOP");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::None && same(r, "TOP"));
  // the session directory and \BaseNamedObjects\Session\<n>
  r = walk(f, "\\Sessions\\1\\BaseNamedObjects\\q");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::None && same(r, "\x01q"));
  r = walk(f, "\\BaseNamedObjects\\Session\\1\\q");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::None && same(r, "\x01q"));
  r = walk(f, "\\BaseNamedObjects\\Session\\1");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Directory && same(r, "\x01"));
}

static void test_links() {
  Fake f;
  f.add_object("top");
  f.add_dir("sub", "\\BaseNamedObjects\\sub");
  f.add_link("\\??\\mine", "\\BaseNamedObjects\\sub");
  f.add_link("loop1", "\\BaseNamedObjects\\loop2");
  f.add_link("loop2", "\\BaseNamedObjects\\loop1");
  f.add_link("relative", "somewhere");
  // \DosDevices -> \??, then a link made there
  Resolved r = walk(f, "\\DosDevices\\mine\\thing");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::None && same(r, "sub\\thing"));
  r = walk(f, "\\DosDevices\\mine");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Directory && same(r, "sub"));
  r = walk(f, "\\DosDevices\\mine", nullptr, false, true);      // OBJ_OPENLINK: the link itself
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Link && !r.entry.builtin);
  r = walk(f, "\\DosDevices", nullptr, false, true);
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Link && r.entry.builtin && r.entry.text.view() == "\\??");
  r = walk(f, "\\DosDevices");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Directory && r.path.view() == "\\??");
  // Local and Global
  r = walk(f, "\\BaseNamedObjects\\Global\\top");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Object && same(r, "top"));
  r = walk(f, "\\BaseNamedObjects\\Local\\top");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Object && same(r, "top"));
  // loops and bad targets
  CHECK(walk(f, "\\BaseNamedObjects\\loop1\\x").status == kStatusPathNotFound);
  CHECK(walk(f, "\\BaseNamedObjects\\relative\\x").status == kStatusPathNotFound);
  // \??\GLOBALROOT is the root again
  r = walk(f, "\\??\\GLOBALROOT\\BaseNamedObjects\\top");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Object && same(r, "top"));
  r = walk(f, "\\??\\GLOBALROOT\\??\\GLOBALROOT\\DosDevices");
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Directory && r.path.view() == "\\??");
  r = walk(f, "\\??\\GLOBALROOT", nullptr, false, true);
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Link && r.entry.text.empty());
  // a trailing backslash after a link to a directory
  CHECK(walk(f, "\\DosDevices\\mine\\").status == kStatusNameInvalid);
}

static void test_damaged_names() {
  Fake f;
  f.add_dir("d", "\\BaseNamedObjects\\d");
  f.add_object("d\\o");
  const char* good = "\\BaseNamedObjects\\d\\o";
  const size_t length = strlen(good);
  for (size_t cut = 0; cut <= length; ++cut) {      // every truncation: an answer, never a crash
    std::string s(good, cut);
    Resolved r = walk(f, s.c_str());
    CHECK(r.status == 0 || r.status != 0);
  }
  for (size_t i = 0; i < length; ++i) {
    for (int bit = 0; bit < 8; ++bit) {
      std::string s(good);
      s[i] = char(s[i] ^ (1 << bit));
      if (s[i] == 0) continue;
      Resolved r = walk(f, s.c_str(), nullptr, true);
      CHECK(r.status != 0 || !r.flat.empty() || r.entry.kind != EntryKind::None);
    }
  }
  // a name as long as an UNICODE_STRING allows is walked whole; a link that makes the name longer than that is STATUS_NAME_TOO_LONG
  std::string big(32000, 'a');
  Resolved r = walk(f, ("\\BaseNamedObjects\\" + big).c_str());
  CHECK(r.status == 0 && r.entry.kind == EntryKind::None && r.flat.view() == StringView(big.data(), big.size()));
  f.add_dir(big, "\\BaseNamedObjects\\" + big);
  f.add_object(big + "\\o");
  r = walk(f, ("\\BaseNamedObjects\\" + big + "\\o").c_str());
  CHECK(r.status == 0 && r.entry.kind == EntryKind::Object && r.flat.view() == StringView((big + "\\o").data(), big.size() + 2));
  f.add_link("long", "\\BaseNamedObjects\\" + big);
  CHECK(walk(f, ("\\BaseNamedObjects\\long\\" + std::string(1000, 'b')).c_str()).status == kStatusNameTooLong);
  CHECK(walk(f, "\\BaseNamedObjects\\long\\o").status == 0);
  std::string deep;
  for (int i = 0; i < 100; ++i) deep += "\\a";
  CHECK(walk(f, deep.c_str()).status != 0);
}

int main() {
  test_flat_names();
  test_syntax();
  test_walk();
  test_links();
  test_damaged_names();
  if (g_failed) { printf("%d checks failed\n", g_failed); return 1; }
  printf("ObjectPathTest passed\n");
  return 0;
}
