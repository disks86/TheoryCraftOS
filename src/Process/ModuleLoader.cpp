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
#include "Process/ModuleLoader.hpp"
#include "Process/ImageCache.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Windows/tcos_api_sets.h"
#include "Windows/tcos_dll_layering.h"

namespace process {

namespace {

constexpr uint64_t kPage = AddressSpace::kPageSize;
constexpr uint64_t kDllHint = 0x00007FF800000000ull;      // where libraries are looked for room, from here upwards (a Windows-like place)
constexpr uint32_t kMaxModules = 512;
constexpr uint64_t kMaxLibraryBytes = 1ull << 30;      // (a browser's main DLL is a third of that)
constexpr uint32_t kMaxDepth = 16;
constexpr uint64_t kStubSize = 8, kStubsPerPage = kPage / kStubSize, kMaxStubs = kStubsPerPage * 4;

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

bool starts_with(StringView text, const char* prefix) {
  uint64_t n = 0;
  while (prefix[n]) ++n;
  if (text.size() < n) return false;
  for (uint64_t i = 0; i < n; ++i) if (lower(text[i]) != prefix[i]) return false;
  return true;
}

TCOS_DEFINE_API_SET_HOST(api_set_host_of, char)

}  // namespace

const char* api_set_host(StringView file_name) { return api_set_host_of(file_name.data(), file_name.size()); }

bool plain_library_name(StringView name, String* out) {
  out->clear();
  const uint64_t slash = name.rfind('\\'), slash2 = name.rfind('/');      // a library named with a path is known by its file name
  if (slash != StringView::npos) name = name.without_prefix(slash + 1);
  if (slash2 != StringView::npos && name.rfind('/') != StringView::npos) name = name.without_prefix(name.rfind('/') + 1);
  if (name.empty() || name.size() > 100) return false;
  for (char c : name) if (!out->push_back(lower(c))) [[unlikely]] return false;
  return out->view().rfind('.') != StringView::npos || out->append(".dll");
}

bool is_versioned_runtime(StringView plain_name) {
  return (starts_with(plain_name, "msvcr") || starts_with(plain_name, "msvcp") || starts_with(plain_name, "vcruntime")) && !plain_name.equals("msvcrt.dll");
}

bool canonical_library_name(StringView name, String* out) {
  if (!plain_library_name(name, out)) return false;
  const StringView text = out->view();
  if (const char* host = api_set_host(text)) return out->assign(host);
  // Libraries with other extensions than .dll: here they are DLLs like the others (the print spooler's winspool.drv is winspool.dll).
  if (text.equals("winspool.drv")) return out->assign("winspool.dll");
  if (text.equals("bthprops.cpl")) return out->assign("bthprops.dll");
  if (text.equals("wsock32.dll") || text.equals("winsock.dll")) return out->assign("ws2_32.dll");
  // Every version of XInput is the one library (xinput1_4.dll exports the older ones' names and ordinals too).
  if (starts_with(text, "xinput1_") || text.equals("xinput9_1_0.dll") || text.equals("xinputuap.dll")) return out->assign("xinput1_4.dll");
  // msvcrt.dll is Windows' msvcrt.dll, and the C and C++ runtimes of Visual C++ 2005 and 2008 are libraries of their own: all are built from Wine's
  // (src/Windows/msvcr90, src/Windows/msvcp90), since programs look into their structures (threadlocinfo, FILE, the C++ exception records), whose
  // layouts are theirs. The other C runtimes are one library here, ucrtbase.dll (the Universal CRT, src/Windows/ucrtbase), which also exports the
  // classic msvcrt names that the other versioned runtimes have.
  if (text.equals("msvcrt.dll") || text.equals("msvcp80.dll") || text.equals("msvcp90.dll") || text.equals("msvcr80.dll") || text.equals("msvcr90.dll"))
    return true;
  if (text.equals("ucrtbased.dll") || text.equals("crtdll.dll") || starts_with(text, "msvcr") || starts_with(text, "vcruntime") ||
      starts_with(text, "msvcp"))
    return out->assign(kFoldedRuntime);
  return true;
}

namespace {
bool equals_ignore_case(StringView a, StringView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i) if (lower(a[i]) != lower(b[i])) return false;
  return true;
}
}  // namespace

bool is_system_library_path(StringView os_path) {
  const StringView folders[2] = {StringView("/windows/windows/system32/"), StringView("/windows/windows/syswow64/")};
  for (StringView folder : folders) {
    if (os_path.size() <= folder.size() || !equals_ignore_case(os_path.first(folder.size()), folder)) continue;
    const StringView rest = os_path.without_prefix(folder.size());
    if (!rest.contains('/')) return true;      // (directly in it, not in a folder below)
  }
  return false;
}

bool windows_directory_of_library(StringView os_path, String* out) {
  out->clear();
  // (System32 is the folder an empty one means; a 32-bit program's libraries of SysWOW64 are said to be there, as Windows' GetModuleFileName says)
  if (is_system_library_path(os_path)) return !equals_ignore_case(os_path.substr(17, 9), "SysWOW64/") || out->assign("C:\\Windows\\SysWOW64\\");
  const uint64_t slash = os_path.rfind('/');
  // The Windows world is the OS folder /Windows, drive C; a file elsewhere has no Windows folder.
  if (slash == StringView::npos || os_path.size() < 9 || !equals_ignore_case(os_path.first(9), "/Windows/")) return true;
  if (!out->assign("C:\\")) [[unlikely]] return false;
  for (char ch : os_path.substr(9, slash + 1 - 9)) if (!out->push_back(ch == '/' ? '\\' : ch)) [[unlikely]] return false;
  return true;
}

bool is_internal_layer(StringView importer, StringView imported) {
  return tcos_is_internal_layer(importer.data(), importer.size(), imported.data(), imported.size()) != 0;
}

struct FileLibraryProvider::Entry {
  Entry(allocators::IAllocator& allocator, StringView p) : path(allocator), bytes(allocator) { path.assign(p); }
  String path;           // the file in the OS file system: one entry for each file, whatever it was looked for as
  ByteBuffer bytes;
  Entry* next = nullptr;
};

FileLibraryProvider::FileLibraryProvider(allocators::IAllocator& allocator, filesystem::IFileSystem* files)
    : allocator_(allocator), files_(files), directories_(allocator), redirects_(allocator) {}

namespace {
bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// The value of the attribute `key` of the start tag `tag` ("<file name='x.dll' hash='...'/"), or false. Values in ' or " quotes.
bool tag_attribute(StringView tag, StringView key, StringView* value) {
  uint64_t i = 1;
  while (i < tag.size() && !is_space(tag[i]) && tag[i] != '/' && tag[i] != '>') ++i;      // (the element's name)
  while (i < tag.size()) {
    while (i < tag.size() && (is_space(tag[i]) || tag[i] == '/')) ++i;
    const uint64_t name_at = i;
    while (i < tag.size() && !is_space(tag[i]) && tag[i] != '=' && tag[i] != '/' && tag[i] != '>') ++i;
    const StringView name = tag.substr(name_at, i - name_at);
    while (i < tag.size() && is_space(tag[i])) ++i;
    if (i >= tag.size() || tag[i] != '=') return false;
    ++i;
    while (i < tag.size() && is_space(tag[i])) ++i;
    if (i >= tag.size() || (tag[i] != '\'' && tag[i] != '"')) return false;
    const char quote = tag[i++];
    const uint64_t end = tag.find(quote, i);
    if (end == StringView::npos) return false;
    if (name.equals(key)) {
      *value = tag.substr(i, end - i);
      return true;
    }
    i = end + 1;
  }
  return false;
}

// The start tags of the element `element` ("<file"), each up to its '>', after `from` and before `end`.
template <typename Each>
bool for_each_tag(StringView xml, StringView element, uint64_t from, uint64_t end, Each each) {
  for (uint64_t at = xml.find(element, from); at != StringView::npos && at < end; at = xml.find(element, at + 1)) {
    const uint64_t after = at + element.size();
    if (after >= xml.size() || !(is_space(xml[after]) || xml[after] == '/' || xml[after] == '>')) continue;      // ("<fileX")
    const uint64_t close = xml.find('>', after);
    if (close == StringView::npos || close >= end) return true;
    if (!each(xml.substr(at, close - at))) return false;
  }
  return true;
}

bool plain_name(StringView name) {
  return !name.empty() && name.size() <= 255 && !name.contains('/') && !name.contains('\\') && !name.contains(':') && !name.equals(".") && !name.equals("..");
}

bool add_name(StringView name, List<String>* names, allocators::IAllocator& allocator) {
  if (!plain_name(name)) return true;
  for (const String& have : names->view()) if (have.view().equals_ignore_case(name)) return true;
  String copy(allocator);
  return copy.assign(name) && names->push_back(static_cast<String&&>(copy));
}
}  // namespace

