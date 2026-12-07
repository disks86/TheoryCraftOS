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
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>
#include "Process/AddressSpace.hpp"
#include "Process/ModuleLoader.hpp"
#include "Process/ImageCache.hpp"
#include "Process/ImageFileCache.hpp"
#include <thread>
#include <atomic>
#include "FileSystem/Ram/RamFileSystem.hpp"

using namespace process;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t align) override { ++live; return aligned_alloc(align, (size + align - 1) / align * align); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};
static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
static TestAllocator A;
typedef std::vector<uint8_t> Bytes;

static void put(Bytes& b, uint64_t off, uint64_t v, int n) {
  if (b.size() < off + n) b.resize(off + n);
  for (int i = 0; i < n; ++i) b[off + i] = uint8_t(v >> (8 * i));
}
static void put_text(Bytes& b, uint64_t off, const std::string& s) {
  if (b.size() < off + s.size() + 1) b.resize(off + s.size() + 1);
  for (size_t i = 0; i < s.size(); ++i) b[off + i] = uint8_t(s[i]);
  b[off + s.size()] = 0;
}

struct Import { std::string dll, name; uint16_t ordinal = 0; bool by_ordinal = false; };
struct Export { std::string name; std::string forwarder; uint32_t ordinal = 0; };
struct Spec {
  bool dll = true;
  std::string manifest;      // an RT_MANIFEST resource #1 (the program's side-by-side manifest), if not empty
  uint64_t base = 0x180000000ull;
  std::vector<Export> exports;
  std::vector<Import> imports;
  bool relocations = true;
  std::string dll_name = "test.dll";
};

// A PE32+ image with one big section at RVA 0x1000 (file offset 0x400, 0x2000 bytes) and a .reloc section at 0x3000.
//   section offsets: 0x000 code (an exported function every 0x10 bytes), 0x200 export directory, 0x800 import descriptors, 0x900 import tables, 0xC00 names,
//   0x1F00 a pointer to the image's own section (what a relocation fixes)
struct Built {
  Bytes bytes;
  std::vector<uint32_t> slots;        // the import address table entry RVAs, in import order
};

static Built build(const Spec& spec) {
  Built out;
  Bytes& b = out.bytes;
  b.assign(0x2600, 0);
  put_text(b, 0, "MZ"); b[1] = 'Z'; put(b, 0x3C, 0x40, 4);
  put_text(b, 0x40, std::string("PE\0\0", 4)); b[0x44 - 1 + 1 - 1] = 0;
  b[0x40] = 'P'; b[0x41] = 'E'; b[0x42] = 0; b[0x43] = 0;
  put(b, 0x44, 0x8664, 2); put(b, 0x46, 2, 2); put(b, 0x54, 240, 2); put(b, 0x56, spec.dll ? 0x2022 : 0x0022, 2);
  const uint64_t o = 0x58;
  put(b, o, 0x20B, 2); put(b, o + 16, 0x1000, 4); put(b, o + 24, spec.base, 8); put(b, o + 32, 0x1000, 4); put(b, o + 36, 0x200, 4);
  put(b, o + 56, 0x4000, 4); put(b, o + 60, 0x400, 4); put(b, o + 68, 3, 2); put(b, o + 108, 16, 4);
  const uint64_t s0 = 0x400;      // the section in the file
  // exports
  const uint32_t n = uint32_t(spec.exports.size());
  if (n) {
    const uint64_t d = s0 + 0x200;
    put(b, d + 12, 0x1000 + 0x300, 4);                      // name
    put(b, d + 16, 1, 4);                                   // ordinal base
    put(b, d + 20, n, 4); put(b, d + 24, n, 4);
    put(b, d + 28, 0x1000 + 0x240, 4); put(b, d + 32, 0x1000 + 0x280, 4); put(b, d + 36, 0x1000 + 0x2C0, 4);
    put_text(b, s0 + 0x300, spec.dll_name);
    uint32_t name_at = 0x340, forward_at = 0x500;
    // names must be sorted; callers give them sorted
    for (uint32_t i = 0; i < n; ++i) {
      const Export& e = spec.exports[i];
      if (!e.forwarder.empty()) {
        put(b, s0 + 0x240 + 4 * i, 0x1000 + forward_at, 4);
        put_text(b, s0 + forward_at, e.forwarder);
        forward_at += uint32_t(e.forwarder.size() + 1);
      } else {
        put(b, s0 + 0x240 + 4 * i, 0x1000 + 0x10 * (i + 1), 4);
        b[s0 + 0x10 * (i + 1)] = 0xC3;
      }
      put(b, s0 + 0x280 + 4 * i, 0x1000 + name_at, 4);
      put_text(b, s0 + name_at, e.name);
      name_at += uint32_t(e.name.size() + 1);
      put(b, s0 + 0x2C0 + 2 * i, i, 2);
    }
    put(b, o + 112, 0x1200, 4); put(b, o + 116, 0x300 + 0x40, 4);      // export directory: includes the forwarder strings (0x500..0x540)
    put(b, o + 116, 0x340, 4);
  }
  // imports
  if (!spec.imports.empty()) {
    std::vector<std::string> dlls;
    for (const Import& imp : spec.imports) {
      bool seen = false;
      for (auto& d : dlls) seen |= d == imp.dll;
      if (!seen) dlls.push_back(imp.dll);
    }
    uint32_t table = 0x900, names = 0xC00;
    for (size_t di = 0; di < dlls.size(); ++di) {
      uint32_t count = 0;
      for (const Import& imp : spec.imports) count += imp.dll == dlls[di];
      const uint64_t d = s0 + 0x800 + 20 * di;
      put(b, d, 0x1000 + table, 4);                           // OriginalFirstThunk
      put(b, d + 12, 0x1000 + names, 4);                      // name
      put(b, d + 16, 0x1000 + table + 8 * (count + 1), 4);    // FirstThunk (the IAT)
      put_text(b, s0 + names, dlls[di]);
      names += uint32_t(dlls[di].size() + 1);
      uint32_t k = 0;
      for (const Import& imp : spec.imports) {
        if (imp.dll != dlls[di]) continue;
        if (imp.by_ordinal) {
          put(b, s0 + table + 8 * k, (1ull << 63) | imp.ordinal, 8);
          put(b, s0 + table + 8 * (count + 1) + 8 * k, (1ull << 63) | imp.ordinal, 8);
        } else {
          put(b, s0 + table + 8 * k, 0x1000 + names, 8);
          put(b, s0 + table + 8 * (count + 1) + 8 * k, 0x1000 + names, 8);
          put_text(b, s0 + names + 2, imp.name);
          names += uint32_t(imp.name.size() + 3);
          names = (names + 1) & ~1u;
        }
        out.slots.push_back(0x1000 + table + 8 * (count + 1) + 8 * k);
        ++k;
      }
      table += 8 * (2 * (count + 1));
    }
    put(b, o + 120, 0x1800, 4); put(b, o + 124, 20 * (dlls.size() + 1), 4);
  }
  // resources: type 24 -> id 1 -> language 1033 -> data (the tree at section offset 0x1A00, the manifest's text at 0x1400)
  if (!spec.manifest.empty()) {
    const uint64_t r = s0 + 0x1A00;
    put(b, r + 14, 1, 2); put(b, r + 16, 24, 4); put(b, r + 20, 0x80000000u | 0x18, 4);
    put(b, r + 0x18 + 14, 1, 2); put(b, r + 0x18 + 16, 1, 4); put(b, r + 0x18 + 20, 0x80000000u | 0x30, 4);
    put(b, r + 0x30 + 14, 1, 2); put(b, r + 0x30 + 16, 1033, 4); put(b, r + 0x30 + 20, 0x48, 4);
    put(b, r + 0x48, 0x1000 + 0x1400, 4); put(b, r + 0x48 + 4, spec.manifest.size(), 4);
    put_text(b, s0 + 0x1400, spec.manifest);
    put(b, o + 128, 0x1000 + 0x1A00, 4); put(b, o + 132, 0x58, 4);      // directory 2: resources
  }
  // a pointer inside the image, fixed by a relocation
  put(b, s0 + 0x1F00, spec.base + 0x1234, 8);
  if (spec.relocations) {
    const uint64_t r = 0x2400;
    put(b, r, 0x2000, 4); put(b, r + 4, 12, 4); put(b, r + 8, (10u << 12) | 0xF00, 2); put(b, r + 10, 0, 2);
    put(b, o + 152, 0x3000, 4); put(b, o + 156, 12, 4);        // directory 5: base relocations
  }
  // section table
  const uint64_t t = 0x148;
  put_text(b, t, ".text"); put(b, t + 8, 0x2000, 4); put(b, t + 12, 0x1000, 4); put(b, t + 16, 0x2000, 4); put(b, t + 20, 0x400, 4); put(b, t + 36, 0xE0000020u, 4);
  put_text(b, t + 40, ".reloc"); put(b, t + 48, 0x200, 4); put(b, t + 52, 0x3000, 4); put(b, t + 56, 0x200, 4); put(b, t + 60, 0x2400, 4); put(b, t + 76, 0x42000040, 4);
  put(b, 0x58 + 16, spec.dll ? 0x1000 : 0x1000, 4);
  return out;
}

