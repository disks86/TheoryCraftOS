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

#include "Spreadsheet/OfficePackage.hpp"

#include "Utility/Move.hpp"

namespace spreadsheet {

using media::ZipReader;

bool read_relationships(allocators::IAllocator& allocator, ZipReader& zip, StringView source, List<Relationship>* out) {
  const uint64_t slash = source.rfind('/');
  const StringView folder = slash == StringView::npos ? StringView() : source.first(slash + 1);
  String name(allocator);
  if (!name.assign(folder) || !name.append("_rels/") || !name.append(source.substr(folder.size())) || !name.append(".rels")) [[unlikely]] return false;
  ByteBuffer part(allocator);
  if (!read_part(zip, name.view(), &part)) return true;
  xml::Reader in(part.view());
  while (in.next() != xml::Event::Eof) {
    if (in.event() != xml::Event::Start || !in.is("Relationship")) continue;
    Relationship r(allocator);
    String target(allocator), mode(allocator);
    (void)attribute(in, "Id", &r.id);
    (void)attribute(in, "Type", &r.type);
    (void)attribute(in, "Target", &target);
    if (attribute(in, "TargetMode", &mode) && mode.view().equals("External")) continue;
    if (!resolve_target(folder, target.view(), &r.target) || !out->push_back(util::move(r))) [[unlikely]] return false;
  }
  return true;
}

bool resolve_target(StringView folder, StringView target, String* out) {
  out->clear();
  if (target.starts_with('/')) return out->append(target.substr(1));
  if (!out->append(folder)) [[unlikely]] return false;
  StringView segment;
  while (target.next_token('/', &segment)) {
    if (segment.equals(".")) continue;
    if (segment.equals("..")) {
      if (out->view().ends_with('/')) out->truncate(out->size() - 1);
      const uint64_t slash = out->view().rfind('/');
      out->truncate(slash == StringView::npos ? 0 : slash + 1);
      continue;
    }
    if (!out->append(segment) || (!target.empty() && !out->push_back('/'))) [[unlikely]] return false;
  }
  return true;
}

bool package_has_extras(const ZipReader& zip) {
  static constexpr const char* kExtraParts[] = {"/charts/", "/media/", "/pivotTables/", "vbaProject", "/comments", "/drawings/drawing", "/externalLinks/"};
  for (const media::ZipEntry& entry : zip.entries()) {
    const StringView name = entry.name.view();
    for (const char* mark : kExtraParts)
      if (name.contains(mark)) return true;
  }
  return false;
}

}  // namespace spreadsheet