bool manifest_private_assemblies(StringView xml, allocators::IAllocator& allocator, List<String>* names) {
  for (uint64_t at = xml.find("<dependentAssembly"); at != StringView::npos; at = xml.find("<dependentAssembly", at + 1)) {
    uint64_t end = xml.find("</dependentAssembly", at);
    if (end == StringView::npos) end = xml.size();
    bool ok = true;
    if (!for_each_tag(xml, "<assemblyIdentity", at, end, [&](StringView tag) {
          StringView name, token, type;
          if (!tag_attribute(tag, "name", &name) || tag_attribute(tag, "publicKeyToken", &token)) return true;      // (a shared assembly: not a folder of the program's)
          if (tag_attribute(tag, "type", &type) && !type.equals_ignore_case("win32")) return true;
          ok = add_name(name, names, allocator);
          return ok;
        }))
      return false;
    if (!ok) return false;
  }
  return true;
}

bool manifest_files(StringView xml, allocators::IAllocator& allocator, List<String>* names) {
  return for_each_tag(xml, "<file", 0, xml.size(), [&](StringView tag) {
    StringView name;
    return !tag_attribute(tag, "name", &name) || add_name(name, names, allocator);
  });
}

namespace {
// "major.minor.build.revision" (1 to 4 decimal parts, each at most 65535; the missing ones 0), or false.
bool parse_assembly_version(StringView text, uint16_t version[4]) {
  uint32_t parts[4] = {};
  uint32_t count = 0;
  uint64_t i = 0;
  while (true) {
    if (count == 4 || i >= text.size() || uint32_t(text[i] - '0') >= 10) return false;
    uint32_t value = 0;
    for (; i < text.size() && uint32_t(text[i] - '0') < 10; ++i) {
      value = value * 10 + uint32_t(text[i] - '0');
      if (value > 0xFFFF) return false;
    }
    parts[count++] = value;
    if (i == text.size()) break;
    if (text[i] != '.') return false;
    ++i;
  }
  for (uint32_t k = 0; k < 4; ++k) version[k] = static_cast<uint16_t>(parts[k]);
  return true;
}

// "text_" at the front of *rest, any case: skipped.
bool take_part(StringView* rest, StringView text) {
  if (rest->size() <= text.size() || (*rest)[text.size()] != '_' || !rest->first(text.size()).equals_ignore_case(text)) return false;
  *rest = rest->without_prefix(text.size() + 1);
  return true;
}

// Whether version a is newer than b (build, then revision; major.minor are equal where this is asked).
bool newer_build(const uint16_t a[4], const uint16_t b[4]) { return a[2] > b[2] || (a[2] == b[2] && a[3] > b[3]); }
}  // namespace

bool manifest_shared_assemblies(StringView xml, List<SharedAssembly>* out) {
  for (uint64_t at = xml.find("<dependentAssembly"); at != StringView::npos; at = xml.find("<dependentAssembly", at + 1)) {
    uint64_t end = xml.find("</dependentAssembly", at);
    if (end == StringView::npos) end = xml.size();
    bool ok = true;
    if (!for_each_tag(xml, "<assemblyIdentity", at, end, [&](StringView tag) {
          SharedAssembly a;
          StringView type, version;
          if (!tag_attribute(tag, "name", &a.name) || !tag_attribute(tag, "publicKeyToken", &a.token) || a.name.empty() || a.token.empty()) return true;
          if (tag_attribute(tag, "type", &type) && !type.equals_ignore_case("win32")) return true;
          if (tag_attribute(tag, "version", &version)) {
            if (!parse_assembly_version(version, a.version)) return true;      // (a malformed identity: Windows refuses it; nothing to find)
            a.has_version = true;
          }
          (void)tag_attribute(tag, "processorArchitecture", &a.architecture);
          (void)tag_attribute(tag, "language", &a.language);
          ok = out->push_back(a);
          return ok;
        }))
      return false;
    if (!ok) [[unlikely]] return false;
  }
  return true;
}

bool store_manifest_matches(StringView file_name, const SharedAssembly& want, StringView architecture, uint16_t version[4]) {
  constexpr uint64_t kExtension = 9;      // ".manifest"
  if (file_name.size() <= kExtension || !file_name.without_prefix(file_name.size() - kExtension).equals_ignore_case(".manifest")) return false;
  StringView rest = file_name.first(file_name.size() - kExtension);
  const StringView arch = want.architecture.empty() || want.architecture.equals("*") ? architecture : want.architecture;
  const StringView language = want.language.empty() || want.language.equals("*") ? StringView("none") : want.language;
  if (!take_part(&rest, arch) || !take_part(&rest, want.name) || !take_part(&rest, want.token)) return false;
  const uint64_t underscore = rest.find('_');
  if (underscore == StringView::npos || !parse_assembly_version(rest.first(underscore), version)) return false;
  rest = rest.without_prefix(underscore + 1);
  if (!take_part(&rest, language) || rest.empty()) return false;      // (and the hash, which is not looked at)
  if (version[0] != want.version[0] || version[1] != want.version[1]) return false;
  return !want.has_version || !newer_build(want.version, version);
}

bool FileLibraryProvider::read_text(StringView path, uint64_t limit, String* out) {
  UniquePointer<filesystem::IFile> file;
  if (!files_ || files_->open_file(path, filesystem::OpenMode::Read, &file) != filesystem::Status::Ok) return false;
  const uint64_t size = file->size();
  if (size == 0 || size > limit) return false;
  ByteBuffer bytes(allocator_);
  if (!bytes.put_zeros(size)) [[unlikely]] return false;
  for (uint64_t done = 0; done < size;) {
    uint64_t got = 0;
    if (file->read(done, bytes.writable_view().subview(done), &got) != filesystem::Status::Ok || got == 0) return false;
    done += got;
  }
  return out->assign(StringView(bytes.view()));
}

bool FileLibraryProvider::add_redirects(StringView manifest_text, StringView directory, bool wow) {
  List<String> files(allocator_);
  if (!manifest_files(manifest_text, allocator_, &files)) [[unlikely]] return false;
  kernel::ScopedMutex hold(lock_);
  for (const String& name : files.view()) {
    Redirect redirect(allocator_);
    if (!redirect.name.assign(name.view()) || !redirect.directory.assign(directory)) [[unlikely]] return false;
    for (uint64_t i = 0; i < redirect.name.size(); ++i) redirect.name.set(i, lower(redirect.name[i]));
    redirect.wow = wow;
    bool have = false;
    for (const Redirect& r : redirects_.view()) have = have || (r.wow == wow && r.name.view().equals(redirect.name.view()));
    if (!have && !redirects_.push_back(static_cast<Redirect&&>(redirect))) [[unlikely]] return false;
  }
  return true;
}