struct Provider final : ILibraryProvider {
  std::map<std::string, Bytes> libraries;
  std::vector<std::string> own;      // the files the program brought (its own folder), by plain name
  std::vector<std::string> asked;
  bool has_own_copy(StringView name, bool) override {
    for (auto& o : own) if (o == std::string(name.data(), name.size())) return true;
    return false;
  }
  bool find(StringView name, ConstByteView* image) override {
    const std::string n(name.data(), name.size());
    asked.push_back(n);
    auto it = libraries.find(n);
    if (it == libraries.end()) return false;
    *image = ConstByteView(it->second.data(), it->second.size());
    return true;
  }
};

static uint64_t u64_at(AddressSpace& s, uint64_t at) {
  uint8_t raw[8] = {};
  CHECK(s.read_privileged(at, ByteView(raw, 8)));
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= uint64_t{raw[i]} << (8 * i);
  return v;
}
static std::string str(StringView v) { return std::string(v.data(), v.size()); }

static void test_names() {
  String out(A);
  auto name = [&](const char* n) { return canonical_library_name(n, &out) ? str(out.view()) : std::string("<error>"); };
  CHECK(name("KERNEL32.dll") == "kernel32.dll" && name("Kernel32") == "kernel32.dll" && name("ntdll.DLL") == "ntdll.dll");
  CHECK(name("api-ms-win-core-file-l1-1-0.dll") == "kernel32.dll" && name("API-MS-WIN-CORE-HEAP-L1-2-0.dll") == "kernel32.dll" && name("KERNELBASE.dll") == "kernelbase.dll");      // (kernelbase is a library of its own)
  CHECK(name("api-ms-win-core-winrt-l1-1-0.dll") == "combase.dll" && name("api-ms-win-core-winrt-string-l1-1-0.dll") == "combase.dll" &&
        name("api-ms-win-core-realtime-l1-1-1.dll") == "kernel32.dll");      // the WinRT API sets are combase's, the other core ones kernel32's
  CHECK(name("api-ms-win-power-base-l1-1-0.dll") == "powrprof.dll" && name("api-ms-win-shcore-scaling-l1-1-1.dll") == "shcore.dll");
  CHECK(api_set_host("API-MS-Win-shcore-obsolete-l1-1-0") && StringView(api_set_host("API-MS-Win-shcore-obsolete-l1-1-0")).equals("shcore.dll") && !api_set_host("shcore.dll") &&
        !api_set_host("api-ms-win-") && !api_set_host(""));      // (with ".dll" or without; a library's own name is not an API set)
  CHECK(name("WINSPOOL.DRV") == "winspool.dll" && name("bthprops.cpl") == "bthprops.dll" && name("other.cpl") == "other.cpl");
  CHECK(name("api-ms-win-crt-stdio-l1-1-0.dll") == "ucrtbase.dll" && name("UCRTBASE.DLL") == "ucrtbase.dll" && name("msvcr120.dll") == "ucrtbase.dll" && name("crtdll.dll") == "ucrtbase.dll");      // the C runtimes are the one ucrtbase.dll
  CHECK(name("msvcrt") == "msvcrt.dll" && name("MSVCRT.DLL") == "msvcrt.dll");      // but msvcrt.dll is a library of its own (Wine's msvcrt)
  CHECK(name("XInput9_1_0.dll") == "xinput1_4.dll" && name("xinput1_3.dll") == "xinput1_4.dll" && name("XINPUT1_4.DLL") == "xinput1_4.dll" && name("xinputuap") == "xinput1_4.dll");      // every XInput is one library
  CHECK(name("xinput.dll") == "xinput.dll" && name("wsock32.dll") == "ws2_32.dll");
  CHECK(name("vcruntime140.dll") == "ucrtbase.dll" && name("user32.dll") == "user32.dll");
  CHECK(name("MSVCP90.dll") == "msvcp90.dll" && name("msvcp80") == "msvcp80.dll" && name("msvcp100.dll") == "ucrtbase.dll" && name("MSVCR90.DLL") == "msvcr90.dll" &&
        name("msvcr80") == "msvcr80.dll" && name("msvcr100.dll") == "ucrtbase.dll" && name("msvcr71.dll") == "ucrtbase.dll");      // (msvcr80/90 and msvcp80/90 are real libraries)
  CHECK(name("") == "<error>" && name(std::string(200, 'a').c_str()) == "<error>");
}

static Spec ntdll_spec() {
  Spec s;
  s.dll_name = "ntdll.dll";
  s.exports = {{"RtlAlpha", ""}, {"RtlBeta", ""}, {"RtlViaKernel", "KERNEL32.KFunc"}};
  return s;
}
static Spec kernel_spec() {
  Spec s;
  s.dll_name = "kernel32.dll";
  s.exports = {{"KFunc", ""}, {"KOther", ""}};
  s.imports = {{"ntdll.dll", "RtlAlpha"}, {"ntdll.dll", "RtlBeta"}};
  return s;
}

static void test_load() {
  Provider provider;
  provider.libraries["ntdll.dll"] = build(ntdll_spec()).bytes;
  const Built kernel = build(kernel_spec());
  provider.libraries["kernel32.dll"] = kernel.bytes;

  Spec program;
  program.dll = false;
  program.base = 0x140000000ull;
  program.imports = {{"KERNEL32.dll", "KFunc"}, {"KERNEL32.dll", "KOther"}, {"ntdll.dll", "RtlViaKernel"}, {"ntdll.dll", "RtlAlpha"}, {"KERNEL32.dll", "NoSuchThing"},
                     {"api-ms-win-core-file-l1-1-0.dll", "KFunc"}, {"ntdll.dll", "", 2, true}};
  const Built exe = build(program);
  exe::PeFile pe(A);
  CHECK(pe.parse(ConstByteView(exe.bytes.data(), exe.bytes.size())) && !pe.is_dll() && pe.imports().count() == 7);
  CHECK(pe.imports()[0].slot_rva == exe.slots[0] && pe.imports()[5].slot_rva == exe.slots[5] && pe.imports()[5].by_ordinal && pe.imports()[5].ordinal == 2);
  CHECK(pe.relocations_ok() && pe.relocations().count() == 1 && pe.relocations()[0].rva == 0x2F00 && pe.relocations()[0].type == exe::kPeRelocationDir64);

  AddressSpace space(A);
  LoadedImage image;
  CHECK(load_pe(pe, ConstByteView(exe.bytes.data(), exe.bytes.size()), space, &image) == LoadStatus::Ok);
  ModuleSet set(A);
  String detail(A);
  CHECK(load_windows_modules(space, A, pe, ConstByteView(exe.bytes.data(), exe.bytes.size()), "app.exe", provider, &set, &detail) == LoadStatus::Ok);
  CHECK(set.count() == 3 && set.at(0).main && set.at(0).name.view().equals("app.exe"));
  const Module* nt = set.find("ntdll.dll");
  const Module* k32 = set.find("kernel32.dll");
  CHECK(nt && k32 && set.find("kernelbase.dll") == nullptr);
  // Both prefer 0x180000000: the first keeps it, the second moves, and its own pointer follows it.
  CHECK(k32->base != nt->base && (nt->base == 0x180000000ull || k32->base == 0x180000000ull));
  const Module* moved = nt->base == 0x180000000ull ? k32 : nt;
  const Module* kept = nt->base == 0x180000000ull ? nt : k32;
  CHECK(u64_at(space, moved->base + 0x2F00) == moved->base + 0x1234 && u64_at(space, kept->base + 0x2F00) == kept->base + 0x1234);
  CHECK(moved->base % 0x10000 == 0 && moved->base >= 0x7FF800000000ull);
  // The program's import address table (the tables are in the order of the libraries: KERNEL32 x3, ntdll x3, the API set).
  const uint64_t base = 0x140000000ull;
  const uint64_t kfunc = k32->base + 0x1010, kother = k32->base + 0x1020;
  CHECK(u64_at(space, base + exe.slots[0]) == kfunc && u64_at(space, base + exe.slots[1]) == kother);
  CHECK(u64_at(space, base + exe.slots[3]) == kfunc);                                    // a forwarder: ntdll.RtlViaKernel -> KERNEL32.KFunc
  CHECK(u64_at(space, base + exe.slots[4]) == nt->base + 0x1010);
  CHECK(u64_at(space, base + exe.slots[6]) == kfunc);                                    // an API-set name
  CHECK(u64_at(space, base + exe.slots[5]) == nt->base + 0x1020);                        // by ordinal 2 = the second export
  // The missing function lands on a stub that says what it was.
  const uint64_t stub = u64_at(space, base + exe.slots[2]);
  String what(A);
  CHECK(set.missing_count() == 1 && set.describe_missing(stub, &what) && str(what.view()) == "KERNEL32.dll!NoSuchThing" && !set.describe_missing(kfunc, &what));
  uint8_t code[2];
  CHECK(space.protection_at(stub, &code[0]) && (code[0] & kProtExecute) && !(code[0] & kProtWrite));      // code, not writable
  CHECK(space.read_privileged(stub, ByteView(code, 2)) && code[0] == 0x0F && code[1] == 0x0B);                                   // ud2
  // kernel32's own imports of ntdll.
  CHECK(u64_at(space, k32->base + kernel.slots[0]) == nt->base + 0x1010 && u64_at(space, k32->base + kernel.slots[1]) == nt->base + 0x1020);
  // ntdll first, then kernel32 (which imports it).
  CHECK(set.init_count() == 2 && set.init_at(0).name.view().equals("ntdll.dll") && set.init_at(1).name.view().equals("kernel32.dll"));
  CHECK(set.export_address("ntdll.dll", "RtlAlpha") == nt->base + 0x1010 && set.export_address("NTDLL", "RtlViaKernel") == kfunc && set.export_address("ntdll.dll", "nope") == 0 &&
        set.export_address("nodll", "x") == 0);
  CHECK(nt->entry == nt->base + 0x1000 && !set.at(0).pe);
  // Each library was asked for once.
  int asked_nt = 0;
  for (auto& n : provider.asked) asked_nt += n == "ntdll.dll";
  CHECK(asked_nt == 1);
}

