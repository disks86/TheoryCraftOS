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
#include "Process/ObjectPath.hpp"

namespace process::objpath {

namespace {

constexpr StringView kBaseNamed = "BaseNamedObjects";

bool all_digits(StringView s) {
  if (s.empty()) return false;
  for (char c : s) if (uint32_t(c - '0') >= 10) return false;
  return true;
}

// The places that are always there: directories, and links with their targets.
struct Builtin { const char* path; const char* target; bool device = false; };      // target null: a directory (or a device, an object of the I/O manager)
const Builtin kBuiltins[] = {
    {"\\", nullptr},
    {"\\BaseNamedObjects", nullptr},
    {"\\BaseNamedObjects\\Session", nullptr},
    {"\\BaseNamedObjects\\Local", "\\BaseNamedObjects"},
    {"\\BaseNamedObjects\\Global", "\\BaseNamedObjects"},
    {"\\Sessions", nullptr},
    {"\\Sessions\\1", nullptr},
    {"\\Sessions\\1\\BaseNamedObjects", nullptr},
    {"\\??", nullptr},
    {"\\??\\GLOBALROOT", ""},      // (its target is the empty string: the root of the namespace)
    {"\\DosDevices", "\\??"},
    {"\\??\\NUL", "\\Device\\Null"},      // the DOS device NUL
    {"\\Device", nullptr},
    {"\\Driver", nullptr},
    {"\\FileSystem", nullptr},
    {"\\KnownDlls", nullptr},
    {"\\ObjectTypes", nullptr},
    {"\\Callback", nullptr},
    {"\\Security", nullptr},
    {"\\Windows", nullptr},
    {"\\RPC Control", nullptr},
    {"\\NLS", nullptr},
    {"\\Device\\Null", nullptr, true},
    {"\\Device\\NamedPipe", nullptr, true},
    {"\\Device\\Mailslot", nullptr, true},
    {"\\Device\\HarddiskVolume1", nullptr, true},
};

// The built-in entry at a path (the spelling in the table is the right one; the last folder of `path` is put right if the search ignores case).
Found find_builtin(Path* path, bool case_insensitive, Entry* out) {
  const StringView wanted = path->format();
  for (const Builtin& b : kBuiltins) {
    const StringView name(b.path);
    if (!(case_insensitive ? name.equals_ignore_case(wanted) : name == wanted)) continue;
    out->reset();
    out->builtin = true;
    bool copied = true;
    if (b.device) { out->kind = EntryKind::Object; out->object_kind = kDeviceKind; }
    else if (b.target) { out->kind = EntryKind::Link; copied = out->text.assign(b.target); }
    else { out->kind = EntryKind::Directory; copied = out->text.assign(name); }
    if (!copied) [[unlikely]] return Found::NoMemory;
    if (case_insensitive && path->count() != 0) {      // (the spelling of the table is the one the names are kept in)
      const uint64_t at = name.rfind('\\');
      if (!path->replace_last(name.substr(at + 1))) [[unlikely]] return Found::NoMemory;
    }
    return Found::Yes;
  }
  return Found::No;
}

// What is at `path`: a place that is always there, or what the object manager has at its flat name (`flat` is scratch space).
Found find_entry(ILookup& lookup, Path* path, bool case_insensitive, Entry* out, String* flat) {
  out->reset();
  const Found builtin = find_builtin(path, case_insensitive, out);
  if (builtin != Found::No) return builtin;
  if (!path->to_flat(flat)) [[unlikely]] return Found::NoMemory;
  if (flat->empty()) return Found::No;
  return lookup.find(flat->view(), case_insensitive, out);
}

// What is left of `rest` (a path, or its tail starting at a backslash) after its first `count` folders.
StringView skip_folders(StringView rest, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t at = rest.find('\\', 1);
    rest = at == StringView::npos ? StringView() : rest.without_prefix(at);
  }
  return rest;
}

}  // namespace

uint64_t utf16_units(StringView text) {
  uint64_t units = 0;
  for (char c : text) {
    const uint8_t b = uint8_t(c);
    units += (b & 0xC0) != 0x80;      // every byte but a continuation byte starts a character
    units += b >= 0xF0;               // a four-byte sequence is a surrogate pair
  }
  return units;
}

void Entry::reset() {
  kind = EntryKind::None;
  builtin = false;
  object_kind = 0;
  text.clear();
  flat.clear();
}