// The newest assembly of the store that meets `want` (store_manifest_matches): its manifest's files, in WinSxS/<manifest name>/.
bool FileLibraryProvider::add_store_assembly(const SharedAssembly& want, bool wow) {
  const StringView architecture = wow ? StringView("x86") : StringView("amd64");
  if (!want.architecture.empty() && !want.architecture.equals("*") && !want.architecture.equals_ignore_case(architecture)) return true;      // (not of this program's kind)
  UniquePointer<filesystem::IDirectory> listing;
  if (!files_ || files_->open_directory(filesystem::layout::kWindowsWinSxSManifests, &listing) != filesystem::Status::Ok) return true;
  String best(allocator_);
  uint16_t best_version[4] = {};
  bool found = false;
  filesystem::DirectoryEntry entry;
  while (listing->next(&entry) == filesystem::Status::Ok) {
    uint16_t version[4];
    if (entry.type != filesystem::NodeType::File || !store_manifest_matches(entry.name.view(), want, architecture, version)) continue;
    if (found && !newer_build(version, best_version)) continue;
    if (!best.assign(entry.name.view())) [[unlikely]] return false;
    for (uint32_t k = 0; k < 4; ++k) best_version[k] = version[k];
    found = true;
  }
  if (!found) return true;      // (the store does not have it: the program finds the library where it would without the manifest)
  constexpr uint64_t kMaxManifestBytes = 1u << 20;
  String manifest_path(allocator_), directory(allocator_), text(allocator_);
  const StringView assembly = best.view().first(best.size() - 9);      // (without ".manifest")
  if (!manifest_path.assign(filesystem::layout::kWindowsWinSxSManifests) || !manifest_path.push_back('/') || !manifest_path.append(best.view())) [[unlikely]] return false;
  if (!directory.assign(filesystem::layout::kWindowsWinSxS) || !directory.push_back('/') || !directory.append(assembly) || !directory.push_back('/')) [[unlikely]] return false;
  if (!read_text(manifest_path.view(), kMaxManifestBytes, &text)) return true;
  return add_redirects(text.view(), directory.view(), wow);
}

bool FileLibraryProvider::add_program(StringView path, ConstByteView image) {
  const uint64_t slash = path.rfind('/');
  if (slash == StringView::npos || slash == 0) return true;
  const StringView folder = path.first(slash);
  if (!add_directory(folder)) return false;
  exe::PeFile pe(allocator_);
  ConstByteView manifest;
  if (!pe.parse(image) || !pe.find_resource(image, 24, 1, &manifest)) return true;      // RT_MANIFEST, CREATEPROCESS_MANIFEST_RESOURCE_ID
  List<String> assemblies(allocator_);
  if (!manifest_private_assemblies(StringView(manifest), allocator_, &assemblies)) return false;
  constexpr uint64_t kMaxManifestBytes = 1u << 20;
  for (const String& assembly : assemblies.view()) {
    // Windows looks for "<assembly>.manifest" next to the program, then in the folder "<assembly>"; the DLLs are next to the manifest found.
    String directory(allocator_), manifest_path(allocator_), text(allocator_);
    bool found = false;
    for (int place = 0; place < 2 && !found; ++place) {
      if (!directory.assign(folder) || !directory.push_back('/')) [[unlikely]] return false;
      if (place == 1 && (!directory.append(assembly.view()) || !directory.push_back('/'))) [[unlikely]] return false;
      if (!manifest_path.assign(directory.view()) || !manifest_path.append(assembly.view()) || !manifest_path.append(".manifest")) [[unlikely]] return false;
      found = read_text(manifest_path.view(), kMaxManifestBytes, &text);
    }
    if (found && !add_redirects(text.view(), directory.view(), false)) [[unlikely]] return false;
  }
  // The shared assemblies (the Visual C++ runtimes): from the store, for a program of the store assembly's architecture, as Windows binds the imports of
  // a program whose manifest names Microsoft.VC90.CRT to WinSxS\x86_microsoft.vc90.crt_...\msvcr90.dll and never to a copy elsewhere.
  List<SharedAssembly> shared(allocator_);
  if (!manifest_shared_assemblies(StringView(manifest), &shared)) [[unlikely]] return false;
  const bool wow = pe.machine() == exe::kPeMachineI386;
  for (const SharedAssembly& want : shared.view()) {
    if (!add_store_assembly(want, wow)) [[unlikely]] return false;
  }
  return true;
}

FileLibraryProvider::~FileLibraryProvider() {
  while (entries_) {
    Entry* next = entries_->next;
    entries_->~Entry();
    allocator_.deallocate(entries_);
    entries_ = next;
  }
}

bool FileLibraryProvider::add_directory(StringView directory) {
  String copy(allocator_);
  if (directory.empty() || !copy.assign(directory)) return false;
  if (copy.view()[copy.size() - 1] != '/' && !copy.push_back('/')) [[unlikely]] return false;
  kernel::ScopedMutex hold(lock_);
  for (const String& have : directories_.view()) if (have.view().equals(copy.view())) return true;
  return directories_.push_back(static_cast<String&&>(copy));
}

bool FileLibraryProvider::find(StringView canonical_name, ConstByteView* image) {
  String path(allocator_);
  return locate(canonical_name, false, LibrarySearch::Normal, image, &path);
}

bool FileLibraryProvider::find_32bit(StringView canonical_name, ConstByteView* image) {
  String path(allocator_);
  return locate(canonical_name, true, LibrarySearch::Normal, image, &path);
}

// Windows' order: a DLL of an assembly the program's manifest names (private ones for 64-bit programs; the store's for programs of their architecture), the program's own folders, then System32 (SysWOW64 for a 32-bit
// program: the libraries a 32-bit program brought in its folder are of its kind). Each file is read once and kept by its path.
bool FileLibraryProvider::locate(StringView canonical_name, bool wow, LibrarySearch where, ConstByteView* image, String* os_path) {
  kernel::ScopedMutex hold(lock_);
  if (!files_ || canonical_name.empty() || canonical_name.contains('/') || canonical_name.contains('\\')) return false;      // a plain file name only
  if (where == LibrarySearch::Normal) {
    for (const Redirect& r : redirects_.view()) {
      if (r.wow == wow && r.name.view().equals(canonical_name) && os_path->assign(r.directory.view()) && os_path->append(canonical_name) && load(os_path->view(), image)) return true;
    }
    for (const String& directory : directories_.view()) {
      if (os_path->assign(directory.view()) && os_path->append(canonical_name) && load(os_path->view(), image)) return true;
    }
  }
  return os_path->assign(wow ? "/Windows/Windows/SysWOW64/" : "/Windows/Windows/System32/") && os_path->append(canonical_name) && load(os_path->view(), image);
}

bool FileLibraryProvider::has_own_copy(StringView file_name, bool wow) {
  (void)wow;      // (a program's folder holds the libraries of its own kind)
  kernel::ScopedMutex hold(lock_);
  if (!files_ || file_name.empty() || file_name.contains('/') || file_name.contains('\\')) return false;
  String path(allocator_);
  for (const String& directory : directories_.view()) {
    const StringView d = directory.view();
    if (d.equals("/Windows/Windows/System32/") || d.equals("/Windows/Windows/SysWOW64/")) continue;      // (the system's are not the program's)
    filesystem::DirectoryEntry entry;
    if (path.assign(d) && path.append(file_name) && files_->stat(path.view(), &entry) == filesystem::Status::Ok && entry.type == filesystem::NodeType::File) return true;
  }
  return false;
}