static void test_failures() {
  Spec program;
  program.dll = false;
  program.base = 0x140000000ull;
  program.imports = {{"kernel32.dll", "KFunc"}};
  const Built exe = build(program);
  exe::PeFile pe(A);
  CHECK(pe.parse(ConstByteView(exe.bytes.data(), exe.bytes.size())));
  auto attempt = [&](Provider& provider, String* detail) {
    AddressSpace space(A);
    LoadedImage image;
    CHECK(load_pe(pe, ConstByteView(exe.bytes.data(), exe.bytes.size()), space, &image) == LoadStatus::Ok);
    ModuleSet set(A);
    return load_windows_modules(space, A, pe, ConstByteView(exe.bytes.data(), exe.bytes.size()), "app.exe", provider, &set, detail);
  };
  String detail(A);
  Provider none;                                      // no library at all: the load goes on, every import is a stub
  CHECK(attempt(none, &detail) == LoadStatus::Ok);
  Provider junk;
  junk.libraries["kernel32.dll"] = Bytes(100, 'x');
  CHECK(attempt(junk, &detail) == LoadStatus::Malformed && detail.view().find("kernel32.dll") != StringView::npos);
  Provider notdll;                                    // an executable where a library should be
  Spec exe_spec; exe_spec.dll = false;
  notdll.libraries["kernel32.dll"] = build(exe_spec).bytes;
  detail.clear();
  CHECK(attempt(notdll, &detail) == LoadStatus::Malformed);
  // A DLL that cannot move: it prefers 0x140000000 (the program's place) and has no relocations.
  Provider fixed;
  Spec fixed_spec = kernel_spec();
  fixed_spec.base = 0x140000000ull;
  fixed_spec.relocations = false;
  fixed.libraries["kernel32.dll"] = build(fixed_spec).bytes;
  fixed.libraries["ntdll.dll"] = build(ntdll_spec()).bytes;
  detail.clear();
  CHECK(attempt(fixed, &detail) == LoadStatus::Malformed && detail.view().find("relocations") != StringView::npos);
  // Two libraries that import each other, and one that imports itself: loaded once, no endless loop.
  Provider cycle;
  Spec a = kernel_spec(); a.imports = {{"ntdll.dll", "RtlAlpha"}, {"kernel32.dll", "KFunc"}};
  Spec b = ntdll_spec(); b.imports = {{"kernel32.dll", "KFunc"}};
  cycle.libraries["kernel32.dll"] = build(a).bytes;
  cycle.libraries["ntdll.dll"] = build(b).bytes;
  CHECK(attempt(cycle, &detail) == LoadStatus::Ok);
  // Many missing functions: stubs run out, the load is refused instead of overflowing.
  Spec greedy;
  greedy.dll = false; greedy.base = 0x140000000ull;
  for (int i = 0; i < 300; ++i) greedy.imports.push_back({"missing.dll", "F" + std::to_string(i)});
  // (one section holds at most 0x600 bytes of import tables in this builder: 300 imports of 16 bytes do not fit, so use fewer)
  greedy.imports.resize(40);
  const Built g = build(greedy);
  exe::PeFile gp(A);
  CHECK(gp.parse(ConstByteView(g.bytes.data(), g.bytes.size())));
  AddressSpace space(A);
  LoadedImage image;
  CHECK(load_pe(gp, ConstByteView(g.bytes.data(), g.bytes.size()), space, &image) == LoadStatus::Ok);
  ModuleSet set(A);
  CHECK(load_windows_modules(space, A, gp, ConstByteView(g.bytes.data(), g.bytes.size()), "g.exe", none, &set, &detail) == LoadStatus::Ok && set.missing_count() == 40);

  // Damage anywhere in the headers of a library never reads or writes out of bounds.
  Provider good;
  good.libraries["kernel32.dll"] = build(kernel_spec()).bytes;
  good.libraries["ntdll.dll"] = build(ntdll_spec()).bytes;
  for (size_t i = 0; i < 0x200; ++i) {
    for (int bit = 0; bit < 8; ++bit) {
      Provider damaged = good;
      damaged.libraries["kernel32.dll"][i] ^= uint8_t(1 << bit);
      detail.clear();
      (void)attempt(damaged, &detail);
    }
  }
  for (size_t i = 0x800; i < 0x840; ++i) {                    // and in the import and export tables
    Provider damaged = good;
    damaged.libraries["kernel32.dll"][0x400 + i] ^= 0xFF;
    damaged.libraries["ntdll.dll"][0x400 + i - 0x600] ^= 0xFF;
    (void)attempt(damaged, &detail);
  }
}

// Libraries at their preferred base share their pages between address spaces (the image cache); what one writes is its own.
static void test_shared_images() {
  ImageCache cache(A);
  set_image_cache(&cache);
  Provider provider;
  provider.libraries["ntdll.dll"] = build(ntdll_spec()).bytes;
  provider.libraries["kernel32.dll"] = build(kernel_spec()).bytes;
  Spec program;
  program.dll = false;
  program.base = 0x140000000ull;
  program.imports = {{"KERNEL32.dll", "KFunc"}, {"ntdll.dll", "RtlAlpha"}};
  const Built exe = build(program);
  exe::PeFile pe(A);
  CHECK(pe.parse(ConstByteView(exe.bytes.data(), exe.bytes.size())));
  {
    AddressSpace one(A), two(A);
    ModuleSet set_one(A), set_two(A);
    String detail(A);
    LoadedImage image;
    CHECK(load_pe(pe, ConstByteView(exe.bytes.data(), exe.bytes.size()), one, &image) == LoadStatus::Ok && load_pe(pe, ConstByteView(exe.bytes.data(), exe.bytes.size()), two, &image) == LoadStatus::Ok);
    CHECK(load_windows_modules(one, A, pe, ConstByteView(exe.bytes.data(), exe.bytes.size()), "app.exe", provider, &set_one, &detail) == LoadStatus::Ok);
    CHECK(load_windows_modules(two, A, pe, ConstByteView(exe.bytes.data(), exe.bytes.size()), "app.exe", provider, &set_two, &detail) == LoadStatus::Ok);
    const Module* kept = set_one.find("ntdll.dll")->base == 0x180000000ull ? set_one.find("ntdll.dll") : set_one.find("kernel32.dll");
    const uint64_t page = kept->base + 0x2000;      // (the second page of its section: nothing the loader writes)
    CHECK(cache.count() == 2 && one.is_shared(page) && two.is_shared(page) && one.storage_at(page) == two.storage_at(page));      // (the moved library is shared too, relocated once)
    const Module* moved = set_one.find("ntdll.dll") == kept ? set_one.find("kernel32.dll") : set_one.find("ntdll.dll");
    CHECK(one.is_shared(moved->base + 0x2000) && two.is_shared(moved->base + 0x2000) && one.storage_at(moved->base + 0x2000) == two.storage_at(moved->base + 0x2000));
    CHECK(u64_at(one, moved->base + 0x2F00) == moved->base + 0x1234 && u64_at(two, moved->base + 0x2F00) == moved->base + 0x1234);
    CHECK(u64_at(one, kept->base + 0x2F00) == kept->base + 0x1234 && u64_at(two, kept->base + 0x2F00) == kept->base + 0x1234);
    const uint8_t mark = 0x77;
    CHECK(one.write_privileged(page, ConstByteView(&mark, 1)) && !one.is_shared(page) && two.is_shared(page));
    uint8_t seen[2] = {};
    CHECK(one.read_privileged(page, ByteView(seen, 1)) && two.read_privileged(page, ByteView(seen + 1, 1)) && seen[0] == 0x77 && seen[1] != 0x77);
    // The program's imports reach the shared library's code alike in both.
    CHECK(set_one.export_address("ntdll.dll", "RtlAlpha") == set_two.export_address("ntdll.dll", "RtlAlpha"));
  }
  CHECK(cache.count() == 0);      // nobody maps it any more: it is gone
  set_image_cache(nullptr);
}

static std::vector<std::string> strings(const List<String>& list) {
  std::vector<std::string> out;
  for (const String& s : list.view()) out.push_back(str(s.view()));
  return out;
}

