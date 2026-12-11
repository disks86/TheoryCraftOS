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
#include "Process/RegistryTree.hpp"

namespace process::windowsabi {

uint32_t utf16_units(StringView text) {
  uint32_t units = 0;
  for (uint64_t i = 0; i < text.size(); ++i) {
    const uint8_t b = static_cast<uint8_t>(text[i]);
    if ((b & 0xC0) == 0x80) continue;      // a continuation byte
    units += b >= 0xF0 ? 2 : 1;
  }
  return units;
}

namespace {
// The simple upper-case mappings of the Basic Multilingual Plane, the table ntdll's RtlUpcaseUnicodeChar uses: the registry compares names as Windows does, in
// upper case, character by character (the characters outside the plane, surrogate pairs in UTF-16, are compared as they are).
// (the deltas are kept modulo 65536 in a short, as the C table is written: the narrowing of the larger ones is what is meant)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnarrowing"
#pragma GCC diagnostic ignored "-Woverflow"
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "Windows/ntdll/casetab.inc"
#pragma GCC diagnostic pop

uint32_t upcase(uint32_t c) {
  if (c < 0x80) return c - 'a' < 26u ? c - 32 : c;
  if (c > 0xFFFF) return c;
  uint32_t low = 0, high = sizeof(k_upcase_ranges) / sizeof(k_upcase_ranges[0]);
  while (low < high) {      // the last range that starts at or before c
    const uint32_t mid = (low + high) / 2;
    if (k_upcase_ranges[mid].first <= c) low = mid + 1;
    else high = mid;
  }
  if (low == 0) return c;
  const CaseRange& r = k_upcase_ranges[low - 1];
  const uint32_t offset = c - r.first;
  if (offset >= uint32_t{r.count} * r.step || offset % r.step != 0) return c;
  return uint16_t(c + uint32_t(int32_t(r.delta)));      // (modulo 65536, like the table)
}

// The next code point of UTF-8 text at *at (a byte that does not decode is taken as it is).
uint32_t next_code_point(StringView text, uint64_t* at) {
  const uint8_t lead = static_cast<uint8_t>(text[*at]);
  uint32_t extra = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : 0;
  if (extra > text.size() - *at - 1) extra = 0;
  uint32_t cp = extra == 0 ? lead : lead & (0x3Fu >> extra);
  for (uint32_t k = 1; k <= extra; ++k) cp = (cp << 6) | (static_cast<uint8_t>(text[*at + k]) & 0x3Fu);
  *at += 1 + extra;
  return cp;
}

int compare_names(StringView a, StringView b) {
  uint64_t i = 0, j = 0;
  while (i < a.size() && j < b.size()) {
    const uint32_t x = upcase(next_code_point(a, &i)), y = upcase(next_code_point(b, &j));
    if (x != y) return x < y ? -1 : 1;
  }
  const bool a_done = i >= a.size(), b_done = j >= b.size();
  return a_done && b_done ? 0 : (a_done ? -1 : 1);
}
}  // namespace

namespace {
constexpr StringView kWow64Node = "Wow6432Node";
// The keys below HKLM\SOFTWARE that 64-bit Windows 7 and later share between the two views ("Registry Keys Affected by WOW64"): a 32-bit program sees
// them, and everything below them, in their 64-bit place. (Classes is shared too, as a root of its own with redirected keys of its own.)
constexpr StringView kSharedSoftwareKeys[] = {
    "Clients",
    "Microsoft\\COM3",
    "Microsoft\\Cryptography\\Calais\\Current",
    "Microsoft\\Cryptography\\Calais\\Readers",
    "Microsoft\\Cryptography\\Services",
    "Microsoft\\CTF\\SystemShared",
    "Microsoft\\CTF\\TIP",
    "Microsoft\\DFS",
    "Microsoft\\Driver Signing",
    "Microsoft\\EnterpriseCertificates",
    "Microsoft\\EventSystem",
    "Microsoft\\MSMQ",
    "Microsoft\\Non-Driver Signing",
    "Microsoft\\Notepad\\DefaultFonts",
    "Microsoft\\OLE",
    "Microsoft\\RAS",
    "Microsoft\\RPC",
    "Microsoft\\Shared Tools\\MSInfo",
    "Microsoft\\SystemCertificates",
    "Microsoft\\TermServLicensing",
    "Microsoft\\TransactionServer",
    "Microsoft\\Windows\\CurrentVersion\\App Paths",
    "Microsoft\\Windows\\CurrentVersion\\Control Panel\\Cursors\\Schemes",
    "Microsoft\\Windows\\CurrentVersion\\Explorer\\AutoplayHandlers",
    "Microsoft\\Windows\\CurrentVersion\\Explorer\\DriveIcons",
    "Microsoft\\Windows\\CurrentVersion\\Explorer\\KindMap",
    "Microsoft\\Windows\\CurrentVersion\\Group Policy",
    "Microsoft\\Windows\\CurrentVersion\\Policies",
    "Microsoft\\Windows\\CurrentVersion\\PreviewHandlers",
    "Microsoft\\Windows\\CurrentVersion\\Setup",
    "Microsoft\\Windows\\CurrentVersion\\Telephony",
    "Microsoft\\Windows NT\\CurrentVersion\\Console",
    "Microsoft\\Windows NT\\CurrentVersion\\FontDpi",
    "Microsoft\\Windows NT\\CurrentVersion\\FontLink",
    "Microsoft\\Windows NT\\CurrentVersion\\FontMapper",
    "Microsoft\\Windows NT\\CurrentVersion\\Fonts",
    "Microsoft\\Windows NT\\CurrentVersion\\FontSubstitutes",
    "Microsoft\\Windows NT\\CurrentVersion\\Gre_Initialize",
    "Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options",
    "Microsoft\\Windows NT\\CurrentVersion\\LanguagePack",
    "Microsoft\\Windows NT\\CurrentVersion\\NetworkCards",
    "Microsoft\\Windows NT\\CurrentVersion\\Perflib",
    "Microsoft\\Windows NT\\CurrentVersion\\Ports",
    "Microsoft\\Windows NT\\CurrentVersion\\Print",
    "Microsoft\\Windows NT\\CurrentVersion\\ProfileList",
    "Microsoft\\Windows NT\\CurrentVersion\\Time Zones",
    "Policies",
    "RegisteredApplications",
};
// The keys below a classes root that each view has for itself (in the root's Wow6432Node for the 32-bit one); the rest of the classes are shared.
constexpr StringView kRedirectedClassKeys[] = {"CLSID", "DirectShow", "Interface", "Media Type", "MediaFoundation"};
}  // namespace

bool RegistryTree::names_equal(StringView a, StringView b) { return compare_names(a, b) == 0; }
bool RegistryTree::valid_key_name(StringView name) { return !name.empty() && utf16_units(name) <= kRegMaxNameChars; }

RegistryTree::RegistryTree(allocators::IAllocator& allocator, uint64_t now) : allocator_(allocator), keys_(allocator) {
  auto root = UniquePointer<RegKey>::make(allocator_, allocator_);
  if (!root) return;
  root->name.assign("REGISTRY");
  root->write_time = now;
  keys_.push_back(static_cast<UniquePointer<RegKey>&&>(root));
  make_defaults(now);
}

void RegistryTree::make_defaults(uint64_t now) {
  if (!key(kRoot)) return;
  static const char* const kHives[] = {"MACHINE\\HARDWARE", "MACHINE\\SAM", "MACHINE\\SECURITY", "MACHINE\\SOFTWARE\\Classes", "MACHINE\\SOFTWARE\\Classes\\CLSID", "MACHINE\\SOFTWARE\\Classes\\Interface",
                                       "MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\CLSID", "MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\Interface",
                                       // (AppID, TypeLib and SystemFileAssociations are shared by the two views, so only in the 64-bit one, as on 64-bit Windows 7 and later)
                                       "MACHINE\\SOFTWARE\\Classes\\AppID", "MACHINE\\SOFTWARE\\Classes\\TypeLib", "MACHINE\\SOFTWARE\\Classes\\SystemFileAssociations",
                                       "MACHINE\\SOFTWARE\\Classes\\Interface\\{00000000-0000-0000-C000-000000000046}", "MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\Interface\\{00000000-0000-0000-C000-000000000046}", "MACHINE\\SOFTWARE\\WOW6432Node", "MACHINE\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion", "MACHINE\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Folders",
                                       "MACHINE\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                                       // (the 32-bit view's own copies of the keys below that programs read: SOFTWARE\Microsoft is redirected)
                                       "MACHINE\\SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Folders", "MACHINE\\SOFTWARE\\WOW6432Node\\Microsoft\\Windows NT\\CurrentVersion\\AeDebug", "MACHINE\\SYSTEM\\CurrentControlSet\\Control", "MACHINE\\SYSTEM\\CurrentControlSet\\Services",
                                       "MACHINE\\SYSTEM\\CurrentControlSet\\Control\\ProductOptions",
                                       "MACHINE\\SYSTEM\\CurrentControlSet\\Control\\Lsa\\FIPSAlgorithmPolicy",      // (Enabled: below)
                                       "MACHINE\\SYSTEM\\CurrentControlSet\\Hardware Profiles\\Current",
                                       "MACHINE\\SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters", "MACHINE\\SYSTEM\\CurrentControlSet\\Services\\Tcpip6\\Parameters", "MACHINE\\SYSTEM\\CurrentControlSet\\Services\\Dnscache\\Parameters",      // (the network stack's settings: programs watch these keys for DNS changes, Chromium refuses to without the first)
                                       "MACHINE\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList", "MACHINE\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\AeDebug", "USER\\.DEFAULT", "USER\\S-1-5-21-0-0-0-1000\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Folders",
                                       "USER\\S-1-5-21-0-0-0-1000\\Environment", "USER\\S-1-5-21-0-0-0-1000\\Volatile Environment", "USER\\S-1-5-21-0-0-0-1000\\Control Panel", "USER\\S-1-5-21-0-0-0-1000\\Control Panel\\International\\Geo"};
  for (const char* path : kHives) {      // every level, one after the other: a path is made one key at a time
    const StringView whole(path);
    for (uint64_t end = whole.find('\\'); ; end = whole.find('\\', end + 1)) {
      uint32_t id = 0;
      bool created = false;
      resolve(kRoot, end == StringView::npos ? whole : whole.first(end), true, now, &id, &created);
      if (end == StringView::npos) break;
    }
  }
  bool created = false;
  auto set_text = [&](uint32_t id, const char* name, const char* value) {
    ByteBuffer data(allocator_);
    for (const char* c = value; *c; ++c) data.put16(static_cast<uint8_t>(*c));
    data.put16(0);
    set_value(id, StringView(name), 1 /* REG_SZ */, data.view(), now);
  };
  // Each view has its own Microsoft\Windows\CurrentVersion and Microsoft\Windows NT\CurrentVersion (SOFTWARE\Microsoft is redirected): the same values, but
  // a 32-bit program's program files are the (x86) ones, as on 64-bit Windows.
  static const char* const kSoftwareViews[] = {"MACHINE\\SOFTWARE\\", "MACHINE\\SOFTWARE\\WOW6432Node\\"};
  for (const char* view : kSoftwareViews) {
    const bool wow64 = view != kSoftwareViews[0];
    auto open = [&](const char* below, uint32_t* id) {
      String path(allocator_);
      return path.assign(StringView(view)) && path.append(StringView(below)) && resolve(kRoot, path.view(), false, now, id, &created) == kRegSuccess;
    };
    uint32_t version = 0;
    if (open("Microsoft\\Windows NT\\CurrentVersion", &version)) {
      set_text(version, "ProductName", "TheoryCraftOS Windows");
      set_text(version, "CurrentVersion", "10.0");
      set_text(version, "CurrentBuildNumber", "19045");
      set_text(version, "CurrentBuild", "19045");
      set_text(version, "SystemRoot", "C:\\Windows");
      set_text(version, "PathName", "C:\\Windows");
      set_text(version, "CSDVersion", "");
    }
    uint32_t setup = 0;
    if (open("Microsoft\\Windows\\CurrentVersion", &setup)) {      // where programs are installed
      // (setup programs read these: a 32-bit one asks the registry, not the environment, for the 64-bit folders, and gives up without them)
      set_text(setup, "ProgramFilesDir", wow64 ? "C:\\Program Files (x86)" : "C:\\Program Files");
      set_text(setup, "CommonFilesDir", wow64 ? "C:\\Program Files (x86)\\Common Files" : "C:\\Program Files\\Common Files");
      set_text(setup, "ProgramFilesDir (x86)", "C:\\Program Files (x86)");
      set_text(setup, "CommonFilesDir (x86)", "C:\\Program Files (x86)\\Common Files");
      set_text(setup, "ProgramW6432Dir", "C:\\Program Files");
      set_text(setup, "CommonW6432Dir", "C:\\Program Files\\Common Files");
      set_text(setup, "ProgramFilesPath", "%ProgramFiles%");
      set_text(setup, "MediaPathUnexpanded", "%SystemRoot%\\Media");
      set_text(setup, "DevicePath", "%SystemRoot%\\inf");
    }
    uint32_t common_folders = 0;
    if (open("Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Folders", &common_folders)) {      // the folders shared by all users
      set_text(common_folders, "Common AppData", "C:\\ProgramData");
      set_text(common_folders, "Common Desktop", "C:\\Users\\Public\\Desktop");
      set_text(common_folders, "Common Documents", "C:\\Users\\Public\\Documents");
      set_text(common_folders, "Common Start Menu", "C:\\ProgramData\\Microsoft\\Windows\\Start Menu");
      set_text(common_folders, "Common Programs", "C:\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs");
      set_text(common_folders, "Common Startup", "C:\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs\\Startup");
      set_text(common_folders, "Fonts", "C:\\Windows\\Fonts");
    }
  }
  // Media Foundation's byte stream handlers: the source resolver of mfplat.dll looks a file's extension and a stream's MIME type up below
  // ...\Windows Media Foundation\ByteStreamHandlers, where the names of a key's values are the handler classes. The WAVE handler of mfsrcsnk.dll
  // (ole32.dll knows the library of the class) is the one that comes with the system. SOFTWARE\Microsoft is redirected, so each view has the keys.
  static const char* const kWaveSelectors[] = {".wav", "audio/wav", "audio/x-wav", "audio/vnd.wave"};
  for (const char* view : kSoftwareViews) {
    for (const char* selector : kWaveSelectors) {
      String path(allocator_);
      if (!path.assign(StringView(view)) || !path.append(StringView("Microsoft\\Windows Media Foundation\\ByteStreamHandlers\\")) || !path.append(StringView(selector))) [[unlikely]] continue;
      const StringView whole = path.view();
      uint32_t id = 0;
      uint32_t result = kRegSuccess;
      for (uint64_t end = whole.find('\\'); ; end = whole.find('\\', end + 1)) {      // (a path is made one key at a time)
        result = resolve(kRoot, end == StringView::npos ? whole : whole.first(end), true, now, &id, &created);
        if (end == StringView::npos || result != kRegSuccess) break;
      }
      if (result == kRegSuccess) set_text(id, "{42C9B9F5-16FC-47EF-AF22-DA05F7C842E3}", "WAV Byte Stream Handler");
    }
  }
  // AppID and TypeLib below Classes\Wow6432Node (made by systems before the two views were kept apart) are shared keys: an empty one is taken away.
  static const char* const kNoLongerPerView[] = {"MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\AppID", "MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\TypeLib"};
  for (const char* path : kNoLongerPerView) {
    uint32_t id = 0;
    if (resolve(kRoot, StringView(path), false, now, &id, &created) != kRegSuccess) continue;
    const RegKey* k = key(id);
    bool empty = k && k->values.count() == 0;
    for (uint64_t i = 0; empty && i < k->subkeys.count(); ++i) empty = !alive(k->subkeys[i]);
    if (empty && k->open_handles == 0) delete_key(id);
  }
  uint32_t geo = 0;
  if (resolve(kRoot, StringView("USER\\S-1-5-21-0-0-0-1000\\Control Panel\\International\\Geo"), false, now, &geo, &created) == kRegSuccess) {      // the user's place (GetUserGeoID)
    auto text = [&](const char* name, const char* value) {
      ByteBuffer data(allocator_);
      for (const char* c = value; *c; ++c) data.put16(static_cast<uint8_t>(*c));
      data.put16(0);
      set_value(geo, StringView(name), 1 /* REG_SZ */, data.view(), now);
    };
    text("Nation", "244");
    text("Name", "US");
  }
  uint32_t profiles = 0;
  if (resolve(kRoot, StringView("MACHINE\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList"), false, now, &profiles, &created) == kRegSuccess) {
    auto expandable = [&](const char* name, const char* value) {      // REG_EXPAND_SZ: the folders every profile API answers with
      ByteBuffer data(allocator_);
      for (const char* c = value; *c; ++c) data.put16(static_cast<uint8_t>(*c));
      data.put16(0);
      set_value(profiles, StringView(name), 2 /* REG_EXPAND_SZ */, data.view(), now);
    };
    expandable("ProfilesDirectory", "%SystemDrive%\\Users");
    expandable("Default", "%SystemDrive%\\Users\\Default");
    expandable("Public", "%SystemDrive%\\Users\\Public");
    expandable("ProgramData", "%SystemDrive%\\ProgramData");
  }
  static const char* const kUnknown[] = {"MACHINE\\SOFTWARE\\Classes\\Interface\\{00000000-0000-0000-C000-000000000046}",
                                         "MACHINE\\SOFTWARE\\Classes\\Wow6432Node\\Interface\\{00000000-0000-0000-C000-000000000046}"};
  for (const char* path : kUnknown) {      // the interface every COM interface derives from, in both views
    uint32_t id = 0;
    if (resolve(kRoot, StringView(path), false, now, &id, &created) != kRegSuccess) continue;
    ByteBuffer data(allocator_);
    for (const char* c = "IUnknown"; *c; ++c) data.put16(static_cast<uint8_t>(*c));
    data.put16(0);
    set_value(id, StringView(""), 1 /* REG_SZ */, data.view(), now);
  }
  // The 32-bit view's classes are the ones below Classes\Wow6432Node: SOFTWARE\Wow6432Node\Classes is a link to them, as on 64-bit Windows.
  uint32_t classes32 = 0;
  if (resolve(kRoot, StringView("MACHINE\\SOFTWARE\\Wow6432Node\\Classes"), true, now, &classes32, &created) == kRegSuccess) {
    if (RegKey* k = key(classes32)) k->link = true;
    ByteBuffer target(allocator_);
    for (const char* c = "\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\Wow6432Node"; *c; ++c) target.put16(static_cast<uint8_t>(*c));
    set_value(classes32, StringView("SymbolicLinkValue"), kRegLinkType, target.view(), now);
  }
  uint32_t product = 0;
  if (resolve(kRoot, StringView("MACHINE\\SYSTEM\\CurrentControlSet\\Control\\ProductOptions"), false, now, &product, &created) == kRegSuccess) {
    ByteBuffer type(allocator_);
    for (const char* c = "WinNT"; *c; ++c) type.put16(static_cast<uint8_t>(*c));
    type.put16(0);
    set_value(product, StringView("ProductType"), 1 /* REG_SZ */, type.view(), now);
    // ProductPolicy: the licence values NtQueryLicenseValue answers from (SLGetWindowsInformation*, the MUI loader). A header { ULONG Size, DataSize, EndMarker, 0, 0 },
    // the values one after the other - each { USHORT Size, NameSize, Type, DataSize; ULONG Flags, 0 }, its UTF-16 name, its data, padded to 4 bytes - and a ULONG 0x45 at the end.
    struct PolicyValue { const char* name; uint32_t type; const char* text; uint32_t number; };
    static const PolicyValue kPolicy[] = {
        {"Kernel-MUI-Language-Allowed", 1, "EMPTY", 0},      {"Kernel-MUI-Language-Disallowed", 1, "EMPTY", 0}, {"Kernel-MUI-Number-Allowed", 4, nullptr, 1000},
        {"Kernel-ProductInfo", 4, nullptr, 0x30 /* PRODUCT_PROFESSIONAL */}, {"Kernel-WindowsMaxMemAllowedx64", 4, nullptr, 0x200000 /* MB */},
        {"Kernel-WindowsMaxMemAllowedx86", 4, nullptr, 0x1000}, {"Security-SPP-GenuineLocalStatus", 4, nullptr, 1}};
    ByteBuffer values(allocator_);
    for (const PolicyValue& v : kPolicy) {
      ByteBuffer name(allocator_), data(allocator_);
      for (const char* c = v.name; *c; ++c) name.put16(static_cast<uint8_t>(*c));
      if (v.text) {
        for (const char* c = v.text; *c; ++c) data.put16(static_cast<uint8_t>(*c));
        data.put16(0);
      } else {
        data.put32(v.number);
      }
      const uint32_t size = (16 + uint32_t(name.size()) + uint32_t(data.size()) + 3) & ~3u;
      values.put16(size); values.put16(uint32_t(name.size())); values.put16(v.type); values.put16(uint32_t(data.size()));
      values.put32(0); values.put32(0);
      values.append(name.view());
      values.append(data.view());
      values.put_zeros(size - 16 - name.size() - data.size());
    }
    ByteBuffer policy(allocator_);
    policy.put32(20 + uint32_t(values.size()) + 4); policy.put32(uint32_t(values.size())); policy.put32(4); policy.put32(0); policy.put32(0);
    policy.append(values.view());
    policy.put32(0x45);
    set_value(product, StringView("ProductPolicy"), 3 /* REG_BINARY */, policy.view(), now);
  }
  // The FIPS policy (Enabled, 0 by default) that BCryptGetFipsAlgorithmMode and CryptoAPI read: set only when it is not there, since it is the
  // administrator's setting to change.
  uint32_t fips = 0;
  if (resolve(kRoot, StringView("MACHINE\\SYSTEM\\CurrentControlSet\\Control\\Lsa\\FIPSAlgorithmPolicy"), false, now, &fips, &created) == kRegSuccess &&
      !find_value(fips, StringView("Enabled"))) {
    ByteBuffer zero(allocator_);
    zero.put32(0);
    set_value(fips, StringView("Enabled"), 4 /* REG_DWORD */, zero.view(), now);
  }
  // What Windows makes again at every boot is volatile there too: it is not saved (RegistryStore.hpp).
  static const char* const kVolatile[] = {"MACHINE\\HARDWARE", "USER\\S-1-5-21-0-0-0-1000\\Volatile Environment"};
  for (const char* path : kVolatile) {
    uint32_t id = 0;
    if (resolve(kRoot, StringView(path), false, now, &id, &created) == kRegSuccess) set_volatile(id, true);
  }
}

uint32_t RegistryTree::find_child(uint32_t parent, StringView name) const {
  const RegKey* p = key(parent);
  if (!p) return ~0u;
  for (uint64_t i = 0; i < p->subkeys.count(); ++i) {
    const uint32_t id = p->subkeys[i];
    const RegKey* k = key(id);
    if (k && !k->deleted && names_equal(k->name.view(), name)) return id;
  }
  return ~0u;
}

bool RegistryTree::link_child(uint32_t parent, uint32_t child) {
  RegKey* p = key(parent);
  const RegKey* c = key(child);
  if (!p || !c) return false;
  uint64_t at = 0;
  while (at < p->subkeys.count()) {
    const RegKey* other = key(p->subkeys[at]);
    if (other && compare_names(other->name.view(), c->name.view()) > 0) break;
    ++at;
  }
  return p->subkeys.insert(at, child);
}

uint32_t RegistryTree::new_key(uint32_t parent, StringView name, uint64_t now) {
  auto fresh = UniquePointer<RegKey>::make(allocator_, allocator_);
  if (!fresh || !fresh->name.assign(name)) return ~0u;
  fresh->parent = parent;
  fresh->write_time = now;
  const uint32_t id = static_cast<uint32_t>(keys_.count());
  if (!keys_.push_back(static_cast<UniquePointer<RegKey>&&>(fresh))) return ~0u;
  if (!link_child(parent, id)) {
    keys_.remove_at(id);
    return ~0u;
  }
  if (RegKey* p = key(parent)) p->write_time = now;
  ++changes_;
  return id;
}

uint32_t RegistryTree::resolve(uint32_t base, StringView path, bool create, uint64_t now, uint32_t* id, bool* created) {
  if (created) *created = false;
  if (!alive(base)) return kRegKeyDeleted;
  uint32_t at = base;
  uint64_t pos = 0;
  if (path.starts_with('\\')) {
    pos = 1;
    uint64_t end = path.find('\\', pos);
    if (end == StringView::npos) end = path.size();
    if (!names_equal(path.substr(pos, end - pos), key(kRoot)->name.view())) return kRegNameNotFound;
    at = kRoot;
    pos = end < path.size() ? end + 1 : end;
  }
  uint32_t depth = 0;
  bool made = false;
  while (pos < path.size()) {
    uint64_t end = path.find('\\', pos);
    if (end == StringView::npos) end = path.size();
    const StringView part = path.substr(pos, end - pos);
    pos = end < path.size() ? end + 1 : end;
    if (part.empty()) return kRegNameNotFound;      // "a\\b" and a trailing '\' name nothing
    if (!valid_key_name(part) || ++depth > kRegMaxDepth) return kRegInvalidParameter;
    uint32_t child = find_child(at, part);
    if (child == ~0u) {
      if (!create || pos < path.size()) return kRegNameNotFound;      // only the last key of a path is made: its parents have to be there
      child = new_key(at, part, now);
      if (child == ~0u) return kRegNoMemory;
      made = true;
    } else {
      made = false;
    }
    at = child;
  }
  *id = at;
  if (created) *created = made;
  return kRegSuccess;
}

uint32_t RegistryTree::link_target(uint32_t id, String* out) const {
  const RegValue* v = find_value(id, StringView("SymbolicLinkValue"));
  if (!v || v->type != kRegLinkType || v->data.size() % 2 != 0) return kRegNameNotFound;
  out->clear();
  const ConstByteView data = v->data.view();
  for (uint64_t i = 0; i + 1 < data.size(); i += 2) {      // UTF-16 to UTF-8 (a surrogate that is not one of a pair is kept as its three bytes)
    uint32_t cp = uint32_t(data[i]) | uint32_t(data[i + 1]) << 8;
    if (cp - 0xD800u < 0x400u && i + 3 < data.size()) {
      const uint32_t low = uint32_t(data[i + 2]) | uint32_t(data[i + 3]) << 8;
      if (low - 0xDC00u < 0x400u) { cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00); i += 2; }
    }
    char bytes[4];
    uint32_t n = 0;
    if (cp < 0x80) { bytes[n++] = char(cp); }
    else if (cp < 0x800) { bytes[n++] = char(0xC0 | (cp >> 6)); bytes[n++] = char(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { bytes[n++] = char(0xE0 | (cp >> 12)); bytes[n++] = char(0x80 | ((cp >> 6) & 0x3F)); bytes[n++] = char(0x80 | (cp & 0x3F)); }
    else { bytes[n++] = char(0xF0 | (cp >> 18)); bytes[n++] = char(0x80 | ((cp >> 12) & 0x3F)); bytes[n++] = char(0x80 | ((cp >> 6) & 0x3F)); bytes[n++] = char(0x80 | (cp & 0x3F)); }
    if (!out->append(StringView(bytes, n))) [[unlikely]] return kRegNoMemory;
  }
  return kRegSuccess;
}

uint32_t RegistryTree::open_path(uint32_t base, StringView path, const OpenRequest& request, uint32_t* id, bool* created) {
  *created = false;
  if (!alive(base)) [[unlikely]] return kRegKeyDeleted;
  String work(allocator_);
  if (!work.assign(path)) [[unlikely]] return kRegNoMemory;
  uint32_t at = base, reparses = 0, depth = 0;
  uint64_t pos = 0;
  uint64_t literal_until = 0;          // the bytes of `work` that are a link's target: walked as they are, in any view
  bool first = true;                   // the next component is the first below `base`
  bool last_literal = false;           // the last component was taken as it is (a link's target, a Wow6432Node)
  bool view32 = request.view32;
  for (;;) {
    const StringView text = work.view();
    while (pos < text.size() && text[pos] == '\\') ++pos;      // (empty components - "a\\\\b", a trailing backslash - name nothing and are passed over)
    if (pos >= text.size()) break;
    uint64_t end = text.find('\\', pos);
    if (end == StringView::npos) end = text.size();
    const StringView part = text.substr(pos, end - pos);
    uint64_t next = end;
    while (next < text.size() && text[next] == '\\') ++next;
    const bool last = next >= text.size();
    if (utf16_units(part) > kRegMaxNameChars || ++depth > kRegMaxDepth) [[unlikely]] return kRegInvalidParameter;
    last_literal = pos < literal_until || names_equal(part, kWow64Node);
    if (first && view32 && !request.explicit32 && starts_64bit(at)) view32 = false;      // a handle to a 64-bit key: the walk below it stays in the 64-bit view
    if (view32 && !last_literal) {
      if (const uint32_t status = view_parent(at, part, request.create && last, request.now, &at)) return status;
    }
    first = false;
    uint32_t child = find_child(at, part);
    if (child == ~0u) {
      if (!last || !request.create) return kRegNameNotFound;      // only the last key of a path is made: its parents have to be there
      child = new_key(at, part, request.now);
      if (child == ~0u) [[unlikely]] return kRegNoMemory;
      if (request.create_link) key(child)->link = true;
      *created = true;
      *id = child;
      return kRegSuccess;
    }
    if (last && request.create_link) return kRegNameCollision;      // (a link is always a new key)
    const RegKey* k = key(child);
    if (k->link && !(last && request.open_link)) {      // a symbolic link: the walk goes on at its target (an absolute name, \REGISTRY\...), with what is left of the path after it
      if (++reparses > kMaxReparses) [[unlikely]] return kRegNameTooLong;
      String target(allocator_);
      if (const uint32_t status = link_target(child, &target)) return status;
      const StringView t = target.view();
      static constexpr StringView kPrefix = "\\REGISTRY";
      if (t.size() < kPrefix.size() || !names_equal(t.first(kPrefix.size()), kPrefix) || (t.size() > kPrefix.size() && t[kPrefix.size()] != '\\')) return kRegNameNotFound;
      String reparsed(allocator_);
      if (!reparsed.assign(t.without_prefix(kPrefix.size())) || (!last && (!reparsed.push_back('\\') || !reparsed.append(text.without_prefix(next))))) [[unlikely]] return kRegNoMemory;
      if (reparsed.size() > kMaxPathBytes) [[unlikely]] return kRegNameTooLong;
      const uint64_t still_literal = literal_until > next ? literal_until - next : 0;      // (a link inside a link's target: the rest of that target is literal too)
      literal_until = (t.size() - kPrefix.size()) + (still_literal != 0 ? 1 + still_literal : 0);
      work = static_cast<String&&>(reparsed);
      pos = 0;
      at = kRoot;
      depth = 0;
      continue;
    }
    at = child;
    pos = next;
  }
  // A 32-bit walk that ends on a redirected 64-bit key ends on its twin (not one that only names the key it starts from, unless KEY_WOW64_32KEY was asked for).
  if (view32 && !last_literal && (!first || request.explicit32)) {
    if (const uint32_t status = view_final(at, request.create, request.now, &at)) return status;
  }
  *id = at;
  return kRegSuccess;
}

// ---- the 32-bit view (WoW64 registry redirection) ------------------------------------------------------------------------------------------------------------

bool RegistryTree::chain_down(uint32_t id, List<uint32_t>* down) const {
  down->clear();
  uint32_t at = id;
  for (uint32_t steps = 0;; ++steps) {
    if (!key(at) || steps > kRegMaxDepth + 2) [[unlikely]] return false;
    if (!down->insert(0, at)) [[unlikely]] return false;
    if (at == kRoot) return true;
    at = key(at)->parent;
  }
}

RegistryTree::ViewPlace RegistryTree::place_of(const List<uint32_t>& down) const {
  ViewPlace place;
  const uint64_t n = down.count();
  auto name = [&](uint64_t i) { return key(down[i])->name.view(); };
  uint64_t below = 0;
  if (n >= 3 && names_equal(name(1), "MACHINE") && names_equal(name(2), "SOFTWARE")) {
    if (n >= 4 && names_equal(name(3), "Classes")) { place.area = 2; place.root64 = down[3]; below = 4; }
    else { place.area = 1; place.root64 = down[2]; below = 3; }
  } else if (n >= 3 && names_equal(name(1), "USER")) {
    static constexpr StringView kSuffix = "_Classes";
    const StringView hive = name(2);
    if (hive.size() > kSuffix.size() && names_equal(hive.without_prefix(hive.size() - kSuffix.size()), kSuffix)) { place.area = 2; place.root64 = down[2]; below = 3; }
    else if (n >= 5 && names_equal(name(3), "Software") && names_equal(name(4), "Classes")) { place.area = 2; place.root64 = down[4]; below = 5; }
  }
  if (place.area == 0) return place;
  place.side32 = n > below && names_equal(name(below), kWow64Node);
  place.rel_begin = place.side32 ? below + 1 : below;
  return place;
}

RegistryTree::Wow64Kind RegistryTree::classify(const ViewPlace& place, const List<uint32_t>& down, StringView extra) const {
  if (place.area == 0) return Wow64Kind::Neither;
  const uint64_t below = down.count() - place.rel_begin + (extra.empty() ? 0 : 1);      // components of the path below the root
  auto component = [&](uint64_t i) { return place.rel_begin + i < down.count() ? key(down[place.rel_begin + i])->name.view() : extra; };
  if (place.area == 2) {
    if (below == 0) return Wow64Kind::Shared;
    for (StringView redirected : kRedirectedClassKeys) if (names_equal(component(0), redirected)) return Wow64Kind::Redirected;
    return Wow64Kind::Shared;
  }
  if (below == 0) return Wow64Kind::Redirected;      // HKLM\SOFTWARE itself
  if (names_equal(component(0), "Classes")) return Wow64Kind::Shared;
  for (StringView shared : kSharedSoftwareKeys) {      // a shared key, or a key below one
    uint64_t index = 0, start = 0;
    bool match = true;
    while (match && start <= shared.size()) {
      uint64_t end = shared.find('\\', start);
      if (end == StringView::npos) end = shared.size();
      match = index < below && names_equal(component(index), shared.substr(start, end - start));
      ++index;
      start = end + 1;
    }
    if (match) return Wow64Kind::Shared;
  }
  return Wow64Kind::Redirected;
}

RegistryTree::Wow64Kind RegistryTree::wow64_kind(uint32_t id) const {
  List<uint32_t> down(allocator_);
  if (!chain_down(id, &down)) [[unlikely]] return Wow64Kind::Neither;
  return classify(place_of(down), down, StringView());
}

// The key of `down`'s place in the other view: below the root's Wow6432Node (`want32`) or below the root itself. Missing keys on the way are made with `create`.
uint32_t RegistryTree::counterpart(const ViewPlace& place, const List<uint32_t>& down, bool want32, bool create, uint64_t now, uint32_t* out) {
  if (want32 == place.side32) {
    *out = down[down.count() - 1];
    return kRegSuccess;
  }
  uint32_t at = place.root64;
  if (want32) {
    uint32_t node = find_child(at, kWow64Node);
    if (node == ~0u) {
      if (!create) return kRegNameNotFound;
      node = new_key(at, place.area == 1 ? StringView("WOW6432Node") : kWow64Node, now);      // (the names 64-bit Windows gives them)
      if (node == ~0u) [[unlikely]] return kRegNoMemory;
    }
    at = node;
  }
  for (uint64_t i = place.rel_begin; i < down.count(); ++i) {
    const StringView name = key(down[i])->name.view();
    uint32_t child = find_child(at, name);
    if (child == ~0u) {
      if (!create) return kRegNameNotFound;
      child = new_key(at, name, now);
      if (child == ~0u) [[unlikely]] return kRegNoMemory;
    }
    if (key(child)->link) return kRegNameNotFound;      // (a link has no keys below it)
    at = child;
  }
  *out = at;
  return kRegSuccess;
}

// Whether `id` is a redirected key of the 64-bit view (HKLM\SOFTWARE, Classes\CLSID, ...).
bool RegistryTree::starts_64bit(uint32_t id) const {
  List<uint32_t> down(allocator_);
  if (!chain_down(id, &down)) [[unlikely]] return false;
  const ViewPlace place = place_of(down);
  return place.area != 0 && !place.side32 && classify(place, down, StringView()) == Wow64Kind::Redirected;
}

// The key in which the 32-bit view looks up `part` below `at`: `at` itself, or its twin in the other view.
uint32_t RegistryTree::view_parent(uint32_t at, StringView part, bool create, uint64_t now, uint32_t* out) {
  *out = at;
  List<uint32_t> down(allocator_);
  if (!chain_down(at, &down)) [[unlikely]] return kRegNoMemory;
  const ViewPlace place = place_of(down);
  if (place.area == 0) return kRegSuccess;
  return counterpart(place, down, classify(place, down, part) == Wow64Kind::Redirected, create, now, out);
}

// The key a 32-bit walk ends on: a redirected 64-bit key is its twin.
uint32_t RegistryTree::view_final(uint32_t at, bool create, uint64_t now, uint32_t* out) {
  *out = at;
  List<uint32_t> down(allocator_);
  if (!chain_down(at, &down)) [[unlikely]] return kRegNoMemory;
  const ViewPlace place = place_of(down);
  if (place.area == 0 || place.side32 || classify(place, down, StringView()) != Wow64Kind::Redirected) return kRegSuccess;
  return counterpart(place, down, true, create, now, out);
}

bool RegistryTree::full_name(uint32_t id, String* out) const {
  const RegKey* k = key(id);
  if (!k) return false;
  if (id == kRoot) return out->assign("\\") && out->append(k->name.view());
  return full_name(k->parent, out) && out->append("\\") && out->append(k->name.view());
}

void RegistryTree::add_handle(uint32_t id) { if (RegKey* k = key(id)) ++k->open_handles; }

void RegistryTree::drop_if_unused(uint32_t id) {
  RegKey* k = key(id);
  if (!k || !k->deleted || k->open_handles != 0) return;
  k->values.clear();
}

void RegistryTree::release_handle(uint32_t id) {
  RegKey* k = key(id);
  if (!k) return;
  if (k->open_handles != 0) --k->open_handles;
  drop_if_unused(id);
}

uint32_t RegistryTree::delete_key(uint32_t id) {
  RegKey* k = key(id);
  if (!k || k->deleted) return kRegKeyDeleted;
  if (id == kRoot) return kRegCannotDelete;
  for (uint64_t i = 0; i < k->subkeys.count(); ++i) if (alive(k->subkeys[i])) return kRegCannotDelete;
  k->deleted = true;
  ++changes_;
  RegKey* parent = key(k->parent);
  if (parent) {
    for (uint64_t i = 0; i < parent->subkeys.count(); ++i) if (parent->subkeys[i] == id) { parent->subkeys.remove_at(i); break; }
  }
  drop_if_unused(id);
  return kRegSuccess;
}

const RegValue* RegistryTree::find_value(uint32_t id, StringView name) const {
  const RegKey* k = key(id);
  if (!k) return nullptr;
  for (uint64_t i = 0; i < k->values.count(); ++i) {
    const UniquePointer<RegValue>& v = k->values[i];
    if (v && names_equal(v->name.view(), name)) return v.get();
  }
  return nullptr;
}

uint32_t RegistryTree::set_value(uint32_t id, StringView name, uint32_t type, ConstByteView data, uint64_t now) {
  RegKey* k = key(id);
  if (!k || k->deleted) return kRegKeyDeleted;
  if (utf16_units(name) > kRegMaxValueNameChars || data.size() > kRegMaxValueBytes) return kRegInvalidParameter;
  for (uint64_t i = 0; i < k->values.count(); ++i) {
    UniquePointer<RegValue>& v = k->values[i];
    if (v && names_equal(v->name.view(), name)) {
      auto replacement = UniquePointer<RegValue>::make(allocator_, allocator_);
      if (!replacement || !replacement->name.assign(v->name.view()) || !replacement->data.append(data)) return kRegNoMemory;
      replacement->type = type;
      v = static_cast<UniquePointer<RegValue>&&>(replacement);
      k->write_time = now;
      ++changes_;
      return kRegSuccess;
    }
  }
  auto fresh = UniquePointer<RegValue>::make(allocator_, allocator_);
  if (!fresh || !fresh->name.assign(name) || !fresh->data.append(data)) return kRegNoMemory;
  fresh->type = type;
  if (!k->values.push_back(static_cast<UniquePointer<RegValue>&&>(fresh))) return kRegNoMemory;
  k->write_time = now;
  ++changes_;
  return kRegSuccess;
}

uint32_t RegistryTree::delete_value(uint32_t id, StringView name, uint64_t now) {
  RegKey* k = key(id);
  if (!k || k->deleted) return kRegKeyDeleted;
  for (uint64_t i = 0; i < k->values.count(); ++i) {
    const UniquePointer<RegValue>& v = k->values[i];
    if (v && names_equal(v->name.view(), name)) {
      k->values.remove_at(i);
      k->write_time = now;
      ++changes_;
      return kRegSuccess;
    }
  }
  return kRegNameNotFound;
}

uint32_t RegistryTree::rename_key(uint32_t id, StringView new_name, uint64_t now) {
  RegKey* k = key(id);
  if (!k || k->deleted) return kRegKeyDeleted;
  if (id == kRoot || k->parent == kRoot) return kRegCannotDelete;
  if (!valid_key_name(new_name)) return kRegInvalidParameter;
  if (find_child(k->parent, new_name) != ~0u) return kRegCannotDelete;      // (taken, by this key too: Windows answers so)
  RegKey* parent = key(k->parent);
  if (!parent) return kRegKeyDeleted;
  for (uint64_t i = 0; i < parent->subkeys.count(); ++i) if (parent->subkeys[i] == id) { parent->subkeys.remove_at(i); break; }
  if (!k->name.assign(new_name) || !link_child(k->parent, id)) return kRegNoMemory;
  k->write_time = now;
  parent->write_time = now;
  ++changes_;
  return kRegSuccess;
}

uint32_t RegistryTree::delete_tree(uint32_t id) {
  RegKey* k = key(id);
  if (!k || k->deleted) return kRegKeyDeleted;
  if (id == kRoot) return kRegCannotDelete;
  while (k->subkeys.count() != 0) {      // (delete_key takes the child out of the list, so the last one is always the next)
    const uint32_t child = k->subkeys[k->subkeys.count() - 1];
    const uint32_t status = alive(child) ? delete_tree(child) : kRegSuccess;
    if (status != kRegSuccess) return status;
    if (k->subkeys.count() != 0 && k->subkeys[k->subkeys.count() - 1] == child) k->subkeys.remove_at(k->subkeys.count() - 1);
  }
  return delete_key(id);
}

bool RegistryTree::has_open_handles(uint32_t id) const {
  const RegKey* k = key(id);
  if (!k || k->deleted) return false;
  if (k->open_handles != 0) return true;
  for (uint64_t i = 0; i < k->subkeys.count(); ++i) if (has_open_handles(k->subkeys[i])) return true;
  return false;
}

uint32_t RegistryTree::count_open_keys(uint32_t id) const {
  const RegKey* k = key(id);
  if (!k || k->deleted) return 0;
  uint32_t n = k->open_handles != 0 ? 1 : 0;
  for (uint64_t i = 0; i < k->subkeys.count(); ++i) n += count_open_keys(k->subkeys[i]);
  return n;
}

namespace {
constexpr uint32_t kImageMagic = 0x48524354u;      // "TCRH"
constexpr uint32_t kImageVersion = 1;
bool put_text(ByteBuffer* out, StringView text) { return text.size() <= 0xFFFFFFFFu && out->put32(static_cast<uint32_t>(text.size())) && out->append(ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size())); }
}  // namespace

// A key that goes into the image: alive, and for a persistent image neither volatile nor a hive with a file of its own.
bool RegistryTree::kept(uint32_t id, bool persistent_only) const {
  const RegKey* k = key(id);
  if (!k || k->deleted) return false;
  return !persistent_only || (!k->volatile_key && !k->loaded_hive);
}

bool RegistryTree::save_node(uint32_t id, ByteBuffer* out, uint32_t depth, bool persistent_only) const {
  const RegKey* k = key(id);
  if (!k || k->deleted || depth > kRegMaxDepth) return false;
  if (!put_text(out, k->name.view()) || !out->put32((k->volatile_key ? 1u : 0u) | (k->link ? 2u : 0u)) || !out->put32(static_cast<uint32_t>(k->write_time)) || !out->put32(static_cast<uint32_t>(k->write_time >> 32))) return false;
  if (!out->put32(static_cast<uint32_t>(k->values.count()))) return false;
  for (uint64_t i = 0; i < k->values.count(); ++i) {
    const UniquePointer<RegValue>& v = k->values[i];
    if (!v || !put_text(out, v->name.view()) || !out->put32(v->type) || !out->put32(static_cast<uint32_t>(v->data.size())) || !out->append(v->data.view())) return false;
  }
  uint32_t live = 0;
  for (uint64_t i = 0; i < k->subkeys.count(); ++i) if (kept(k->subkeys[i], persistent_only)) ++live;
  if (!out->put32(live)) return false;
  for (uint64_t i = 0; i < k->subkeys.count(); ++i) if (kept(k->subkeys[i], persistent_only) && !save_node(k->subkeys[i], out, depth + 1, persistent_only)) return false;
  return true;
}

bool RegistryTree::save(uint32_t id, ByteBuffer* out) const {
  return out->put32(kImageMagic) && out->put32(kImageVersion) && save_node(id, out, 0, false);
}

bool RegistryTree::save_persistent(ByteBuffer* out) const {
  return out->put32(kImageMagic) && out->put32(kImageVersion) && save_node(kRoot, out, 0, true);
}

// Walks one node without making anything: every length is checked against what is left, so that restore() can run on an image that is known to parse.
bool RegistryTree::check_node(ByteReader& in, uint32_t depth) {
  if (depth > kRegMaxDepth) return false;
  const uint32_t name_size = in.le32();
  if (!in.ok() || name_size > in.remaining()) [[unlikely]] return false;
  const ConstByteView name = in.take(name_size);
  if (depth != 0 && !valid_key_name(StringView(reinterpret_cast<const char*>(name.data()), name.size()))) return false;
  in.le32();
  in.le64();
  const uint32_t values = in.le32();
  if (!in.ok() || values > in.remaining() / 12) [[unlikely]] return false;
  for (uint32_t i = 0; i < values; ++i) {
    const uint32_t value_name = in.le32();
    if (!in.ok() || value_name > in.remaining()) [[unlikely]] return false;
    const ConstByteView text = in.take(value_name);
    if (utf16_units(StringView(reinterpret_cast<const char*>(text.data()), text.size())) > kRegMaxValueNameChars) [[unlikely]] return false;
    in.le32();
    const uint32_t size = in.le32();
    if (!in.ok() || size > kRegMaxValueBytes || size > in.remaining()) return false;
    in.skip(size);
  }
  const uint32_t subkeys = in.le32();
  if (!in.ok() || subkeys > in.remaining() / 24) [[unlikely]] return false;
  for (uint32_t i = 0; i < subkeys; ++i) if (!check_node(in, depth + 1)) return false;
  return in.ok();
}

bool RegistryTree::valid_image(ConstByteView image) {
  ByteReader in(image);
  if (in.le32() != kImageMagic || in.le32() != kImageVersion || !in.ok()) return false;
  return check_node(in, 0) && in.at_end();
}

uint32_t RegistryTree::restore_node(uint32_t id, ByteReader& in, uint64_t now, uint32_t depth) {
  const uint32_t name_size = in.le32();
  in.skip(name_size);      // (the top key keeps its own name; a subkey's name was read by the caller)
  const uint32_t flags = in.le32();
  const uint64_t written = in.le64();
  if (RegKey* k = key(id)) { k->volatile_key = (flags & 1) != 0; k->link = (flags & 2) != 0; }
  const uint32_t values = in.le32();
  for (uint32_t i = 0; i < values; ++i) {
    const uint32_t value_name = in.le32();
    const ConstByteView text = in.take(value_name);
    const uint32_t type = in.le32();
    const uint32_t size = in.le32();
    const ConstByteView data = in.take(size);
    if (!in.ok()) return kRegInvalidParameter;
    const uint32_t status = set_value(id, StringView(reinterpret_cast<const char*>(text.data()), text.size()), type, data, now);
    if (status != kRegSuccess) return status;
  }
  const uint32_t subkeys = in.le32();
  for (uint32_t i = 0; i < subkeys; ++i) {
    ByteReader peek = in;      // the child's name comes first in its node: read it here, then let the child's own pass skip it
    const uint32_t child_name = peek.le32();
    const ConstByteView text = peek.take(child_name);
    if (!peek.ok()) return kRegInvalidParameter;
    const StringView name(reinterpret_cast<const char*>(text.data()), text.size());
    uint32_t child = find_child(id, name);
    if (child == ~0u) child = new_key(id, name, now);
    if (child == ~0u) return kRegNoMemory;
    const uint32_t status = restore_node(child, in, now, depth + 1);
    if (status != kRegSuccess) return status;
  }
  if (!in.ok()) return kRegInvalidParameter;
  if (RegKey* k = key(id)) if (written != 0) k->write_time = written;      // (the key was last written when the image says, not when it was read back)
  return kRegSuccess;
}

uint32_t RegistryTree::restore(uint32_t id, ConstByteView image, bool replace, uint64_t now) {
  if (!alive(id)) return kRegKeyDeleted;
  if (!valid_image(image)) return kRegInvalidParameter;
  if (replace) {
    RegKey* k = key(id);
    k->values.clear();
    while (k->subkeys.count() != 0) {
      const uint32_t child = k->subkeys[k->subkeys.count() - 1];
      const uint64_t before = k->subkeys.count();
      if (alive(child)) delete_tree(child);
      if (k->subkeys.count() == before) k->subkeys.remove_at(before - 1);
    }
  }
  ByteReader in(image);
  in.le32();
  in.le32();
  return restore_node(id, in, now, 0);
}

RegistryTree::Statistics RegistryTree::statistics(uint32_t id) const {
  Statistics s;
  const RegKey* k = key(id);
  if (!k) return s;
  for (uint64_t i = 0; i < k->subkeys.count(); ++i) {
    const RegKey* c = key(k->subkeys[i]);
    if (!c || c->deleted) continue;
    ++s.subkeys;
    const uint32_t bytes = utf16_units(c->name.view()) * 2;
    if (bytes > s.max_subkey_name_bytes) s.max_subkey_name_bytes = bytes;
  }
  for (uint64_t i = 0; i < k->values.count(); ++i) {
    const UniquePointer<RegValue>& v = k->values[i];
    if (!v) continue;
    ++s.values;
    const uint32_t bytes = utf16_units(v->name.view()) * 2;
    if (bytes > s.max_value_name_bytes) s.max_value_name_bytes = bytes;
    if (v->data.size() > s.max_value_data_bytes) s.max_value_data_bytes = static_cast<uint32_t>(v->data.size());
  }
  return s;
}

}  // namespace process::windowsabi