bool FileLibraryProvider::load(StringView path, ConstByteView* image) {
  for (Entry* e = entries_; e; e = e->next) {
    if (e->path.view().equals(path)) {
      *image = e->bytes.view();
      return true;
    }
  }
  UniquePointer<filesystem::IFile> file;
  if (files_->open_file(path, filesystem::OpenMode::Read, &file) != filesystem::Status::Ok) return false;
  const uint64_t size = file->size();
  if (size == 0 || size > kMaxLibraryBytes) return false;
  void* memory = allocator_.allocate(sizeof(Entry));
  if (!memory) [[unlikely]] return false;
  Entry* entry = new (memory) Entry(allocator_, path);
  if (entry->path.size() != path.size() || !entry->bytes.put_zeros(size)) { entry->~Entry(); allocator_.deallocate(entry); return false; }
  ByteView bytes = entry->bytes.writable_view();
  for (uint64_t done = 0; done < size;) {
    uint64_t got = 0;
    if (file->read(done, bytes.subview(done, size - done < (4u << 20) ? size - done : (4u << 20)), &got) != filesystem::Status::Ok || got == 0) {
      entry->~Entry();
      allocator_.deallocate(entry);
      return false;
    }
    done += got;
  }
  entry->next = entries_;
  entries_ = entry;
  *image = entry->bytes.view();
  return true;
}

Module* ModuleSet::find_base(uint64_t base) const {
  for (const UniquePointer<Module>& m : modules_.view()) if (m->base == base) return m.get();
  return nullptr;
}

void ModuleSet::drop_from(AddressSpace& space, uint64_t first) {
  for (uint64_t i = order_.count(); i > 0; --i) {
    for (uint64_t k = first; k < modules_.count(); ++k) {
      if (order_[i - 1] == modules_[k].get()) { order_.remove_at(i - 1); break; }
    }
  }
  while (modules_.count() > first) {
    const Module& m = *modules_[modules_.count() - 1];
    space.unmap(m.base, m.size);
    modules_.remove_at(modules_.count() - 1);
  }
}

bool ModuleSet::owns_runtime(StringView plain_name) const {
  for (const String& own : own_runtimes_.view()) if (own.view().equals(plain_name)) return true;
  return false;
}

bool ModuleSet::library_name(StringView name, String* out) const {
  if (!canonical_library_name(name, out)) return false;
  if (own_runtimes_.count() == 0 || !out->view().equals(kFoldedRuntime)) return true;
  String plain(allocator_);
  if (!plain_library_name(name, &plain)) return false;
  return !owns_runtime(plain.view()) || out->assign(plain.view());
}

Module* ModuleSet::find(StringView canonical_name) const {
  for (const UniquePointer<Module>& m : modules_.view()) if (!m->doomed && !m->private_layer && m->name.view().equals(canonical_name)) return m.get();
  return nullptr;
}

Module* ModuleSet::find_file(StringView os_path) const {
  if (os_path.empty()) return nullptr;
  for (const UniquePointer<Module>& m : modules_.view()) if (!m->doomed && !m->main && equals_ignore_case(m->file.view(), os_path)) return m.get();
  return nullptr;
}

Module* ModuleSet::find_system(StringView canonical_name) const {
  for (const UniquePointer<Module>& m : modules_.view()) if (!m->doomed && m->system && m->name.view().equals(canonical_name)) return m.get();
  return nullptr;
}

Module* ModuleSet::import_target(const Module& importer, StringView canonical_name) const {
  if (importer.system && is_internal_layer(importer.name.view(), canonical_name)) return find_system(canonical_name);
  for (const Module::FoundAs& f : importer.found_as.view()) if (!f.module->doomed && f.name.view().equals(canonical_name)) return f.module;
  return find(canonical_name);
}

bool ModuleSet::describe_missing(uint64_t address, String* out) const {
  if (stub_base_ == 0 || address < stub_base_ || (address - stub_base_) / kStubSize >= missing_.count()) return false;
  return out->assign(missing_[(address - stub_base_) / kStubSize].view());
}

namespace {

struct Context {
  AddressSpace& space;
  allocators::IAllocator& allocator;
  ILibraryProvider& provider;
  ModuleSet& set;
  String* detail;
  uint64_t next_base = kDllHint;
  bool allow_program = false;      // the library asked for by name may be a program image (it is then only mapped)
  bool bind = true;      // false: only the library itself is mapped (no imports, no dependencies)
};

// An import of a versioned C runtime that the program brought (a file of that name in its own folders) makes that runtime the process's own: from then
// on the name is that file, not ucrtbase.dll. Decided once per name, the first time it is seen and before anything is bound to it; a name that was
// folded once stays folded (what was bound to ucrtbase.dll for it stays right). False if memory ran out.
bool note_own_runtime(Context& c, StringView imported) {
  String plain(c.allocator);
  if (!plain_library_name(imported, &plain) || !is_versioned_runtime(plain.view())) return true;
  if (c.set.owns_runtime(plain.view())) return true;
  for (const String& folded : c.set.folded_runtimes_.view()) if (folded.view().equals(plain.view())) return true;
  if (c.provider.has_own_copy(plain.view(), c.space.is_32bit())) return c.set.own_runtimes_.push_back(static_cast<String&&>(plain));
  return c.set.folded_runtimes_.push_back(static_cast<String&&>(plain));
}

}  // namespace

bool apply_relocations(AddressSpace& space, const exe::PeFile& pe, uint64_t base, uint64_t delta) {
  if (delta == 0) return true;
  if (!pe.relocations_ok()) return false;
  for (const exe::PeRelocation& r : pe.relocations().view()) {
    uint8_t raw[8];
    if (r.rva >= pe.size_of_image() || pe.size_of_image() - r.rva < (r.type == exe::kPeRelocationDir64 ? 8u : 4u)) return false;
    if (r.type == exe::kPeRelocationDir64) {
      if (!space.read_privileged(base + r.rva, ByteView(raw, 8))) [[unlikely]] return false;
      uint64_t v = 0;
      for (uint32_t i = 0; i < 8; ++i) v |= uint64_t{raw[i]} << (8 * i);
      v += delta;
      for (uint32_t i = 0; i < 8; ++i) raw[i] = static_cast<uint8_t>(v >> (8 * i));
      if (!space.write_privileged(base + r.rva, ConstByteView(raw, 8))) [[unlikely]] return false;
    } else {
      if (!space.read_privileged(base + r.rva, ByteView(raw, 4))) [[unlikely]] return false;
      uint32_t v = raw[0] | (uint32_t{raw[1]} << 8) | (uint32_t{raw[2]} << 16) | (uint32_t{raw[3]} << 24);
      v += static_cast<uint32_t>(delta);
      for (uint32_t i = 0; i < 4; ++i) raw[i] = static_cast<uint8_t>(v >> (8 * i));
      if (!space.write_privileged(base + r.rva, ConstByteView(raw, 4))) [[unlikely]] return false;
    }
  }
  return true;
}

void record_image_base(AddressSpace& space, uint64_t base) { record_image_base(space, base, base); }

void record_image_base(AddressSpace& space, uint64_t base, uint64_t image_base) {
  uint8_t raw[4];
  if (!space.read_privileged(base + 0x3C, ByteView(raw, 4))) return;
  const uint64_t nt = raw[0] | (uint64_t{raw[1]} << 8) | (uint64_t{raw[2]} << 16) | (uint64_t{raw[3]} << 24);
  uint8_t value[8];
  for (uint32_t i = 0; i < 8; ++i) value[i] = uint8_t(image_base >> (8 * i));
  // (the layout is the image's own - OptionalHeader.Magic - not the address space's: a 64-bit program may hold a view of a 32-bit image)
  uint8_t magic[2];
  if (nt > 0x10000000u || !space.read_privileged(base + nt + 24, ByteView(magic, 2))) return;
  if ((magic[0] | (magic[1] << 8)) == 0x10B) space.write_privileged(base + nt + 24 + 28, ConstByteView(value, 4));      // OptionalHeader.ImageBase of a PE32 image: 32 bits, after BaseOfData
  else space.write_privileged(base + nt + 24 + 24, ConstByteView(value, 8));                                            // OptionalHeader.ImageBase
}