static void write_file(filesystem::IFileSystem& fs, const char* path, const Bytes& bytes) {
  UniquePointer<filesystem::IFile> file;
  uint64_t done = 0;
  CHECK(fs.open_file(path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok);
  if (file) CHECK(file->write(0, ConstByteView(bytes.data(), bytes.size()), &done) == filesystem::Status::Ok && done == bytes.size());
}
static void write_file(filesystem::IFileSystem& fs, const char* path, const std::string& text) { write_file(fs, path, Bytes(text.begin(), text.end())); }

// Side-by-side manifests: a program's private assemblies (Chrome: chrome.exe -> "<version>\\<version>.manifest" -> chrome_elf.dll in that folder).
// A C runtime the program brought (Unigine Heaven has msvcr100.dll and msvcp100.dll in its folder) is that file, under its own name; one it did not bring is
// ucrtbase.dll, as before. The program's imports, a library's imports (msvcp100 -> MSVCR100) and names looked up later all agree.
static void test_own_runtimes() {
  auto run = [](bool brought) {
    Provider provider;
    Spec ucrt; ucrt.dll_name = "ucrtbase.dll"; ucrt.exports = {{"malloc", ""}, {"free", ""}};
    Spec r100; r100.dll_name = "msvcr100.dll"; r100.base = 0x10000000ull; r100.exports = {{"malloc", ""}, {"_malloc_crt", ""}};
    Spec p100; p100.dll_name = "msvcp100.dll"; p100.base = 0x10100000ull; p100.exports = {{"?_Xlength_error@std@@YAXPBD@Z", ""}};
    p100.imports = {{"MSVCR100.dll", "_malloc_crt"}};
    provider.libraries["ucrtbase.dll"] = build(ucrt).bytes;
    provider.libraries["msvcr100.dll"] = build(r100).bytes;
    provider.libraries["msvcp100.dll"] = build(p100).bytes;
    if (brought) provider.own = {"msvcr100.dll", "msvcp100.dll"};
    Spec program;
    program.dll = false;
    program.base = 0x140000000ull;
    program.imports = {{"MSVCR100.dll", "malloc"}, {"MSVCP100.dll", "?_Xlength_error@std@@YAXPBD@Z"}, {"msvcr120.dll", "free"}};
    const Built exe = build(program);
    exe::PeFile pe(A);
    CHECK(pe.parse(ConstByteView(exe.bytes.data(), exe.bytes.size())));
    AddressSpace space(A);
    LoadedImage image;
    CHECK(load_pe(pe, ConstByteView(exe.bytes.data(), exe.bytes.size()), space, &image) == LoadStatus::Ok);
    ModuleSet set(A);
    String detail(A);
    CHECK(load_windows_modules(space, A, pe, ConstByteView(exe.bytes.data(), exe.bytes.size()), "browser_x86.exe", provider, &set, &detail) == LoadStatus::Ok);
    const Module* crt = set.find("ucrtbase.dll");
    const Module* own_r = set.find("msvcr100.dll");
    const Module* own_p = set.find("msvcp100.dll");
    CHECK(crt != nullptr);      // (msvcr120.dll was not brought: it is ucrtbase.dll either way)
    String name(A);
    if (brought) {
      CHECK(set.count() == 4 && own_r && own_p && set.owns_runtime("msvcr100.dll") && !set.owns_runtime("msvcr120.dll"));
      CHECK(own_r && u64_at(space, 0x140000000ull + exe.slots[0]) == own_r->base + 0x1010);           // malloc from the program's msvcr100.dll
      CHECK(own_p && u64_at(space, 0x140000000ull + exe.slots[1]) == own_p->base + 0x1010);
      CHECK(crt && u64_at(space, 0x140000000ull + exe.slots[2]) == crt->base + 0x1020);               // free from ucrtbase.dll (msvcr120)
      CHECK(set.export_address("MSVCR100", "_malloc_crt") == own_r->base + 0x1020);                   // a later lookup by the name
      CHECK(set.library_name("C:\\App\\MsVcR100.DLL", &name) && str(name.view()) == "msvcr100.dll");
      CHECK(set.library_name("msvcr120.dll", &name) && str(name.view()) == "ucrtbase.dll");
      // msvcp100.dll's own import of MSVCR100 is the program's msvcr100.dll too, and msvcr100 starts first
      bool ordered = false;
      for (uint64_t i = 0; i < set.init_count(); ++i) if (set.init_at(i).name.view().equals("msvcr100.dll")) { ordered = true; break; } else if (set.init_at(i).name.view().equals("msvcp100.dll")) break;
      CHECK(ordered);
    } else {
      CHECK(set.count() == 2 && !own_r && !own_p && !set.owns_runtime("msvcr100.dll"));
      CHECK(crt && u64_at(space, 0x140000000ull + exe.slots[0]) == crt->base + 0x1010);
      CHECK(set.missing_count() == 1);      // (ucrtbase.dll has no ?_Xlength_error: a stub, as before)
      CHECK(set.library_name("MSVCR100.dll", &name) && str(name.view()) == "ucrtbase.dll");
    }
  };
  run(true);
  run(false);
  String plain(A);
  CHECK(plain_library_name("C:\\x\\MSVCP100", &plain) && str(plain.view()) == "msvcp100.dll");
  CHECK(is_versioned_runtime("msvcr100.dll") && is_versioned_runtime("vcruntime140.dll") && !is_versioned_runtime("msvcrt.dll") && !is_versioned_runtime("ucrtbase.dll"));
}

static void test_private_assemblies() {
  const std::string program_manifest =
      "<?xml version='1.0' encoding='UTF-8' standalone='yes'?>\n<assembly xmlns='urn:schemas-microsoft-com:asm.v1' manifestVersion='1.0'>\n"
      "<dependency><dependentAssembly><assemblyIdentity type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' "
      "publicKeyToken='6595b64144ccf1df' language='*'/></dependentAssembly></dependency>\n"
      "<dependency>\n  <dependentAssembly>\n    <assemblyIdentity name=\"131.0.6778.86\" version=\"131.0.6778.86\" type=\"win32\"/>\n  </dependentAssembly>\n</dependency>\n"
      "<dependency><dependentAssembly><assemblyIdentity name='..' type='win32'/></dependentAssembly></dependency>\n"
      "<dependency><dependentAssembly><assemblyIdentity name='a/b' type='win32'/></dependentAssembly></dependency>\n"
      "</assembly>\n";
  {
    List<String> names(A);
    CHECK(manifest_private_assemblies(StringView(program_manifest.c_str()), A, &names));
    CHECK(strings(names) == std::vector<std::string>{"131.0.6778.86"});      // (the shared one has a token; ".." and "a/b" are no folder names)
    List<String> files(A);
    CHECK(manifest_files(StringView("<assembly><assemblyIdentity name='x'/><file name='chrome_elf.dll'/><file  name = \"Other.DLL\" hash='1'></file>"
                                    "<fileX name='no.dll'/><file name='../up.dll'/><file name='chrome_elf.dll'/></assembly>"), A, &files));
    CHECK(strings(files) == std::vector<std::string>{"chrome_elf.dll", "Other.DLL"});
    // Truncated or broken text: nothing found, nothing read past the end.
    for (size_t cut = 0; cut < program_manifest.size(); cut += 7) {
      List<String> some(A);
      CHECK(manifest_private_assemblies(StringView(program_manifest.substr(0, cut).c_str()), A, &some));
      for (const String& n : some.view()) CHECK(str(n.view()) == "131.0.6778.86");
    }
  }
  // The resource is found in the image; a damaged resource directory is no resource.
  Spec program_spec;
  program_spec.dll = false;
  program_spec.base = 0x140000000ull;
  program_spec.manifest = program_manifest;
  program_spec.imports = {{"chrome_elf.dll", "IsBrowserProcess"}};
  const Built program = build(program_spec);
  {
    exe::PeFile pe(A);
    ConstByteView found;
    CHECK(pe.parse(ConstByteView(program.bytes.data(), program.bytes.size())));
    CHECK(pe.find_resource(ConstByteView(program.bytes.data(), program.bytes.size()), 24, 1, &found) && str(StringView(found)) == program_manifest);
    CHECK(!pe.find_resource(ConstByteView(program.bytes.data(), program.bytes.size()), 16, 1, &found));      // (no version resource)
    for (uint64_t at = 0x400 + 0x1A00; at < 0x400 + 0x1A00 + 0x50; ++at) {      // a bit flipped anywhere in the tree: found or not, never out of bounds
      for (int bit = 0; bit < 8; ++bit) {
        Bytes flipped = program.bytes;
        flipped[at] ^= uint8_t(1u << bit);
        exe::PeFile damaged(A);
        ConstByteView any;
        if (damaged.parse(ConstByteView(flipped.data(), flipped.size())) && damaged.find_resource(ConstByteView(flipped.data(), flipped.size()), 24, 1, &any))
          CHECK(any.data() >= flipped.data() && any.data() + any.size() <= flipped.data() + flipped.size());
      }
    }
  }
  // The provider finds the assembly's DLL in its folder, before the program's folder and System32.
  {
    filesystem::RamFileSystem fs(A);
    for (const char* d : {"/Windows", "/Windows/Windows", "/Windows/Windows/System32", "/Windows/App", "/Windows/App/131.0.6778.86"}) CHECK(fs.create_directory(d) == filesystem::Status::Ok);
    Spec elf;
    elf.exports = {{"IsBrowserProcess", "", 0}};
    elf.dll_name = "chrome_elf.dll";
    Bytes elf_bytes = build(elf).bytes;
    write_file(fs, "/Windows/App/131.0.6778.86/chrome_elf.dll", elf_bytes);
    Bytes decoy = elf_bytes;
    decoy[0x400] = 0xCC;
    write_file(fs, "/Windows/App/chrome_elf.dll.old", decoy);
    write_file(fs, "/Windows/App/131.0.6778.86/131.0.6778.86.manifest",
               std::string("<assembly><assemblyIdentity name='131.0.6778.86' version='131.0.6778.86' type='win32'/><file name='chrome_elf.dll'/></assembly>"));
    write_file(fs, "/Windows/App/chrome.exe", program.bytes);
    FileLibraryProvider provider(A, &fs);
    CHECK(provider.add_program("/Windows/App/chrome.exe", ConstByteView(program.bytes.data(), program.bytes.size())));
    ConstByteView image;
    CHECK(provider.find("chrome_elf.dll", &image) && image.size() == elf_bytes.size() && image[0x400] == elf_bytes[0x400]);
    String directory(A), where(A);
    CHECK(provider.locate("chrome_elf.dll", false, LibrarySearch::Normal, &image, &where) && str(where.view()) == "/Windows/App/131.0.6778.86/chrome_elf.dll");
    CHECK(windows_directory_of_library(where.view(), &directory) && str(directory.view()) == "C:\\App\\131.0.6778.86\\");
    CHECK(!provider.find("other.dll", &image));
    // A program without a manifest only adds its folder.
    FileLibraryProvider plain(A, &fs);
    Spec no_manifest = program_spec;
    no_manifest.manifest.clear();
    const Built bare = build(no_manifest);
    CHECK(plain.add_program("/Windows/App/chrome.exe", ConstByteView(bare.bytes.data(), bare.bytes.size())));
    CHECK(!plain.find("chrome_elf.dll", &image));
  }
}

// Shared assemblies of the store C:\Windows\WinSxS (the Visual C++ runtimes): a program whose manifest names Microsoft.VC90.CRT gets its libraries from
// WinSxS\<arch>_microsoft.vc90.crt_<token>_<version>_<language>_<hash>\, the newest build of the same major.minor that is not older than asked for.
static void test_store_assemblies() {
  const std::string manifest =
      "<assembly xmlns='urn:schemas-microsoft-com:asm.v1' manifestVersion='1.0'>\n"
      "<dependency><dependentAssembly><assemblyIdentity type='win32' name='Microsoft.VC90.CRT' version='9.0.21022.8' processorArchitecture='amd64' "
      "publicKeyToken='1fc8b3b9a1e18e3b'/></dependentAssembly></dependency>\n"
      "<dependency><dependentAssembly><assemblyIdentity type=\"win32\" name=\"Microsoft.VC80.CRT\" publicKeyToken=\"1fc8b3b9a1e18e3b\" processorArchitecture=\"*\" "
      "language=\"*\" version=\"8.0.50727.6195\"/></dependentAssembly></dependency>\n"
      "<dependency><dependentAssembly><assemblyIdentity type='win32' name='Private.Thing' version='1.0.0.0'/></dependentAssembly></dependency>\n"
      "<dependency><dependentAssembly><assemblyIdentity type='win32' name='Bad.Version' version='1.x' publicKeyToken='00'/></dependentAssembly></dependency>\n"
      "<dependency><dependentAssembly><assemblyIdentity type='other' name='Not.Win32' publicKeyToken='00'/></dependentAssembly></dependency>\n"
      "</assembly>\n";
  {
    List<SharedAssembly> shared(A);
    CHECK(manifest_shared_assemblies(StringView(manifest.c_str()), &shared));
    CHECK(shared.count() == 2);
    if (shared.count() == 2) {
      const SharedAssembly& a = shared.view()[0];
      CHECK(str(a.name) == "Microsoft.VC90.CRT" && str(a.token) == "1fc8b3b9a1e18e3b" && str(a.architecture) == "amd64" && a.language.empty());
      CHECK(a.has_version && a.version[0] == 9 && a.version[1] == 0 && a.version[2] == 21022 && a.version[3] == 8);
      const SharedAssembly& b = shared.view()[1];
      CHECK(str(b.name) == "Microsoft.VC80.CRT" && str(b.architecture) == "*" && str(b.language) == "*" && b.version[2] == 50727 && b.version[3] == 6195);
    }
    for (size_t cut = 0; cut < manifest.size(); cut += 5) {      // truncated: only whole identities, never past the end
      List<SharedAssembly> some(A);
      CHECK(manifest_shared_assemblies(StringView(manifest.substr(0, cut).c_str()), &some));
      CHECK(some.count() <= 2);
    }
  }
  SharedAssembly want;
  want.name = "Microsoft.VC90.CRT";
  want.token = "1fc8b3b9a1e18e3b";
  want.architecture = "*";
  want.version[0] = 9; want.version[2] = 30729; want.version[3] = 4148;
  want.has_version = true;
  uint16_t v[4];
  CHECK(store_manifest_matches("amd64_microsoft.vc90.crt_1fc8b3b9a1e18e3b_9.0.30729.9999_none_310ab3688dc60b3b.manifest", want, "amd64", v) && v[2] == 30729 && v[3] == 9999);
  CHECK(store_manifest_matches("AMD64_Microsoft.VC90.CRT_1FC8B3B9A1E18E3B_9.0.30729.4148_NONE_x.MANIFEST", want, "amd64", v));      // (any case)
  CHECK(!store_manifest_matches("amd64_microsoft.vc90.crt_1fc8b3b9a1e18e3b_9.0.30729.4147_none_x.manifest", want, "amd64", v));      // older than asked for
  CHECK(!store_manifest_matches("amd64_microsoft.vc90.crt_1fc8b3b9a1e18e3b_9.1.30729.9999_none_x.manifest", want, "amd64", v));      // another minor
  CHECK(!store_manifest_matches("x86_microsoft.vc90.crt_1fc8b3b9a1e18e3b_9.0.30729.9999_none_x.manifest", want, "amd64", v));        // another architecture
  CHECK(store_manifest_matches("x86_microsoft.vc90.crt_1fc8b3b9a1e18e3b_9.0.30729.9999_none_x.manifest", want, "x86", v));
  CHECK(!store_manifest_matches("amd64_microsoft.vc90.crt_0000000000000000_9.0.30729.9999_none_x.manifest", want, "amd64", v));      // another key
  CHECK(!store_manifest_matches("amd64_microsoft.vc90.crt_1fc8b3b9a1e18e3b_9.0.30729.9999_en-us_x.manifest", want, "amd64", v));     // a language
  CHECK(!store_manifest_matches("amd64_microsoft.vc90.crt_1fc8b3b9a1e18e3b_9.0.30729.9999_none_.manifest", want, "amd64", v));       // no hash
  CHECK(!store_manifest_matches("amd64_microsoft.vc90.crt_1fc8b3b9a1e18e3b_9.0.30729.9999_none_x.cat", want, "amd64", v));
  CHECK(!store_manifest_matches("amd64_microsoft.vc90.crt_1fc8b3b9a1e18e3b_9.0.99999.1_none_x.manifest", want, "amd64", v));         // (a part over 65535)
  {
    const std::string name = "amd64_microsoft.vc90.crt_1fc8b3b9a1e18e3b_9.0.30729.9999_none_310ab3688dc60b3b.manifest";
    for (size_t cut = 0; cut < name.size(); ++cut) {      // truncated or with a byte changed: matched or not, never read past the end
      (void)store_manifest_matches(StringView(name.substr(0, cut).c_str()), want, "amd64", v);
      std::string changed = name;
      changed[cut] = '_';
      (void)store_manifest_matches(StringView(changed.c_str()), want, "amd64", v);
    }
  }
  // The provider: the newest matching build of the store, its files in its folder; the program's folder and System32 come after it.
  {
    filesystem::RamFileSystem fs(A);
    for (const char* d : {"/Windows", "/Windows/Windows", "/Windows/Windows/System32", "/Windows/Windows/WinSxS", "/Windows/Windows/WinSxS/manifests", "/Windows/App"})
      CHECK(fs.create_directory(d) == filesystem::Status::Ok);
    const char* const kNew = "amd64_microsoft.vc90.crt_1fc8b3b9a1e18e3b_9.0.30729.9999_none_310ab3688dc60b3b";
    const char* const kOld = "amd64_microsoft.vc90.crt_1fc8b3b9a1e18e3b_9.0.30729.4148_none_0000000000000000";
    const char* const kX86 = "x86_microsoft.vc90.crt_1fc8b3b9a1e18e3b_9.0.30729.9999_none_fba3b9f3f4dcfb4f";
    Spec r90;
    r90.dll_name = "msvcr90.dll";
    r90.exports = {{"malloc", "", 0}};
    const Bytes r90_bytes = build(r90).bytes;
    for (const char* assembly : {kNew, kOld, kX86}) {
      const std::string folder = std::string("/Windows/Windows/WinSxS/") + assembly;
      CHECK(fs.create_directory(folder.c_str()) == filesystem::Status::Ok);
      Bytes copy = r90_bytes;
      copy[0x400] = uint8_t(assembly == kNew ? 1 : assembly == kOld ? 2 : 3);
      write_file(fs, (folder + "/msvcr90.dll").c_str(), copy);
      write_file(fs, (std::string("/Windows/Windows/WinSxS/manifests/") + assembly + ".manifest").c_str(),
                 std::string("<assembly><assemblyIdentity type='win32' name='Microsoft.VC90.CRT'/><file name='msvcr90.dll'/><file name='msvcp90.dll'/></assembly>"));
    }
    Bytes system = r90_bytes;
    system[0x400] = 4;
    write_file(fs, "/Windows/Windows/System32/msvcr90.dll", system);
    write_file(fs, "/Windows/Windows/System32/msvcp90.dll", system);
    Spec program_spec;
    program_spec.dll = false;
    program_spec.base = 0x140000000ull;
    program_spec.manifest = manifest;
    program_spec.imports = {{"msvcr90.dll", "malloc"}};
    const Built program = build(program_spec);
    FileLibraryProvider provider(A, &fs);
    CHECK(provider.add_program("/Windows/App/app.exe", ConstByteView(program.bytes.data(), program.bytes.size())));
    ConstByteView image;
    String where(A), directory(A);
    CHECK(provider.locate("msvcr90.dll", false, LibrarySearch::Normal, &image, &where) && image.size() == r90_bytes.size() && image[0x400] == 1);
    CHECK(str(where.view()) == std::string("/Windows/Windows/WinSxS/") + kNew + "/msvcr90.dll");
    CHECK(windows_directory_of_library(where.view(), &directory) && str(directory.view()) == std::string("C:\\Windows\\WinSxS\\") + kNew + "\\");
    CHECK(!is_system_library_path(where.view()));
    // a file the manifest lists that the folder does not have: found where it would be without the manifest
    CHECK(provider.locate("msvcp90.dll", false, LibrarySearch::Normal, &image, &where) && str(where.view()) == "/Windows/Windows/System32/msvcp90.dll");
    // a 32-bit program's libraries are not the amd64 assembly's; VC80 is not in this store: System32's
    CHECK(!provider.locate("msvcr90.dll", true, LibrarySearch::Normal, &image, &where) || str(where.view()) != std::string("/Windows/Windows/WinSxS/") + kNew + "/msvcr90.dll");
    CHECK(!provider.locate("msvcr80.dll", false, LibrarySearch::Normal, &image, &where));
    // A store without the version asked for (9.0.30729.9999 is the newest, a request for 9.0.40000.0 is newer): no redirect.
    Spec newer = program_spec;
    newer.manifest = "<assembly><dependency><dependentAssembly><assemblyIdentity type='win32' name='Microsoft.VC90.CRT' version='9.0.40000.0' "
                     "processorArchitecture='amd64' publicKeyToken='1fc8b3b9a1e18e3b'/></dependentAssembly></dependency></assembly>";
    const Built newer_program = build(newer);
    FileLibraryProvider other(A, &fs);
    CHECK(other.add_program("/Windows/App/app.exe", ConstByteView(newer_program.bytes.data(), newer_program.bytes.size())));
    CHECK(other.locate("msvcr90.dll", false, LibrarySearch::Normal, &image, &where) && str(where.view()) == "/Windows/Windows/System32/msvcr90.dll");
  }
}

// The DLL files NtLoadModule keeps (ImageFileCache): one copy of a file for every load of it, a file that changed is read again, unused files go when they do not
// fit in the budget (oldest first) and ones in use stay; several cores at once.
static SharedPointer<ByteBuffer> file_bytes(uint64_t size, uint8_t fill) {
  SharedPointer<ByteBuffer> b = SharedPointer<ByteBuffer>::make(A, A);
  if (b && b->put_zeros(size)) b->writable_view().fill(fill);
  return b;
}
static void test_image_file_cache() {
  {
    ImageFileCache cache(A, 3000);
    const ImageFileCache::Key big{1000, 5, 50, 7}, changed{1000, 6, 60, 7};
    CHECK(!cache.find("/Windows/a.dll", big));
    SharedPointer<ByteBuffer> a = file_bytes(1000, 0xAA);
    SharedPointer<ByteBuffer> kept = cache.put("/Windows/a.dll", big, a);
    CHECK(kept.get() == a.get() && cache.count() == 1 && cache.bytes() == 1000);
    SharedPointer<ByteBuffer> again = cache.find("/Windows/a.dll", big);
    CHECK(again.get() == a.get());      // (the same block: nothing read or taken again)
    SharedPointer<ByteBuffer> second = file_bytes(1000, 0xAA);      // another process read it at the same time: the first copy wins
    CHECK(cache.put("/Windows/a.dll", big, second).get() == a.get() && cache.count() == 1);
    CHECK(!cache.find("/Windows/a.dll", changed) && cache.count() == 0);      // written again since: forgotten (the holders keep their copy)
    CHECK(a && a->size() == 1000 && a->view()[999] == 0xAA);
  }
  {
    ImageFileCache cache(A, 2500);      // room for two unused files of 1000 bytes
    const ImageFileCache::Key k{1000, 1, 1, 1};
    SharedPointer<ByteBuffer> held = cache.put("/held.dll", k, file_bytes(1000, 1));      // in use by a load the whole time
    cache.put("/old.dll", k, file_bytes(1000, 2));
    cache.put("/mid.dll", k, file_bytes(1000, 3));
    CHECK(cache.count() == 3);
    cache.put("/new.dll", k, file_bytes(1000, 4));      // three unused now: the least recently used one goes
    CHECK(cache.count() == 3 && !cache.find("/old.dll", k) && cache.find("/held.dll", k) && cache.find("/mid.dll", k) && cache.find("/new.dll", k));
    held = SharedPointer<ByteBuffer>();
  }
  {
    ImageFileCache cache(A, 1u << 20);
    const ImageFileCache::Key k{4096, 9, 9, 9};
    std::vector<std::thread> threads;
    std::atomic<int> different{0};
    for (int t = 0; t < 8; ++t) {
      threads.emplace_back([&cache, &k, &different, t]() {
        for (int i = 0; i < 200; ++i) {
          char path[32];
          snprintf(path, sizeof path, "/lib%d.dll", (i + t) % 5);
          SharedPointer<ByteBuffer> b = cache.find(path, k);
          if (!b) b = cache.put(path, k, file_bytes(4096, uint8_t((i + t) % 5)));
          if (!b || b->size() != 4096 || b->view()[0] != uint8_t((i + t) % 5)) different.fetch_add(1);
        }
      });
    }
    for (std::thread& t : threads) t.join();
    CHECK(different.load() == 0 && cache.count() == 5);
  }
}

// Libraries of one name from different files (docs/WindowsUserMode.md, "Libraries of the same name"): a program that brings its own d3d9.dll, d3d11.dll,
// d3d12.dll and dxgi.dll (DXVK, vkd3d-proton, a ReShade proxy) beside the system's. The program's imports and the libraries' own follow Windows' search; the
// internal layers of the System32 libraries (Windows/tcos_dll_layering.h) are the System32 files, whatever the program brought.
namespace layering {
constexpr const char* kSys = "/Windows/Windows/System32/";
constexpr const char* kGame = "/Windows/Game/";
std::string at(const char* folder, const char* name) { return std::string(folder) + name; }
// The address the export `index` (0-based, in the order of the spec) of the module has: the builder puts the functions every 0x10 bytes.
uint64_t function(const Module* m, int index) { return m ? m->base + 0x1000 + 0x10 * (index + 1) : 0; }
const Module* in(const ModuleSet& set, const std::string& file) { return set.find_file(StringView(file.data(), file.size())); }

// LoadLibrary of one file (UserProgram's SingleFileProvider does the same): the library asked for is that file, the rest comes from the files.
struct OneFile final : ILibraryProvider {
  OneFile(FileLibraryProvider& files, std::string name, std::string path) : files(files), name(std::move(name)), path(std::move(path)) {}
  FileLibraryProvider& files;
  std::string name, path;
  bool used = false;
  bool find(StringView n, ConstByteView* image) override { return files.find(n, image); }
  bool locate(StringView n, bool wow, LibrarySearch where, ConstByteView* image, String* os_path) override {
    if (!used && str(n) == name) {
      used = true;
      String ignored(A);
      // (the file at `path`: the provider reads the system folder's copy when asked for that only)
      const bool system = path.rfind(kSys, 0) == 0;
      if (!files.locate(n, wow, system ? LibrarySearch::SystemOnly : LibrarySearch::Normal, image, &ignored)) return false;
      return str(ignored.view()) == path && os_path->assign(StringView(path.data(), path.size()));
    }
    return files.locate(n, wow, where, image, os_path);
  }
};
}  // namespace layering

static void test_same_name_libraries() {
  using namespace layering;
  // The helpers.
  CHECK(is_system_library_path("/Windows/Windows/System32/d3d9.dll") && is_system_library_path("/windows/WINDOWS/syswow64/D3D9.DLL"));
  CHECK(!is_system_library_path("/Windows/Windows/System32/sub/x.dll") && !is_system_library_path("/Windows/Game/d3d9.dll") && !is_system_library_path("/Windows/Windows/System32/"));
  String folder(A);
  CHECK(windows_directory_of_library("/Windows/Game/d3d9.dll", &folder) && str(folder.view()) == "C:\\Game\\");
  CHECK(windows_directory_of_library("/Windows/Windows/SysWOW64/d3d9.dll", &folder) && str(folder.view()) == "C:\\Windows\\SysWOW64\\");
  CHECK(windows_directory_of_library("/Windows/Windows/System32/d3d9.dll", &folder) && folder.empty());
  CHECK(windows_directory_of_library("/Other/d3d9.dll", &folder) && folder.empty());
  CHECK(is_internal_layer("d3d8.dll", "d3d9.dll") && is_internal_layer("ddraw.dll", "d3d9.dll") && is_internal_layer("d3d9.dll", "d3d12.dll") && is_internal_layer("d3d11.dll", "d3d12.dll"));
  CHECK(is_internal_layer("d3d10core.dll", "d3d11.dll") && is_internal_layer("d3d10_1.dll", "d3d10.dll") && is_internal_layer("d3d10_1.dll", "d3d10core.dll"));
  CHECK(!is_internal_layer("d3d11.dll", "dxgi.dll") && !is_internal_layer("d3d10.dll", "d3d10core.dll") && !is_internal_layer("d3d9.dll", "d3d8.dll") && !is_internal_layer("app.exe", "d3d9.dll"));

  filesystem::RamFileSystem fs(A);
  CHECK(fs.create_directory("/Windows") == filesystem::Status::Ok && fs.create_directory("/Windows/Windows") == filesystem::Status::Ok &&
        fs.create_directory("/Windows/Windows/System32") == filesystem::Status::Ok && fs.create_directory("/Windows/Windows/SysWOW64") == filesystem::Status::Ok &&
        fs.create_directory("/Windows/Game") == filesystem::Status::Ok);
  auto lib = [](const char* name, std::vector<Export> exports, std::vector<Import> imports) {
    Spec s;
    s.dll_name = name;
    s.exports = std::move(exports);
    s.imports = std::move(imports);
    return build(s);
  };
  // This OS's libraries: d3d8 on d3d9 on d3d12; d3d10core on d3d11 (a forwarder and a private export) on d3d12, and d3d11 on dxgi as on Windows.
  const Built sys_d3d12 = lib("d3d12.dll", {{"D3D12CreateDevice", ""}, {"TcosPrivate12", ""}}, {});
  const Built sys_d3d9 = lib("d3d9.dll", {{"Direct3DCreate9", ""}, {"TcosPrivate9", ""}}, {{"d3d12.dll", "D3D12CreateDevice"}, {"d3d12.dll", "TcosPrivate12"}});
  const Built sys_d3d8 = lib("d3d8.dll", {{"Direct3DCreate8", ""}}, {{"d3d9.dll", "Direct3DCreate9"}, {"d3d9.dll", "TcosPrivate9"}});
  const Built sys_dxgi = lib("dxgi.dll", {{"CreateDXGIFactory", ""}}, {});
  const Built sys_d3d11 = lib("d3d11.dll", {{"D3D11CreateDevice", ""}, {"OpenAdapter10", ""}, {"TcosD3D10CoreCreateDevice", ""}},
                              {{"d3d12.dll", "TcosPrivate12"}, {"dxgi.dll", "CreateDXGIFactory"}});
  const Built sys_d3d10core = lib("d3d10core.dll", {{"D3D10CoreCreateDevice", ""}, {"OpenAdapter10", "d3d11.OpenAdapter10"}}, {{"d3d11.dll", "TcosD3D10CoreCreateDevice"}});
  // What the program brought: the public entry points only.
  const Built own_d3d9 = lib("d3d9.dll", {{"Direct3DCreate9", ""}}, {});
  const Built own_d3d12 = lib("d3d12.dll", {{"D3D12CreateDevice", ""}}, {});
  const Built own_d3d11 = lib("d3d11.dll", {{"D3D11CreateDevice", ""}, {"OpenAdapter10", ""}}, {});
  const Built own_dxgi = lib("dxgi.dll", {{"CreateDXGIFactory", ""}}, {});
  write_file(fs, at(kSys, "d3d12.dll").c_str(), sys_d3d12.bytes);
  write_file(fs, at(kSys, "d3d9.dll").c_str(), sys_d3d9.bytes);
  write_file(fs, at(kSys, "d3d8.dll").c_str(), sys_d3d8.bytes);
  write_file(fs, at(kSys, "dxgi.dll").c_str(), sys_dxgi.bytes);
  write_file(fs, at(kSys, "d3d11.dll").c_str(), sys_d3d11.bytes);
  write_file(fs, at(kSys, "d3d10core.dll").c_str(), sys_d3d10core.bytes);
  write_file(fs, at(kGame, "d3d9.dll").c_str(), own_d3d9.bytes);
  write_file(fs, at(kGame, "d3d12.dll").c_str(), own_d3d12.bytes);
  write_file(fs, at(kGame, "d3d11.dll").c_str(), own_d3d11.bytes);
  write_file(fs, at(kGame, "dxgi.dll").c_str(), own_dxgi.bytes);
  write_file(fs, "/Windows/Windows/SysWOW64/d3d9.dll", own_dxgi.bytes);      // (only its place matters below)

  Spec program;
  program.dll = false;
  program.base = 0x140000000ull;
  program.imports = {{"d3d9.dll", "Direct3DCreate9"}, {"d3d8.dll", "Direct3DCreate8"}, {"d3d10core.dll", "OpenAdapter10"}, {"d3d11.dll", "D3D11CreateDevice"}};
  const Built exe = build(program);
  write_file(fs, "/Windows/Game/app.exe", exe.bytes);
  FileLibraryProvider files(A, &fs);
  CHECK(files.add_program("/Windows/Game/app.exe", ConstByteView(exe.bytes.data(), exe.bytes.size())));
  // The provider: the program's folder first; the system folder only, when asked; a 32-bit program's system folder is SysWOW64.
  {
    ConstByteView image;
    String where(A);
    CHECK(files.locate("d3d9.dll", false, LibrarySearch::Normal, &image, &where) && str(where.view()) == at(kGame, "d3d9.dll") && image.size() == own_d3d9.bytes.size());
    CHECK(files.locate("d3d9.dll", false, LibrarySearch::SystemOnly, &image, &where) && str(where.view()) == at(kSys, "d3d9.dll") && image.size() == sys_d3d9.bytes.size() &&
          image[0x400 + 0x300] == sys_d3d9.bytes[0x400 + 0x300]);
    CHECK(files.locate("d3d9.dll", true, LibrarySearch::Normal, &image, &where) && str(where.view()) == at(kGame, "d3d9.dll"));
    CHECK(files.locate("d3d9.dll", true, LibrarySearch::SystemOnly, &image, &where) && str(where.view()) == "/Windows/Windows/SysWOW64/d3d9.dll");
    CHECK(files.locate("d3d8.dll", false, LibrarySearch::Normal, &image, &where) && str(where.view()) == at(kSys, "d3d8.dll"));
    CHECK(!files.locate("none.dll", false, LibrarySearch::Normal, &image, &where) && !files.locate("d3d8.dll", true, LibrarySearch::Normal, &image, &where));
  }

  exe::PeFile pe(A);
  CHECK(pe.parse(ConstByteView(exe.bytes.data(), exe.bytes.size())));
  AddressSpace space(A);
  LoadedImage image;
  CHECK(load_pe(pe, ConstByteView(exe.bytes.data(), exe.bytes.size()), space, &image) == LoadStatus::Ok);
  ModuleSet set(A);
  String detail(A);
  CHECK(load_windows_modules(space, A, pe, ConstByteView(exe.bytes.data(), exe.bytes.size()), "app.exe", files, &set, &detail) == LoadStatus::Ok);
  const Module* game_d3d9 = in(set, at(kGame, "d3d9.dll"));
  const Module* system_d3d9 = in(set, at(kSys, "d3d9.dll"));
  const Module* system_d3d12 = in(set, at(kSys, "d3d12.dll"));
  const Module* system_d3d8 = in(set, at(kSys, "d3d8.dll"));
  const Module* game_d3d11 = in(set, at(kGame, "d3d11.dll"));
  const Module* system_d3d11 = in(set, at(kSys, "d3d11.dll"));
  const Module* game_dxgi = in(set, at(kGame, "dxgi.dll"));
  CHECK(game_d3d9 && system_d3d9 && system_d3d12 && system_d3d8 && game_d3d11 && system_d3d11 && game_dxgi && game_d3d9 != system_d3d9);
  CHECK(!in(set, at(kGame, "d3d12.dll")) && !in(set, at(kSys, "dxgi.dll")));      // (nothing imports the program's d3d12 by Windows' rules; d3d11's dxgi is the program's)
  CHECK(set.count() == 9 && set.missing_count() == 0);      // (the program, the two d3d9, d3d12, d3d8, d3d10core, the two d3d11, dxgi; every private export found)
  if (game_d3d9 && system_d3d9 && system_d3d12 && system_d3d8 && game_d3d11 && system_d3d11 && game_dxgi) {
    // Which library a name is: the program's (the first of that name, and the internal layers are not found by name at all).
    CHECK(set.find("d3d9.dll") == game_d3d9 && set.find("d3d11.dll") == game_d3d11 && set.find("dxgi.dll") == game_dxgi && set.find("d3d12.dll") == nullptr);
    CHECK(set.find_system("d3d9.dll") == system_d3d9 && set.find_system("d3d12.dll") == system_d3d12 && set.find_system("d3d11.dll") == system_d3d11);
    CHECK(!game_d3d9->private_layer && system_d3d9->private_layer && system_d3d12->private_layer && system_d3d11->private_layer && !system_d3d8->private_layer);
    CHECK(system_d3d9->system && !game_d3d9->system && str(game_d3d9->directory.view()) == "C:\\Game\\" && system_d3d9->directory.empty());
    // The program's imports: the program's d3d9 and d3d11; d3d10core's forwarder to d3d11 is the System32 d3d11's export.
    CHECK(u64_at(space, 0x140000000ull + exe.slots[0]) == function(game_d3d9, 0));
    CHECK(u64_at(space, 0x140000000ull + exe.slots[2]) == function(system_d3d11, 1) && u64_at(space, 0x140000000ull + exe.slots[3]) == function(game_d3d11, 0));
    CHECK(set.export_address("d3d10core.dll", "OpenAdapter10") == function(system_d3d11, 1));
    // d3d8 -> the System32 d3d9 (its private export too), d3d9 -> the System32 d3d12, d3d11 -> the System32 d3d12 but the program's dxgi (Windows' own relation).
    CHECK(u64_at(space, system_d3d8->base + sys_d3d8.slots[0]) == function(system_d3d9, 0) && u64_at(space, system_d3d8->base + sys_d3d8.slots[1]) == function(system_d3d9, 1));
    CHECK(u64_at(space, system_d3d9->base + sys_d3d9.slots[0]) == function(system_d3d12, 0) && u64_at(space, system_d3d9->base + sys_d3d9.slots[1]) == function(system_d3d12, 1));
    CHECK(u64_at(space, system_d3d11->base + sys_d3d11.slots[0]) == function(system_d3d12, 1) && u64_at(space, system_d3d11->base + sys_d3d11.slots[1]) == function(game_dxgi, 0));
    // The order the entry points run in: each after what it is bound to.
    auto position = [&](const Module* m) { for (uint64_t i = 0; i < set.init_count(); ++i) if (&set.init_at(i) == m) return int(i); return -1; };
    CHECK(position(system_d3d12) >= 0 && position(system_d3d12) < position(system_d3d9) && position(system_d3d9) < position(system_d3d8) && position(system_d3d11) < position(in(set, at(kSys, "d3d10core.dll"))));
    // LoadLibrary by base name finds the program's; by the System32 path, the System32 file, which is an ordinary library from then on.
    uint64_t base = 0;
    CHECK(reference_library(&set, "d3d9.dll", &base) && base == game_d3d9->base);
    CHECK(!reference_library(&set, "d3d12.dll", &base));
    CHECK(reference_library_file(&set, "/WINDOWS/Windows/system32/D3D9.dll", &base) && base == system_d3d9->base && !system_d3d9->private_layer);
    CHECK(set.find("d3d9.dll") == game_d3d9);      // (still the first of that name)
    CHECK(!reference_library_file(&set, at(kGame, "d3d12.dll").c_str(), &base) && reference_library_base(&set, system_d3d12->base) && !reference_library_base(&set, 0x1234));
  }

  // After start-up: LoadLibrary of the System32 dxgi.dll by its path while the program's dxgi.dll is loaded makes a second library of that name.
  {
    OneFile one(files, "dxgi.dll", at(kSys, "dxgi.dll"));
    const uint64_t before = set.count();
    CHECK(load_additional_library(space, A, one, &set, "dxgi.dll", &detail) == LoadStatus::Ok && set.count() == before + 1);
    const Module* second = in(set, at(kSys, "dxgi.dll"));
    CHECK(second && second != game_dxgi && !second->private_layer && second->system && set.find("dxgi.dll") == game_dxgi && second->refs == 1);
  }
  // A ReShade-style proxy: the program's d3d9.dll loads the System32 one by its path; that one brings the System32 d3d12 as its private layer, and both go
  // when it is freed.
  {
    AddressSpace space2(A);
    Spec proxy_program = program;
    proxy_program.imports = {{"d3d9.dll", "Direct3DCreate9"}};
    const Built proxy_exe = build(proxy_program);
    exe::PeFile pe2(A);
    CHECK(pe2.parse(ConstByteView(proxy_exe.bytes.data(), proxy_exe.bytes.size())));
    CHECK(load_pe(pe2, ConstByteView(proxy_exe.bytes.data(), proxy_exe.bytes.size()), space2, &image) == LoadStatus::Ok);
    ModuleSet set2(A);
    CHECK(load_windows_modules(space2, A, pe2, ConstByteView(proxy_exe.bytes.data(), proxy_exe.bytes.size()), "app.exe", files, &set2, &detail) == LoadStatus::Ok && set2.count() == 2);
    OneFile one(files, "d3d9.dll", at(kSys, "d3d9.dll"));
    CHECK(load_additional_library(space2, A, one, &set2, "d3d9.dll", &detail) == LoadStatus::Ok && set2.count() == 4);
    const Module* proxy = in(set2, at(kGame, "d3d9.dll"));
    const Module* real = in(set2, at(kSys, "d3d9.dll"));
    const Module* layer = in(set2, at(kSys, "d3d12.dll"));
    CHECK(proxy && real && layer && proxy != real && !real->private_layer && layer->private_layer && set2.find("d3d9.dll") == proxy && set2.missing_count() == 0);
    CHECK(!in(set2, at(kGame, "d3d12.dll")));
    if (real && layer) {
      CHECK(u64_at(space2, real->base + sys_d3d9.slots[1]) == function(layer, 1) && real->refs == 1 && layer->refs == 1);
      List<Module*> doomed(A);
      CHECK(release_library(&set2, A, real->base, &doomed) && doomed.count() == 2 && doomed[0] == real && doomed[1] == layer);
      const uint64_t real_base = real->base, layer_base = layer->base;
      CHECK(unload_library(space2, &set2, real_base) && unload_library(space2, &set2, layer_base) && set2.count() == 2 && set2.find("d3d9.dll") == proxy);
    }
    // A d3d8.dll the program brought (d3d8to9) is not this OS's: its d3d9 import follows Windows' rules and is the program's d3d9.
    write_file(fs, at(kGame, "d3d8.dll").c_str(), sys_d3d8.bytes);
    OneFile own8(files, "d3d8.dll", at(kGame, "d3d8.dll"));
    CHECK(load_additional_library(space2, A, own8, &set2, "d3d8.dll", &detail) == LoadStatus::Ok && set2.count() == 3);
    const Module* d3d8to9 = in(set2, at(kGame, "d3d8.dll"));
    CHECK(d3d8to9 && !d3d8to9->system && u64_at(space2, d3d8to9->base + sys_d3d8.slots[0]) == function(proxy, 0) && set2.missing_count() == 1);      // (the proxy has no TcosPrivate9)
    // Libraries that forward exports to each other (shell32 and shcore) go together when nobody else uses them, with what they import; a use from outside keeps all of them.
    write_file(fs, at(kSys, "ring1.dll").c_str(), lib("ring1.dll", {{"F1", ""}, {"G1", "ring2.F2"}}, {}).bytes);
    write_file(fs, at(kSys, "ring2.dll").c_str(), lib("ring2.dll", {{"F2", ""}, {"G2", "ring1.F1"}}, {{"ring3.dll", "F3"}}).bytes);
    write_file(fs, at(kSys, "ring3.dll").c_str(), lib("ring3.dll", {{"F3", ""}}, {}).bytes);
    for (const bool used_elsewhere : {false, true}) {
      const uint64_t before = set2.count();
      OneFile ring(files, "ring1.dll", at(kSys, "ring1.dll"));
      CHECK(load_additional_library(space2, A, ring, &set2, "ring1.dll", &detail) == LoadStatus::Ok && set2.count() == before + 3);
      const Module* first = set2.find("ring1.dll");
      const Module* second = set2.find("ring2.dll");
      const Module* third = set2.find("ring3.dll");
      CHECK(first && second && third);
      if (!first || !second || !third) break;
      uint64_t base = 0;
      if (used_elsewhere) {
        List<Module*> none(A);
        CHECK(reference_library(&set2, "ring2.dll", &base) && release_library(&set2, A, first->base, &none) && none.count() == 0 && set2.find("ring1.dll") == first);
      }
      List<Module*> doomed(A);
      CHECK(release_library(&set2, A, used_elsewhere ? base : first->base, &doomed) && doomed.count() == 3 && doomed[2] == third);      // (the one the others import last)
      List<uint64_t> bases(A);
      for (Module* m : doomed.view()) bases.push_back(m->base);
      for (uint64_t b : bases.view()) CHECK(unload_library(space2, &set2, b));
      CHECK(set2.count() == before);
    }
  }
}

int main() {
  test_names();
  test_same_name_libraries();
  test_private_assemblies();
  test_store_assemblies();
  test_load();
  test_own_runtimes();
  test_failures();
  test_shared_images();
  test_image_file_cache();
  CHECK(A.live == 0);
  if (g_failed) { printf("%d check(s) failed\n", g_failed); return 1; }
  printf("ModuleLoaderTest: all passed\n");
  return 0;
}