bool Entry::assign(const Entry& other) {
  kind = other.kind;
  builtin = other.builtin;
  object_kind = other.object_kind;
  return text.assign(other.text.view()) && flat.assign(other.flat.view());
}

uint32_t Path::count() const {
  uint32_t n = 0;
  for (char c : text_.view()) n += c == '\\';
  return n;
}

StringView Path::part(uint32_t index) const {
  const StringView rest = skip_folders(text_.view(), index);
  if (rest.empty()) return StringView();
  const StringView folder = rest.without_prefix(1);
  const uint64_t at = folder.find('\\');
  return at == StringView::npos ? folder : folder.first(at);
}

bool Path::push(StringView part) {
  if (part.empty()) [[unlikely]] return false;
  return text_.push_back('\\') && text_.append(part);
}

bool Path::replace_last(StringView part) {
  if (text_.empty() || part.empty()) [[unlikely]] return false;
  text_.truncate(text_.view().rfind('\\'));
  return push(part);
}

bool Path::parse(StringView text) {
  text_.clear();
  if (!text.starts_with('\\')) return false;
  if (text.size() == 1) return true;      // the root
  StringView rest = text.without_prefix(1);
  while (true) {
    const uint64_t at = rest.find('\\');
    if (at == 0) return false;      // an empty folder
    if (at == StringView::npos) break;
    rest = rest.without_prefix(at + 1);
    if (rest.empty()) return false;      // (a trailing backslash)
  }
  return text_.assign(text);
}

bool Path::to_flat(String* out) const {
  out->clear();
  const uint32_t n = count();
  uint32_t first = 0;
  if (n == 0) return out->push_back('\\');
  if (part(0).equals_ignore_case(kBaseNamed)) {
    first = 1;
  } else if (n >= 3 && part(0).equals_ignore_case("Sessions") && all_digits(part(1)) && part(2).equals_ignore_case(kBaseNamed)) {
    if (!out->push_back(kSessionMark)) [[unlikely]] return false;
    first = 3;
  } else {
    return out->assign(text_.view());      // the whole path, with its leading backslash
  }
  return out->append(skip_folders(text_.view(), first).without_prefix(1));      // the folders after those, without the backslash in front of them
}

bool Path::apply_alias() {
  if (count() < 3 || !part(0).equals_ignore_case(kBaseNamed) || !part(1).equals_ignore_case("Session") || !all_digits(part(2))) return true;
  String rewritten(text_.allocator());
  if (!rewritten.assign("\\Sessions\\") || !rewritten.append(part(2)) || !rewritten.push_back('\\') || !rewritten.append(kBaseNamed) ||
      !rewritten.append(skip_folders(text_.view(), 3))) [[unlikely]]
    return false;
  text_ = static_cast<String&&>(rewritten);
  return true;
}

bool flat_to_path(StringView flat, Path* out) {
  if (!flat.empty() && flat[0] == '\\') return out->parse(flat);
  if (!out->parse("\\")) [[unlikely]] return false;
  StringView rest = flat;
  if (flat.starts_with(kSessionMark)) {
    rest = flat.without_prefix(1);
    if (!out->push("Sessions") || !out->push("1") || !out->push(kBaseNamed)) [[unlikely]] return false;
  } else if (!out->push(kBaseNamed)) [[unlikely]] {
    return false;
  }
  while (!rest.empty()) {
    const uint64_t at = rest.find('\\');
    if (!out->push(at == StringView::npos ? rest : rest.first(at))) [[unlikely]] return false;
    rest = at == StringView::npos ? StringView() : rest.without_prefix(at + 1);
  }
  return true;
}

void split_flat(StringView flat, StringView* directory, StringView* leaf) {
  const uint64_t at = flat.rfind('\\');
  if (flat.starts_with('\\')) {
    if (at == 0) { *directory = flat.first(1); *leaf = flat.without_prefix(1); }
    else { *directory = flat.first(at); *leaf = flat.without_prefix(at + 1); }
    return;
  }
  const uint64_t skip = flat.starts_with(kSessionMark) ? 1 : 0;
  if (at == StringView::npos) { *directory = flat.first(skip); *leaf = flat.without_prefix(skip); return; }
  *directory = flat.first(at);
  *leaf = flat.without_prefix(at + 1);
}