// What Windows says about the pages of a mapped image: one allocation of type image, the headers read-only, each section with the protection its characteristics ask for (a
// writable one is copy-on-write: the first write gives that page a copy of its own).
void describe_image_pages(AddressSpace& space, const exe::PeFile& pe, uint64_t base) {
  PageAttributes attributes;
  attributes.type = PageAttributes::Image;
  attributes.allocation_protect = 0x80;      // PAGE_EXECUTE_WRITECOPY
  const uint64_t header_bytes = pe.size_of_headers() < pe.size_of_image() ? pe.size_of_headers() : pe.size_of_image();
  attributes.protect = 0x02;
  space.set_attributes(base, header_bytes, attributes);
  for (const exe::PeSection& section : pe.sections().view()) {
    const uint64_t span = section.virtual_size ? section.virtual_size : section.raw_size;
    if (span == 0) continue;
    const bool r = section.characteristics & exe::kPeSectionRead, w = section.characteristics & exe::kPeSectionWrite, x = section.characteristics & exe::kPeSectionExecute;
    attributes.protect = !(r || w || x) ? 0x01 : w ? (x ? 0x80 : 0x08) : x ? (r ? 0x20 : 0x10) : 0x02;
    const uint64_t at = base + section.virtual_address;
    space.set_attributes(at, span, attributes);
    space.protect(at, span, uint8_t(((r || w) ? kProtRead : 0) | (x ? kProtExecute : 0)));      // (a writable section is read-only until it is written to)
    space.join_allocation(at, span, base);
  }
  space.join_allocation(base, header_bytes, base);
}

