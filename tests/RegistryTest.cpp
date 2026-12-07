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

// Host-side tests for the registry tree of Windows programs.
#include <stdio.h>
#include <stdlib.h>
#include "Process/RegistryTree.hpp"

void bounds_violation(const char*, uint64_t, uint64_t) { abort(); }

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { free(p); }
};

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

using namespace process::windowsabi;

int main() {
  TestAllocator allocator;
  RegistryTree tree(allocator, 100);
  uint32_t id = 0, other = 0;
  bool created = false;

  // the hives are there
  CHECK(tree.resolve(RegistryTree::kRoot, "\\Registry\\Machine\\Software", false, 1, &id, &created) == kRegSuccess && !created);
  CHECK(tree.resolve(RegistryTree::kRoot, "machine\\SOFTWARE\\microsoft\\WINDOWS NT\\currentversion", false, 1, &id, &created) == kRegSuccess);
  const RegValue* name = tree.find_value(id, "productname");
  CHECK(name && name->type == 1 && name->data.size() > 2);
  String full(allocator);
  CHECK(tree.full_name(id, &full) && full.view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion"));

  // missing keys, creating, casing
  CHECK(tree.resolve(RegistryTree::kRoot, "MACHINE\\Software\\Wine", false, 1, &id, &created) == kRegNameNotFound);
  CHECK(tree.resolve(RegistryTree::kRoot, "MACHINE\\Software\\Wine\\Deep\\Er", true, 5, &id, &created) == kRegNameNotFound);
  CHECK(tree.resolve(RegistryTree::kRoot, "MACHINE\\Software\\Wine", true, 5, &id, &created) == kRegSuccess && created);
  CHECK(tree.resolve(id, "Deep", true, 5, &id, &created) == kRegSuccess && created);
  CHECK(tree.resolve(id, "Er", true, 5, &id, &created) == kRegSuccess && created);
  CHECK(tree.resolve(RegistryTree::kRoot, "machine\\software\\WINE\\deep\\er", true, 6, &other, &created) == kRegSuccess && !created && other == id);
  CHECK(tree.resolve(RegistryTree::kRoot, "\\Other\\Machine", false, 1, &other, &created) == kRegNameNotFound);
  CHECK(tree.resolve(RegistryTree::kRoot, "MACHINE\\\\X", true, 1, &other, &created) == kRegNameNotFound);

  // values
  CHECK(tree.set_value(id, "Alpha", 4, ConstByteView(reinterpret_cast<const uint8_t*>("\x01\x00\x00\x00"), 4), 7) == kRegSuccess);
  CHECK(tree.set_value(id, "Beta", 3, ConstByteView(reinterpret_cast<const uint8_t*>("xyz"), 3), 8) == kRegSuccess);
  CHECK(tree.set_value(id, "ALPHA", 4, ConstByteView(reinterpret_cast<const uint8_t*>("\x02\x00\x00\x00"), 4), 9) == kRegSuccess);
  CHECK(tree.statistics(id).values == 2 && tree.statistics(id).max_value_data_bytes == 4 && tree.statistics(id).max_value_name_bytes == 10);
  const RegValue* alpha = tree.find_value(id, "alpha");
  CHECK(alpha && alpha->data.view()[0] == 2 && alpha->name.view().equals("Alpha"));
  CHECK(tree.delete_value(id, "beta", 10) == kRegSuccess && tree.delete_value(id, "beta", 10) == kRegNameNotFound && tree.statistics(id).values == 1);

  // subkeys are sorted, deleting needs them gone and waits for the handles
  uint32_t parent = 0;
  CHECK(tree.resolve(RegistryTree::kRoot, "MACHINE\\Software\\Wine", false, 1, &parent, &created) == kRegSuccess);
  CHECK(tree.resolve(parent, "zeta", true, 11, &other, &created) == kRegSuccess && tree.resolve(parent, "Alef", true, 11, &other, &created) == kRegSuccess);
  CHECK(tree.statistics(parent).subkeys == 3 && tree.key(tree.key(parent)->subkeys[0])->name.view().equals("Alef"));
  CHECK(tree.delete_key(parent) == kRegCannotDelete);
  tree.add_handle(other);
  CHECK(tree.delete_key(other) == kRegSuccess && !tree.alive(other) && tree.statistics(parent).subkeys == 2);
  CHECK(tree.delete_key(other) == kRegKeyDeleted && tree.set_value(other, "v", 1, ConstByteView(), 1) == kRegKeyDeleted);
  CHECK(tree.resolve(parent, "Alef", true, 12, &other, &created) == kRegSuccess && created);      // a new key of the same name
  tree.release_handle(other);
  CHECK(tree.delete_key(RegistryTree::kRoot) == kRegCannotDelete);


  // rename, hive images, trees
  {
    uint32_t src = 0, kid = 0, copy = 0, v = 0;
    CHECK(tree.resolve(RegistryTree::kRoot, "MACHINE\\Software\\Img", true, 20, &src, &created) == kRegSuccess);
    CHECK(tree.resolve(src, "Child", true, 20, &kid, &created) == kRegSuccess && tree.resolve(kid, "Leaf", true, 20, &v, &created) == kRegSuccess);
    CHECK(tree.set_value(src, "Top", 4, ConstByteView(reinterpret_cast<const uint8_t*>("\x07\x00\x00\x00"), 4), 20) == kRegSuccess);
    CHECK(tree.set_value(v, "Deep", 3, ConstByteView(reinterpret_cast<const uint8_t*>("abc"), 3), 20) == kRegSuccess);
    ByteBuffer image(allocator);
    CHECK(tree.save(src, &image) && RegistryTree::valid_image(image.view()));
    CHECK(tree.resolve(RegistryTree::kRoot, "MACHINE\\Software\\Img2", true, 21, &copy, &created) == kRegSuccess);
    CHECK(tree.restore(copy, image.view(), false, 22) == kRegSuccess);
    uint32_t leaf2 = 0;
    CHECK(tree.resolve(copy, "child\\leaf", false, 22, &leaf2, &created) == kRegSuccess && tree.find_value(leaf2, "deep") && tree.find_value(copy, "top"));
    CHECK(tree.rename_key(copy, "Img3", 23) == kRegSuccess && tree.resolve(RegistryTree::kRoot, "MACHINE\\Software\\Img3\\Child", false, 23, &leaf2, &created) == kRegSuccess);
    CHECK(tree.rename_key(copy, "IMG", 23) == kRegCannotDelete && tree.rename_key(copy, "Img3", 23) == kRegCannotDelete && tree.rename_key(RegistryTree::kRoot, "x", 1) == kRegCannotDelete);
    // truncation and bit flips never crash and are refused or accepted whole
    const ConstByteView whole = image.view();
    for (uint64_t cut = 0; cut < whole.size(); ++cut) CHECK(!RegistryTree::valid_image(whole.first(cut)));
    for (uint64_t at = 0; at < whole.size(); ++at) {
      ByteBuffer flipped(allocator);
      flipped.append(whole);
      flipped.writable_view()[at] ^= 0x80;
      if (RegistryTree::valid_image(flipped.view())) { uint32_t scratch = 0; tree.resolve(RegistryTree::kRoot, "MACHINE\\Software\\Scratch", true, 24, &scratch, &created); tree.restore(scratch, flipped.view(), true, 24); tree.delete_tree(scratch); }
    }
    // a tree goes at once; replace empties the key first
    tree.add_handle(kid);
    CHECK(tree.has_open_handles(src) && tree.count_open_keys(src) == 1);
    CHECK(tree.restore(src, image.view(), true, 25) == kRegSuccess && tree.resolve(src, "Child", false, 25, &other, &created) == kRegSuccess && other != kid);
    tree.release_handle(kid);
    CHECK(tree.delete_tree(src) == kRegSuccess && !tree.alive(src) && !tree.alive(other));
    CHECK(tree.delete_tree(RegistryTree::kRoot) == kRegCannotDelete);
  }

  // the 32-bit view (WoW64 registry redirection), checked as Wine's advapi32:registry and ntdll:reg test_redirection do
  {
    RegistryTree w(allocator, 100);
    enum Caller { Native64, Wow64 };
    static constexpr Caller kCallers[] = {Native64, Wow64};
    // the view of a call: a 64-bit program honours KEY_WOW64_32KEY in advapi32 only (`via_advapi`), a 32-bit one in both, and its default view is the 32-bit one
    auto request = [](Caller caller, uint32_t flags, bool create, bool via_advapi = true) {
      RegistryTree::OpenRequest r;
      r.create = create;
      r.now = 200;
      if (caller == Wow64) { r.view32 = !(flags & 0x100); r.explicit32 = r.view32 && (flags & 0x200); }
      else { r.view32 = r.explicit32 = via_advapi && (flags & 0x200) && !(flags & 0x100); }
      return r;
    };
    auto open = [&](Caller caller, uint32_t base, const char* path, uint32_t flags, uint32_t* out, bool create = false) {
      bool made = false;
      return w.open_path(base, StringView(path), request(caller, flags, create), out, &made);
    };
    auto name_of = [&](uint32_t id) { String n(allocator); w.full_name(id, &n); return n; };
    auto value_of = [&](Caller caller, uint32_t base, const char* path, uint32_t flags) -> uint32_t {
      uint32_t k = 0;
      if (open(caller, base, path, flags, &k) != kRegSuccess) return 0;
      const RegValue* v = w.find_value(k, "value");
      return v && v->data.size() == 4 ? uint32_t(v->data.view()[0]) : 0;
    };
    auto set = [&](uint32_t k, uint8_t value) { const uint8_t data[4] = {value, 0, 0, 0}; CHECK(w.set_value(k, "value", 4, ConstByteView(data, 4), 200) == kRegSuccess); };
    const uint32_t root = RegistryTree::kRoot;
    uint32_t machine = 0;
    CHECK(open(Native64, root, "MACHINE", 0, &machine) == kRegSuccess);
    // the keys each view has for itself, and the shared ones
    uint32_t k = 0;
    CHECK(w.resolve(root, "MACHINE\\SOFTWARE", false, 1, &k, &created) == kRegSuccess && w.wow64_kind(k) == RegistryTree::Wow64Kind::Redirected);
    CHECK(w.resolve(root, "MACHINE\\SOFTWARE\\Classes", false, 1, &k, &created) == kRegSuccess && w.wow64_kind(k) == RegistryTree::Wow64Kind::Shared);
    CHECK(w.resolve(root, "MACHINE\\SOFTWARE\\Classes\\CLSID", false, 1, &k, &created) == kRegSuccess && w.wow64_kind(k) == RegistryTree::Wow64Kind::Redirected);
    CHECK(w.resolve(root, "MACHINE\\SOFTWARE\\Classes\\TypeLib", false, 1, &k, &created) == kRegSuccess && w.wow64_kind(k) == RegistryTree::Wow64Kind::Shared);
    CHECK(w.resolve(root, "MACHINE\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList", false, 1, &k, &created) == kRegSuccess && w.wow64_kind(k) == RegistryTree::Wow64Kind::Shared);
    CHECK(w.resolve(root, "MACHINE\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", false, 1, &k, &created) == kRegSuccess && w.wow64_kind(k) == RegistryTree::Wow64Kind::Redirected);
    CHECK(w.resolve(root, "MACHINE\\SYSTEM", false, 1, &k, &created) == kRegSuccess && w.wow64_kind(k) == RegistryTree::Wow64Kind::Neither);
    // each view's program files
    CHECK(open(Wow64, machine, "SOFTWARE\\Microsoft\\Windows\\CurrentVersion", 0, &k) == kRegSuccess);
    { const RegValue* v = w.find_value(k, "ProgramFilesDir"); CHECK(v && v->data.size() == 2 * 23); }      // "C:\Program Files (x86)" and its terminator
    CHECK(name_of(k).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion"));
    CHECK(open(Wow64, machine, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList", 0, &k) == kRegSuccess);
    CHECK(name_of(k).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList"));
    // HKLM\Software\Wine\Winetest in each view (advapi32 and ntdll, both bitnesses)
    for (const Caller caller : kCallers) {
      const uint32_t ptr = caller == Native64 ? 64 : 32;
      uint32_t key64 = 0, key32 = 0, s = 0;
      CHECK(open(caller, machine, "Software\\Wine", 0x100, &k, true) == kRegSuccess);
      CHECK(open(caller, machine, "Software\\Wine", 0x200, &k, true) == kRegSuccess);
      CHECK(open(caller, machine, "Software\\Wine\\Winetest", 0x100, &key64, true) == kRegSuccess);
      CHECK(open(caller, machine, "Software\\Wine\\Winetest", 0x200, &key32, true) == kRegSuccess && key32 != key64);
      CHECK(name_of(key32).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\WOW6432Node\\Wine\\Winetest"));
      set(key64, 64);
      set(key32, 32);
      CHECK(open(caller, machine, "Software", 0, &s, true) == kRegSuccess);
      CHECK(value_of(caller, s, "Wine\\Winetest", 0) == ptr && value_of(caller, s, "Wine\\Winetest", 0x100) == ptr && value_of(caller, s, "Wine\\Winetest", 0x200) == 32);
      CHECK(value_of(caller, s, "Wow6432Node\\Wine\\Winetest", 0) == (ptr == 32 ? 0u : 32u) && value_of(caller, s, "Wow6432Node\\Wine\\Winetest", 0x200) == (ptr == 32 ? 0u : 32u));
      CHECK(open(caller, machine, "Software", 0x100, &s) == kRegSuccess);
      CHECK(value_of(caller, s, "Wine\\Winetest", 0) == 64 && value_of(caller, s, "Wine\\Winetest", 0x100) == 64 && value_of(caller, s, "Wine\\Winetest", 0x200) == 32);
      CHECK(value_of(caller, s, "Wow6432Node\\Wine\\Winetest", 0) == 32 && value_of(caller, s, "Wow6432Node\\Wine\\Winetest", 0x200) == 32);
      CHECK(open(caller, machine, "Software", 0x200, &s) == kRegSuccess);
      CHECK(value_of(caller, s, "Wine\\Winetest", 0) == 32 && value_of(caller, s, "Wine\\Winetest", 0x100) == 32 && value_of(caller, s, "Wine\\Winetest", 0x200) == 32);
      CHECK(value_of(caller, s, "Wow6432Node\\Wine\\Winetest", 0) == 0 && value_of(caller, s, "Wow6432Node\\Wine\\Winetest", 0x200) == 0 && value_of(caller, s, "Wow6432Node\\Wine\\Winetest", 0x100) == 0);
      CHECK(value_of(caller, machine, "Software\\Wine\\Winetest", 0) == ptr && value_of(caller, machine, "Software\\Wine\\Winetest", 0x100) == 64);
      CHECK(value_of(caller, machine, "Software\\Wine\\Winetest", 0x200) == 32 && value_of(caller, machine, "Software\\Wow6432Node\\Wine\\Winetest", 0x200) == 32);
      CHECK(open(caller, machine, "Software\\Wine", 0x100, &s) == kRegSuccess);
      CHECK(value_of(caller, s, "Winetest", 0) == 64 && value_of(caller, s, "Winetest", 0x100) == 64 && value_of(caller, s, "Winetest", 0x200) == 32);
      CHECK(open(caller, machine, "Software\\Wine", 0x200, &s) == kRegSuccess);
      CHECK(value_of(caller, s, "Winetest", 0) == 32 && value_of(caller, s, "Winetest", 0x100) == 32 && value_of(caller, s, "Winetest", 0x200) == 32);
      // an absolute path (ntdll): a 64-bit program's NtOpenKey ignores KEY_WOW64_32KEY
      CHECK(value_of(caller == Native64 ? Native64 : Wow64, root, "MACHINE\\Software\\Wine\\Winetest", 0x200) == 32);
      { uint32_t nt = 0; bool made = false; CHECK(w.open_path(root, "MACHINE\\Software\\Wine\\Winetest", request(caller, 0x200, false, false), &nt, &made) == kRegSuccess && nt == (caller == Native64 ? key64 : key32)); }
      CHECK(w.delete_key(key32) == kRegSuccess && w.delete_key(key64) == kRegSuccess);
      // made in the 32-bit view through Software\test1, found again only below WOW6432Node
      CHECK(open(caller, machine, "Software\\test1", 0x200, &k, true) == kRegSuccess && open(caller, machine, "Software\\test1\\test2", 0x200, &k, true) == kRegSuccess);
      CHECK(open(caller, machine, "Software\\test1\\test2", 0x200, &k) == kRegSuccess && name_of(k).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\WOW6432Node\\test1\\test2"));
      CHECK(open(caller, machine, "Software\\test1", 0x100, &k) == kRegNameNotFound);
      CHECK(open(caller, machine, "Software\\WOW6432Node\\test1\\test2", 0x100, &k) == kRegSuccess && w.delete_key(k) == kRegSuccess);
      CHECK(open(caller, machine, "Software\\WOW6432Node\\test1", 0x100, &k) == kRegSuccess && w.delete_key(k) == kRegSuccess);
    }
    // Software\Classes: shared, except Interface (and CLSID, ...)
    for (const Caller caller : kCallers) {
      const uint32_t ptr = caller == Native64 ? 64 : 32;
      uint32_t key64 = 0, key32 = 0, r64 = 0, r32 = 0, r0 = 0;
      CHECK(open(caller, machine, "Software\\Classes\\Wine", 0x100, &key64, true) == kRegSuccess);
      CHECK(open(caller, machine, "Software\\Classes\\Wow6432Node\\Wine", 0x200, &k) == kRegSuccess && k == key64);
      CHECK(open(caller, machine, "Software\\Classes\\Wow6432Node\\Wine", 0, &k) == (ptr == 64 ? kRegNameNotFound : kRegSuccess));
      CHECK(open(caller, machine, "Software\\Classes\\Wow6432Node\\Wine", 0x100, &k) == kRegNameNotFound);
      CHECK(open(caller, machine, "Software\\Classes\\Wow6432Node\\Wine", 0x200, &key32, true) == kRegSuccess && key32 == key64);
      CHECK(w.delete_key(key64) == kRegSuccess);
      CHECK(open(caller, machine, "Software\\Classes", 0x100, &r64) == kRegSuccess && open(caller, machine, "Software\\Classes", 0x200, &r32) == kRegSuccess && r32 == r64);
      CHECK(open(caller, r64, "Wine", 0, &key64, true) == kRegSuccess);
      CHECK(open(caller, r32, "Wine", 0x200, &k) == kRegSuccess && k == key64 && open(caller, r32, "Wine", 0, &k) == kRegSuccess && k == key64);
      CHECK(open(caller, key64, "Wine", 0x200, &k, true) == kRegSuccess && w.delete_key(k) == kRegSuccess);
      CHECK(w.delete_key(key64) == kRegSuccess);
      // Interface in each view, from handles of each view
      CHECK(open(caller, r64, "Interface", 0x100, &r64) == kRegSuccess && open(caller, r32, "Interface", 0x200, &r32) == kRegSuccess && r32 != r64);
      CHECK(name_of(r32).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\Interface"));
      CHECK(open(caller, machine, "Software\\Classes", 0, &r0) == kRegSuccess && open(caller, r0, "Interface", 0, &r0) == kRegSuccess);
      CHECK(r0 == (ptr == 64 ? r64 : r32));
      CHECK(open(caller, r32, "Wine", 0x200, &key32, true) == kRegSuccess);
      CHECK(open(caller, r0, "Wine", 0, &k) == (ptr == 64 ? kRegNameNotFound : kRegSuccess));
      CHECK(w.delete_key(key32) == kRegSuccess);
      CHECK(open(caller, r64, "Wine", 0, &key64, true) == kRegSuccess);
      CHECK(open(caller, r32, "Wine", 0x200, &k) == kRegNameNotFound && open(caller, r32, "Wine", 0, &k) == kRegNameNotFound);
      CHECK(open(caller, r32, "Wine", 0, &key32, true) == kRegSuccess && key32 != key64);
      set(key32, 32);
      set(key64, 64);
  CHECK(value_of(caller, r64, "Wine", 0) == 64 && value_of(caller, r64, "Wine", 0x100) == 64 && value_of(caller, r64, "Wine", 0x200) == 32);
      CHECK(value_of(caller, r32, "Wine", 0) == 32 && value_of(caller, r32, "Wine", 0x100) == 32 && value_of(caller, r32, "Wine", 0x200) == 32);
      CHECK(value_of(caller, machine, "Software\\Classes\\Interface\\Wine", 0) == ptr && value_of(caller, machine, "Software\\Classes\\Interface\\Wine", 0x100) == 64);
      CHECK(value_of(caller, machine, "Software\\Classes\\Interface\\Wine", 0x200) == 32);
      CHECK(w.delete_key(key32) == kRegSuccess && w.delete_key(key64) == kRegSuccess);
    }
    // Software\Wow6432Node\Classes: a link to Classes\Wow6432Node, but the 32-bit view's Classes is the shared one
    CHECK(open(Wow64, machine, "Software\\Wow6432Node\\Classes", 0x200, &k) == kRegSuccess && name_of(k).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\Classes"));
    CHECK(open(Wow64, machine, "Software\\Wow6432Node\\Classes", 0x100, &k) == kRegSuccess && name_of(k).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\Wow6432Node"));
    CHECK(open(Native64, machine, "Software\\Wow6432Node\\Classes", 0, &k) == kRegSuccess && name_of(k).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\Wow6432Node"));
    CHECK(open(Wow64, machine, "Software\\Classes\\Wow6432Node", 0, &k) == kRegSuccess && name_of(k).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\Wow6432Node"));
    // a 32-bit program's HKCR: the shared classes, its CLSID the 32-bit one, and what it registers there goes below Wow6432Node
    uint32_t hkcr = 0;
    CHECK(open(Wow64, root, "MACHINE\\Software\\Classes", 0, &hkcr) == kRegSuccess && name_of(hkcr).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\Classes"));
    CHECK(open(Wow64, hkcr, "CLSID\\{c1}", 0, &k, true) == kRegSuccess && name_of(k).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\CLSID\\{c1}"));
    CHECK(open(Native64, hkcr, "CLSID\\{c1}", 0, &k) == kRegNameNotFound);
    CHECK(open(Wow64, hkcr, "TypeLib\\{t1}", 0, &k, true) == kRegSuccess && name_of(k).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\TypeLib\\{t1}"));
    // a user's classes: CLSID redirected to a Wow6432Node that is made when first needed
    CHECK(open(Wow64, root, "USER\\S-1-5-21-0-0-0-1000\\Software\\Classes", 0, &k, true) == kRegSuccess);
    CHECK(open(Wow64, k, "CLSID", 0, &k) == kRegNameNotFound);
    CHECK(open(Wow64, root, "USER\\S-1-5-21-0-0-0-1000\\Software\\Classes\\CLSID", 0, &k, true) == kRegSuccess);
    CHECK(name_of(k).view().equals("\\REGISTRY\\USER\\S-1-5-21-0-0-0-1000\\Software\\Classes\\Wow6432Node\\CLSID"));
    // shared keys deep below Microsoft: the 32-bit view finds them in the 64-bit place
    CHECK(open(Wow64, machine, "Software\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones\\Zone", 0, &k, true) != kRegSuccess);
    CHECK(open(Native64, machine, "Software\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones", 0, &k, true) == kRegSuccess);
    CHECK(open(Wow64, machine, "Software\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones\\Zone", 0, &k, true) == kRegSuccess);
    CHECK(name_of(k).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones\\Zone"));
    // a 32-bit program's HKLM\Software is WOW6432Node; SYSTEM is the same for both
    CHECK(open(Wow64, machine, "Software", 0, &k) == kRegSuccess && name_of(k).view().equals("\\REGISTRY\\MACHINE\\SOFTWARE\\WOW6432Node"));
    CHECK(open(Wow64, machine, "SYSTEM\\CurrentControlSet", 0, &k) == kRegSuccess && name_of(k).view().equals("\\REGISTRY\\MACHINE\\SYSTEM\\CurrentControlSet"));
    // the old per-view AppID and TypeLib below Classes\Wow6432Node go when empty
    CHECK(w.resolve(root, "MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\TypeLib", true, 1, &k, &created) == kRegSuccess);
    w.make_defaults(300);
    CHECK(w.resolve(root, "MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\TypeLib", false, 1, &k, &created) == kRegNameNotFound);
  }

  // limits
  char longname[300];
  for (int i = 0; i < 299; ++i) longname[i] = 'a';
  longname[299] = 0;
  CHECK(tree.resolve(RegistryTree::kRoot, StringView(longname), true, 1, &other, &created) == kRegInvalidParameter);

  printf("RegistryTest: %s\n", g_failed ? "FAILED" : "ok");
  return g_failed ? 1 : 0;
}