void resolve(ILookup& lookup, const ResolveRequest& rq, Resolved* r) {
  allocators::IAllocator& allocator = r->path.allocator();
  r->status = 0;
  r->entry.reset();
  r->is_root = false;
  r->path.clear();
  r->flat.clear();
  Path cur(allocator), next(allocator);
  Entry e(allocator);
  String flat(allocator);
  String buffers[2] = {String(allocator), String(allocator)};      // the text still to walk after a link was followed (two, so that the second link does not overwrite what is being read)
  uint32_t which = 0;
  StringView remaining;
  if (rq.has_root) {
    if (!cur.parse(rq.root_path)) { r->status = kStatusPathNotFound; return; }
    if (!rq.name_given) { r->status = kStatusNameInvalid; return; }
    if (rq.name.starts_with('\\')) { r->status = kStatusPathSyntaxBad; return; }
    remaining = rq.name;
    r->is_root = rq.name.empty();
  } else {
    if (!rq.name_given || !rq.name.starts_with('\\')) { r->status = kStatusPathSyntaxBad; return; }
    remaining = rq.name.without_prefix(1);
  }
  bool have_more = !remaining.empty(), finished = false;
  uint32_t follows = 0;
  while (have_more) {
    StringView token;
    const uint64_t at = remaining.find('\\');
    if (at == StringView::npos) { token = remaining; remaining = StringView(); have_more = false; }
    else { token = remaining.first(at); remaining = remaining.without_prefix(at + 1); }
    if (token.empty()) { r->status = kStatusNameInvalid; return; }
    const bool last = !have_more;
    if (!next.assign(cur) || !next.push(token) || !next.apply_alias()) [[unlikely]] { r->status = kStatusNoResources; return; }
    if (find_entry(lookup, &next, rq.case_insensitive, &e, &flat) == Found::NoMemory) [[unlikely]] { r->status = kStatusNoResources; return; }
    bool kept = true;
    switch (e.kind) {
      case EntryKind::None:
        if (!last) { r->status = kStatusPathNotFound; return; }
        kept = cur.assign(next) && r->entry.assign(e);
        finished = true;
        break;
      case EntryKind::Directory:
        kept = cur.assign(next) && (!last || r->entry.assign(e));
        finished = last;
        break;
      case EntryKind::Link: {
        if (last && rq.open_link) {
          kept = cur.assign(next) && r->entry.assign(e);
          finished = true;
          break;
        }
        if (++follows > 16) { r->status = kStatusPathNotFound; return; }
        const StringView target = e.text.view();
        if (!target.empty() && !target.starts_with('\\')) { r->status = kStatusPathNotFound; return; }
        // The name the walk goes on with (the target and what is left of the path) is a name like any other: no longer than an UNICODE_STRING allows.
        if (utf16_units(target) + 1 + utf16_units(remaining) > kMaxNameUnits) [[unlikely]] { r->status = kStatusNameTooLong; return; }
        String& buffer = buffers[which ^= 1];
        kept = buffer.assign(target.without_prefix(1));
        if (have_more) {      // (the rest of the path follows the target, even if it is only the backslash at its end)
          if (target.size() > 1) kept = kept && buffer.push_back('\\');
          kept = kept && buffer.append(remaining);
        }
        remaining = buffer.view();
        have_more = !remaining.empty();
        kept = kept && cur.parse("\\");
        break;
      }
      case EntryKind::Object:
        if (!last) { r->status = kStatusTypeMismatch; return; }
        kept = cur.assign(next) && r->entry.assign(e);
        finished = true;
        break;
    }
    if (!kept) [[unlikely]] { r->status = kStatusNoResources; return; }
    if (finished) break;
  }
  if (!finished && find_entry(lookup, &cur, rq.case_insensitive, &r->entry, &flat) == Found::NoMemory) [[unlikely]] { r->status = kStatusNoResources; return; }      // (no name, or a link to a directory)
  if (!r->path.assign(cur.format()) || !cur.to_flat(&r->flat)) [[unlikely]] { r->status = kStatusNoResources; return; }
  if (r->entry.kind != EntryKind::None && !r->entry.builtin && !r->entry.flat.empty()) {      // (found in another case: the name it has)
    if (!r->flat.assign(r->entry.flat.view())) [[unlikely]] { r->status = kStatusNoResources; return; }
  }
}

}  // namespace process::objpath