namespace {

void say(Context& c, StringView a, StringView b = StringView()) {
  if (!c.detail || !c.detail->empty()) return;
  c.detail->assign(a);
  c.detail->append(b);
}

// Loads the library (if not loaded yet) and, first, the libraries it imports and forwards to.
// The load configuration of an image names a security cookie; one that still has the compiler's default (or none) gets a value of its own, written even into a read-only page.
void initialise_security_cookie(AddressSpace& space, const exe::PeFile& pe, uint64_t base) {
  static uint64_t counter = 0x9E3779B97F4A7C15ull;
  uint32_t rva = 0, size = 0;
  if (!pe.is_pe32_plus()) {      // a 32-bit image: the cookie's address is 32 bits at 0x3C, and so is the cookie
    if (!pe.directory(10, &rva, &size) || size < 0x40 || rva == 0) return;
    uint8_t raw[4];
    if (!space.read_privileged(base + rva + 0x3C, ByteView(raw, 4))) return;
    const uint64_t address = raw[0] | (uint64_t{raw[1]} << 8) | (uint64_t{raw[2]} << 16) | (uint64_t{raw[3]} << 24);
    if (address < base || address - base > pe.size_of_image() || pe.size_of_image() - (address - base) < 4) return;
    if (!space.read_privileged(address, ByteView(raw, 4))) return;
    const uint32_t current = raw[0] | (uint32_t{raw[1]} << 8) | (uint32_t{raw[2]} << 16) | (uint32_t{raw[3]} << 24);
    constexpr uint32_t kDefault32 = 0xBB40E64Eu;
    if (current != kDefault32 && current != 0) return;
    counter = counter * 6364136223846793005ull + 1442695040888963407ull + base;
    uint32_t value = static_cast<uint32_t>(counter >> 32) ^ static_cast<uint32_t>(base << 3);
    if (value == 0 || value == kDefault32) value = kDefault32 + 1;
    for (uint32_t i = 0; i < 4; ++i) raw[i] = uint8_t(value >> (8 * i));
    space.write_privileged(address, ConstByteView(raw, 4));
    return;
  }
  if (!pe.directory(10, &rva, &size) || size < 0x60 || rva == 0) return;      // IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG; the cookie is at 0x58
  uint8_t raw[8];
  if (!space.read_privileged(base + rva + 0x58, ByteView(raw, 8))) return;
  uint64_t address = 0;
  for (uint32_t i = 0; i < 8; ++i) address |= uint64_t{raw[i]} << (8 * i);
  if (address < base || address - base > pe.size_of_image() || pe.size_of_image() - (address - base) < 8) return;
  if (!space.read_privileged(address, ByteView(raw, 8))) return;
  uint64_t current = 0;
  for (uint32_t i = 0; i < 8; ++i) current |= uint64_t{raw[i]} << (8 * i);
  constexpr uint64_t kDefault = 0x00002B992DDFA232ull;
  if (current != kDefault && current != 0) return;
  counter = counter * 6364136223846793005ull + 1442695040888963407ull + base;
  uint64_t value = (counter ^ (counter >> 29) ^ (base << 17)) & 0x0000FFFFFFFFFFFFull;
  if (value == 0 || value == kDefault) value = kDefault + 1;
  for (uint32_t i = 0; i < 8; ++i) raw[i] = uint8_t(value >> (8 * i));
  space.write_privileged(address, ConstByteView(raw, 8));
}

// `dependency`, what `name` was found as for `importer`: kept when it is a library of another name (Module::found_as). False if memory ran out.
bool note_found_as(allocators::IAllocator& allocator, Module& importer, StringView name, Module* dependency) {
  if (!dependency || dependency->name.view().equals(name)) return true;
  for (const Module::FoundAs& f : importer.found_as.view()) if (f.name.view().equals(name)) return true;
  Module::FoundAs found(allocator);
  found.module = dependency;
  return found.name.assign(name) && importer.found_as.push_back(static_cast<Module::FoundAs&&>(found));
}

// `importer` is the library whose import (or forwarder) names it, null for the program's and for the library a LoadLibrary asked for. `requested`: that library,
// which is loaded anew from the file the provider has for it (the caller looked for a loaded one).
LoadStatus ensure_loaded(Context& c, StringView canonical, const Module* importer, bool requested, uint32_t depth, Module** result) {
  // An internal layer of a System32 library is the System32 file of the library it is built on (Windows/tcos_dll_layering.h); anything else is looked for as
  // Windows does: a loaded library of that name, else the search.
  const bool layer = importer && importer->system && is_internal_layer(importer->name.view(), canonical);
  if (!requested) {
    if (Module* have = layer ? c.set.find_system(canonical) : c.set.find(canonical)) {
      *result = have;
      return LoadStatus::Ok;
    }
  }
  *result = nullptr;
  if (depth > kMaxDepth || c.set.count() >= kMaxModules) {
    say(c, "too many libraries: ", canonical);
    return LoadStatus::NeedsLibraries;
  }
  ConstByteView file;
  String path(c.allocator);
  const bool wow = c.space.is_32bit();      // a 32-bit program: its libraries are 32-bit ones
  if (!c.provider.locate(canonical, wow, layer ? LibrarySearch::SystemOnly : LibrarySearch::Normal, &file, &path)) return LoadStatus::Ok;      // not available: its imports become stubs
  if (!requested) {
    if (Module* same = c.set.find_file(path.view())) {      // that file is loaded (as a private layer, which it is no longer when found by the search)
      if (!layer) same->private_layer = false;
      *result = same;
      return LoadStatus::Ok;
    }
  }
  UniquePointer<Module> module = UniquePointer<Module>::make(c.allocator, c.allocator);
  if (!module || !module->name.assign(canonical) || !module->file.assign(path.view()) || !windows_directory_of_library(path.view(), &module->directory)) [[unlikely]] return LoadStatus::OutOfMemory;
  module->system = is_system_library_path(path.view());
  module->private_layer = layer;
  const bool parsed_ok = module->owned.parse(file);
  const bool data_only_32bit = parsed_ok && !module->owned.is_pe32_plus() && module->owned.machine() == 0x14C && !pe_image_contains_code(module->owned);
  const bool right_kind = parsed_ok && (wow ? !module->owned.is_pe32_plus() && module->owned.machine() == exe::kPeMachineI386
                                            : module->owned.is_pe32_plus() && module->owned.machine() == exe::kPeMachineAmd64);
  if (!parsed_ok || !(right_kind || (data_only_32bit && !wow)) || (!module->owned.is_dll() && !(c.allow_program && depth == 1))) [[unlikely]] {
    say(c, canonical, wow ? " is not a 32-bit x86 DLL" : " is not a 64-bit x86 DLL");
    return LoadStatus::Malformed;
  }
  module->pe = &module->owned;
  const exe::PeFile& pe = module->owned;
  uint64_t size = 0;
  if (!AddressSpace::round_up(pe.size_of_image(), &size) || size == 0) [[unlikely]] return LoadStatus::Malformed;

  // The preferred base if nothing is there, else the next free place, with the relocations applied.
  uint64_t base = pe.image_base();
  LoadedImage image;
  bool relocate = false;
  if (base == 0 || base % 0x10000 != 0 || !c.space.find_free(size, base, &base) || base != pe.image_base()) {
    uint64_t at = 0, hint = c.next_base;
    if (c.space.is_32bit()) {      // (a 32-bit program's moved library from the top down, as Windows places them: the middle of its 2 GiB stays free)
      if (!c.space.find_free_windows32(size, true, &base)) [[unlikely]] { say(c, "no room for ", canonical); return LoadStatus::OutOfMemory; }
    } else {
      for (uint32_t attempt = 0;; ++attempt) {      // a free place that starts on a 64 KiB boundary (the holes between libraries do not)
        if (attempt >= 256 || !c.space.find_free(size, hint, &at)) [[unlikely]] { say(c, "no room for ", canonical); return LoadStatus::OutOfMemory; }
        base = (at + 0xFFFF) & ~uint64_t{0xFFFF};
        if (base == at) break;
        hint = base;
      }
      c.next_base = base + ((size + 0xFFFF) & ~uint64_t{0xFFFF});
    }
    relocate = true;
  }
  // A DLL linked with dynamic base (0x40) lists every address that has to change; one that lists none needs none. Without the flag, a missing list means it cannot move.
  if (relocate && (!pe.relocations_ok() || (pe.relocations().count() == 0 && !(pe.dll_characteristics() & 0x40)))) [[unlikely]] {
    say(c, canonical, " cannot be moved (it has no relocations)");
    return LoadStatus::Malformed;
  }
  // At a given base an image is the same in every process (the processes of one program load their libraries alike, moved ones included): its pages are shared
  // (ImageCache, with the relocations for that base applied once), and only the ones written get copies of their own.
  bool shared = false;
  if (pe.entry_rva() < size) {
    if (ImageCache* cache = image_cache()) {
      if (ImageCache::Image* cached = cache->acquire(pe, file, base)) {
        shared = ImageCache::map(*cached, c.space);
        cached->release();      // (the mappings hold it now)
      }
    }
  }
  if (shared) {
    image.base = base;
    image.end = base + size;
    image.entry = pe.entry_rva() ? base + pe.entry_rva() : 0;
  } else if (const LoadStatus status = map_pe_image(pe, file, c.space, base, false, &image); status != LoadStatus::Ok) [[unlikely]] {
    say(c, canonical, " could not be mapped");
    return status;
  }
  LoadStatus status = LoadStatus::Ok;
  if (!shared && !apply_relocations(c.space, pe, base, base - pe.image_base())) [[unlikely]] {      // (a shared image was relocated when it was made)
    say(c, canonical, " has damaged relocations");
    return LoadStatus::Malformed;
  }
  initialise_security_cookie(c.space, pe, base);
  if (!shared && relocate && (pe.dll_characteristics() & 0x40)) record_image_base(c.space, base);
  describe_image_pages(c.space, pe, base);
  module->base = base;
  module->size = size;
  module->no_bind = !c.bind || !pe.is_dll() || !right_kind;      // (a program image loaded as a library is only mapped)
  module->entry = pe.is_dll() ? image.entry : 0;
  Module* raw = module.get();
  if (!c.set.modules_.push_back(static_cast<UniquePointer<Module>&&>(module))) [[unlikely]] return LoadStatus::OutOfMemory;
  *result = raw;

  if (raw->no_bind) return LoadStatus::Ok;
  // Its own dependencies: imported libraries, and the libraries its forwarded exports name.
  String name(c.allocator);
  for (const exe::PeImport& imp : raw->pe->imports().view()) {
    if (!note_own_runtime(c, imp.dll.view())) [[unlikely]] return LoadStatus::OutOfMemory;
    if (!c.set.library_name(imp.dll.view(), &name)) continue;
    Module* dependency = nullptr;
    status = ensure_loaded(c, name.view(), raw, false, depth + 1, &dependency);
    if (status != LoadStatus::Ok) [[unlikely]] return status;
    if (!note_found_as(c.allocator, *raw, name.view(), dependency)) [[unlikely]] return LoadStatus::OutOfMemory;
  }
  for (const exe::PeExport& e : raw->pe->exports().view()) {
    if (e.forwarder.empty()) continue;
    const uint64_t dot = e.forwarder.view().find('.');
    if (dot == StringView::npos || !note_own_runtime(c, e.forwarder.view().first(dot)) || !c.set.library_name(e.forwarder.view().first(dot), &name)) continue;
    Module* dependency = nullptr;
    status = ensure_loaded(c, name.view(), raw, false, depth + 1, &dependency);
    if (status != LoadStatus::Ok) [[unlikely]] return status;
    if (!note_found_as(c.allocator, *raw, name.view(), dependency)) [[unlikely]] return LoadStatus::OutOfMemory;
  }
  return LoadStatus::Ok;
}

// The address of an export, following forwarders ("NTDLL.RtlFoo", "NTDLL.#12"). 0 if there is none.
// `hops` (if given) gets, for each forwarder followed, the module with the forwarded export and then the module it was forwarded to.
uint64_t resolve_export(const ModuleSet& set, const Module& module, StringView name, bool by_ordinal, uint32_t ordinal, uint32_t depth, allocators::IAllocator& allocator,
                        List<Module*>* hops = nullptr) {
  if (depth > 8 || !module.pe) return 0;
  const exe::PeExport* e = by_ordinal ? module.pe->find_export_by_ordinal(ordinal) : module.pe->find_export(name);
  if (!e) return 0;
  if (e->forwarder.empty()) return module.base + e->rva;
  const StringView forward = e->forwarder.view();
  const uint64_t dot = forward.find('.');
  if (dot == StringView::npos) return 0;
  String library(allocator);
  if (!set.library_name(forward.first(dot), &library)) return 0;
  const Module* target = set.import_target(module, library.view());      // (by base name, as Windows does; an internal layer is the System32 file)
  if (!target || target == &module) return 0;
  const StringView function = forward.without_prefix(dot + 1);
  if (!function.empty() && function[0] == '#') {
    uint32_t number = 0;
    for (uint64_t i = 1; i < function.size(); ++i) {
      if (function[i] < '0' || function[i] > '9') return 0;
      number = number * 10 + static_cast<uint32_t>(function[i] - '0');
    }
    const uint64_t found = resolve_export(set, *target, StringView(), true, number, depth + 1, allocator, hops);
    if (found != 0 && hops) { hops->push_back(const_cast<Module*>(&module)); hops->push_back(const_cast<Module*>(target)); }
    return found;
  }
  const uint64_t found = resolve_export(set, *target, function, false, 0, depth + 1, allocator, hops);
  if (found != 0 && hops) { hops->push_back(const_cast<Module*>(&module)); hops->push_back(const_cast<Module*>(target)); }
  return found;
}

bool put_u64(AddressSpace& space, uint64_t address, uint64_t value) {
  uint8_t raw[8];
  for (uint32_t i = 0; i < 8; ++i) raw[i] = static_cast<uint8_t>(value >> (8 * i));
  return space.write_privileged(address, ConstByteView(raw, 8));
}

bool put_u32(AddressSpace& space, uint64_t address, uint64_t value) {
  if (value > 0xFFFFFFFFull) return false;
  uint8_t raw[4];
  for (uint32_t i = 0; i < 4; ++i) raw[i] = static_cast<uint8_t>(value >> (8 * i));
  return space.write_privileged(address, ConstByteView(raw, 4));
}

// Fills the import address table of one module.
LoadStatus bind_imports(Context& c, Module& module) {
  String library(c.allocator);
  for (const exe::PeImport& imp : module.pe->imports().view()) {
    uint64_t address = 0;
    if (c.set.library_name(imp.dll.view(), &library)) {
      if (Module* target = c.set.import_target(module, library.view())) {
        address = resolve_export(c.set, *target, imp.name.view(), imp.by_ordinal, imp.ordinal, 0, c.allocator);
        bool listed = target == &module;
        for (const Module* d : module.import_deps.view()) listed = listed || d == target;
        if (!listed && !module.import_deps.push_back(target)) [[unlikely]] return LoadStatus::OutOfMemory;
      }
    }
    if (address == 0) {
      // Nothing provides it: a stub that stops the program with a message, if (and only if) it is ever called.
      if (c.set.missing_.count() >= kMaxStubs) {
        say(c, "too many missing functions in ", module.name.view());
        return LoadStatus::NeedsLibraries;
      }
      if (c.set.stub_base_ == 0) {
        uint64_t at = 0;
        if (!c.space.find_free(kMaxStubs * kStubSize, kDllHint - (1ull << 32), &at) || !c.space.map(at, kMaxStubs * kStubSize, kProtRead | kProtExecute)) [[unlikely]] return LoadStatus::OutOfMemory;
        static const uint8_t kTrap[kStubSize] = {0x0F, 0x0B, 0x0F, 0x0B, 0x0F, 0x0B, 0x0F, 0x0B};      // ud2: the processor reports it as an invalid instruction at the stub
        for (uint64_t i = 0; i < kMaxStubs; ++i) c.space.write_privileged(at + i * kStubSize, ConstByteView(kTrap, kStubSize));
        c.set.stub_base_ = at;
      }
      String described(c.allocator);
      described.assign(imp.dll.view());
      described.push_back('!');
      if (imp.by_ordinal) {
        described.push_back('#');
        described.append_uint(imp.ordinal);
      } else {
        described.append(imp.name.view());
      }
      address = c.set.stub_base_ + c.set.missing_.count() * kStubSize;
      if (!c.set.missing_.push_back(static_cast<String&&>(described))) [[unlikely]] return LoadStatus::OutOfMemory;
    }
    // (a slot of the table is as wide as a pointer of the program)
    if (!(module.pe->is_pe32_plus() ? put_u64(c.space, module.base + imp.slot_rva, address) : put_u32(c.space, module.base + imp.slot_rva, address))) [[unlikely]] return LoadStatus::Malformed;
  }
  return LoadStatus::Ok;
}

// A library after the libraries it imports (depth-first, each once).
void order(Context& c, Module& module, uint32_t depth) {
  if (module.visit != 0 || depth > kMaxDepth) return;
  module.visit = 1;      // (also what ends a cycle)
  String name(c.allocator);
  for (const exe::PeImport& imp : module.pe->imports().view()) {
    if (!c.set.library_name(imp.dll.view(), &name)) continue;
    if (Module* dependency = c.set.import_target(module, name.view())) order(c, *dependency, depth + 1);
  }
  if (!module.main) c.set.order_.push_back(&module);
}

}  // namespace

namespace {
// The loaded libraries a module imports or forwards to.
void dependencies_of(const ModuleSet& set, const Module& module, allocators::IAllocator& allocator, List<Module*>* out) {
  (void)set; (void)allocator;
  for (Module* d : module.import_deps.view()) out->push_back(d);      // (what its imports were bound to when it was loaded)
  for (Module* d : module.forward_deps.view()) out->push_back(d);      // (a forwarded export is no dependency until it is resolved: see link_libraries)
}

void doom(const ModuleSet& set, allocators::IAllocator& allocator, Module& module, List<Module*>* out) {
  module.doomed = true;
  out->push_back(&module);
  List<Module*> dependencies(allocator);
  dependencies_of(set, module, allocator, &dependencies);
  for (Module* d : dependencies.view()) {
    if (d->pinned || d->doomed || d->refs == 0) continue;
    if (--d->refs == 0) doom(set, allocator, *d, out);
  }
}

// `start` was let go of and is still used: perhaps only by libraries it uses itself (shell32 and shcore forward exports to each other), which would keep each other
// loaded for ever. Dooms `start` and what goes with it if nothing outside that group uses it. (If memory runs out they stay loaded.)
void doom_unused_cycle(const ModuleSet& set, allocators::IAllocator& allocator, Module& start, List<Module*>* out) {
  List<Module*> group(allocator);      // `start` and everything it uses, directly or not
  auto enter = [&](Module* m) {
    if (m->pinned || m->main || m->doomed || m->in_group) return true;
    if (!group.push_back(m)) [[unlikely]] return false;
    m->in_group = true;
    m->outside_uses = m->refs;
    m->kept = false;
    return true;
  };
  bool complete = enter(&start);
  for (uint64_t i = 0; complete && i < group.count(); ++i) {
    List<Module*> dependencies(allocator);
    dependencies_of(set, *group[i], allocator, &dependencies);
    for (Module* d : dependencies.view()) complete = complete && enter(d);
  }
  if (complete) {
    for (Module* m : group.view()) {
      List<Module*> dependencies(allocator);
      dependencies_of(set, *m, allocator, &dependencies);
      for (Module* d : dependencies.view()) if (d->in_group && d->outside_uses > 0) --d->outside_uses;
    }
    for (Module* m : group.view()) m->kept = m->outside_uses > 0;
    for (bool more = true; more;) {      // what is used from outside stays, with everything it uses
      more = false;
      for (Module* m : group.view()) {
        if (!m->kept) continue;
        List<Module*> dependencies(allocator);
        dependencies_of(set, *m, allocator, &dependencies);
        for (Module* d : dependencies.view()) {
          if (!d->in_group || d->kept) continue;
          d->kept = true;
          more = true;
        }
      }
    }
  }
  if (complete && !start.kept) {
    // Told in the reverse of the order they started in, so that a library goes before the ones it uses; then those that have no place in that order.
    for (uint64_t k = set.init_count(); k > 0; --k) {
      for (Module* m : group.view()) if (m == &set.init_at(k - 1) && !m->kept && !m->doomed) doom(set, allocator, *m, out);
    }
    for (Module* m : group.view()) if (!m->kept && !m->doomed) doom(set, allocator, *m, out);
  }
  for (Module* m : group.view()) m->in_group = false;
}
}  // namespace

namespace {
bool add_forward_dependency(Module& from, Module& to) {
  if (&from == &to || from.pinned || to.pinned || from.doomed || to.doomed) return true;
  for (Module* d : from.forward_deps.view()) if (d == &to) return true;
  if (!from.forward_deps.push_back(&to)) [[unlikely]] return false;
  ++to.refs;
  return true;
}
}  // namespace

LoadStatus load_additional_library(AddressSpace& space, allocators::IAllocator& allocator, ILibraryProvider& provider, ModuleSet* set, StringView canonical_name, String* detail, bool bind) {
  Context c{space, allocator, provider, *set, detail};
  c.bind = bind;
  c.allow_program = true;
  const uint64_t first = set->count();
  const uint64_t init_first = set->init_count();
  (void)init_first;
  for (uint64_t i = 0; i < first; ++i) set->modules_[i]->visit = 1;      // (what was there is ordered already)
  Module* requested = nullptr;
  LoadStatus status = ensure_loaded(c, canonical_name, nullptr, true, 1, &requested);
  if (status == LoadStatus::Ok && !requested) { say(c, canonical_name, " was not found"); status = LoadStatus::NeedsLibraries; }
  for (uint64_t i = first; i < set->count() && status == LoadStatus::Ok; ++i) if (!set->modules_[i]->no_bind) status = bind_imports(c, *set->modules_[i]);
  if (status == LoadStatus::Ok) order(c, *requested, 0);
  if (status == LoadStatus::Ok) {      // the uses: one for the caller, one for each import of a new library
    ++requested->refs;
    String name(allocator);
    for (uint64_t i = first; i < set->count(); ++i) {
      Module& m = *set->modules_[i];
      for (Module* d : m.import_deps.view()) if (!d->pinned) ++d->refs;      // (its forward_deps are counted when they are added)
      if (m.no_bind) continue;
      // Resolving an import through a forwarder makes the libraries on the way dependencies of the one that forwards; a forwarder to a library that was loaded for it does too.
      for (const exe::PeImport& imp : m.pe->imports().view()) {
        if (!set->library_name(imp.dll.view(), &name)) continue;
        const Module* target = set->import_target(m, name.view());
        if (!target) continue;
        List<Module*> hops(allocator);
        if (resolve_export(*set, *target, imp.name.view(), imp.by_ordinal, imp.ordinal, 0, allocator, &hops) == 0) continue;
        for (uint64_t h = 0; h + 1 < hops.count(); h += 2) add_forward_dependency(*hops[h], *hops[h + 1]);
      }
      for (const exe::PeExport& e : m.pe->exports().view()) {
        if (e.forwarder.empty()) continue;
        const uint64_t dot = e.forwarder.view().find('.');
        if (dot == StringView::npos || !set->library_name(e.forwarder.view().first(dot), &name)) continue;
        Module* d = set->import_target(m, name.view());
        bool added_now = false;
        for (uint64_t k = first; d && k < set->count(); ++k) if (set->modules_[k].get() == d) added_now = true;
        if (d && added_now) add_forward_dependency(m, *d);
      }
    }
  }
  if (status != LoadStatus::Ok) set->drop_from(space, first);
  return status;
}

bool link_libraries(ModuleSet* set, uint64_t from, uint64_t to) {
  Module* a = set->find_base(from);
  Module* b = set->find_base(to);
  if (!a || !b) return false;
  return add_forward_dependency(*a, *b);
}

bool reference_library(ModuleSet* set, StringView canonical_name, uint64_t* base) {
  Module* m = set->find(canonical_name);
  if (!m || m->main) return false;
  if (!m->pinned) ++m->refs;
  *base = m->base;
  return true;
}

bool reference_library_file(ModuleSet* set, StringView os_path, uint64_t* base) {
  Module* m = set->find_file(os_path);
  if (!m) return false;
  m->private_layer = false;      // (the program asked for that file: from now on it is a library like the others)
  if (!m->pinned) ++m->refs;
  *base = m->base;
  return true;
}

bool reference_library_base(ModuleSet* set, uint64_t base) {
  Module* m = set->find_base(base);
  if (!m || m->main || m->doomed) return false;
  if (!m->pinned) ++m->refs;
  return true;
}

bool release_library(ModuleSet* set, allocators::IAllocator& allocator, uint64_t base, List<Module*>* out) {
  Module* m = set->find_base(base);
  if (!m || m->main || m->doomed) return false;
  if (m->pinned) return true;
  if (m->refs == 0) return false;
  if (--m->refs == 0) doom(*set, allocator, *m, out);
  else doom_unused_cycle(*set, allocator, *m, out);
  return true;
}

bool unload_library(AddressSpace& space, ModuleSet* set, uint64_t base) {
  for (uint64_t i = 0; i < set->modules_.count(); ++i) {
    Module& m = *set->modules_[i];
    if (m.base != base) continue;
    if (m.main) return false;
    for (uint64_t k = set->order_.count(); k > 0; --k) if (set->order_[k - 1] == &m) { set->order_.remove_at(k - 1); break; }
    space.unmap(m.base, m.size);
    set->modules_.remove_at(i);
    return true;
  }
  return false;
}

uint64_t ModuleSet::export_address(StringView module, StringView function) const {
  String name(allocator_);
  if (!library_name(module, &name)) return 0;
  const Module* m = find(name.view());
  return m ? resolve_export(*this, *m, function, false, 0, 0, allocator_) : 0;
}

LoadStatus load_windows_modules(AddressSpace& space, allocators::IAllocator& allocator, const exe::PeFile& program, ConstByteView program_file, StringView program_name,
                                ILibraryProvider& provider, ModuleSet* out, String* detail, bool bind_program) {
  (void)program_file;
  Context c{space, allocator, provider, *out, detail};
  UniquePointer<Module> main = UniquePointer<Module>::make(allocator, allocator);
  if (!main || !main->name.assign(program_name)) [[unlikely]] return LoadStatus::OutOfMemory;
  main->pe = &program;
  main->base = program.image_base();
  main->size = program.size_of_image();
  main->entry = program.image_base() + program.entry_rva();
  main->main = true;
  Module* main_raw = main.get();
  if (!out->modules_.push_back(static_cast<UniquePointer<Module>&&>(main))) [[unlikely]] return LoadStatus::OutOfMemory;

  // Phase 1: everything that is imported, directly or not.
  String name(allocator);
  for (const exe::PeImport& imp : program.imports().view()) {
    if (!note_own_runtime(c, imp.dll.view())) [[unlikely]] return LoadStatus::OutOfMemory;
    if (!out->library_name(imp.dll.view(), &name)) continue;
    Module* dependency = nullptr;
    const LoadStatus status = ensure_loaded(c, name.view(), main_raw, false, 1, &dependency);
    if (status != LoadStatus::Ok) [[unlikely]] return status;
    if (!note_found_as(allocator, *main_raw, name.view(), dependency)) [[unlikely]] return LoadStatus::OutOfMemory;
  }
  // Phase 2: bind.
  for (uint64_t i = bind_program ? 0 : 1; i < out->modules_.count(); ++i) {
    const LoadStatus status = bind_imports(c, *out->modules_[i]);
    if (status != LoadStatus::Ok) [[unlikely]] { main_raw->pe = nullptr; return status; }
  }
  // Phase 3: the order the DLLs start in.
  order(c, *main_raw, 0);
  for (UniquePointer<Module>& m : out->modules_.view()) m->pinned = true;      // (these stay as long as the process does)
  main_raw->pe = nullptr;      // (the program's headers belong to the caller and may go away)
  return LoadStatus::Ok;
}

namespace {
class NoLibraries final : public ILibraryProvider {
 public:
  bool find(StringView, ConstByteView*) override { return false; }
};
}  // namespace

LoadStatus bind_program_imports(AddressSpace& space, allocators::IAllocator& allocator, const exe::PeFile& program, ModuleSet* set) {
  if (set->modules_.count() == 0 || !set->modules_[0]->main) [[unlikely]] return LoadStatus::Malformed;
  NoLibraries none;
  String detail(allocator);
  Context c{space, allocator, none, *set, &detail};
  Module& main = *set->modules_[0];
  main.pe = &program;      // (the headers are the caller's, and only here)
  const LoadStatus status = bind_imports(c, main);
  main.pe = nullptr;
  return status;
}

}  // namespace process
