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

#include "Education/H5p.hpp"
#include <initializer_list>
#include "Ai/Value.hpp"
#include "Education/PageText.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Move.hpp"

namespace education {

namespace {

constexpr uint64_t kMostText = 16u << 20;
constexpr uint32_t kMostLibraries = 500, kMostDepth = 40;

constexpr StringView kH5pScript =
#include "Education/Player/H5pScript.inc"
    ;

ArrayView<const H5pFile>& core() {
  static constinit ArrayView<const H5pFile> files;
  return files;
}
bool& is_set() {
  static constinit bool set = false;
  return set;
}

bool read_json(allocators::IAllocator& a, media::ZipReader& zip, StringView path, ai::Value* out) {
  ByteBuffer text(a);
  const media::ZipEntry* e = zip.find(path);
  if (!e || !zip.extract(*e, kMostText, &text)) return false;
  StringView all(text.view());
  if (all.starts_with("\xEF\xBB\xBF")) all = all.without_prefix(3);
  *out = ai::parse_json(a, all);
  return out->is_object();
}

// Packages have their versions as numbers and as text.
bool append_version(const ai::Value& v, String* out) {
  const int64_t n = v.as_int();
  uint64_t number = n > 0 ? static_cast<uint64_t>(n) : 0;
  if (v.is_text() && !v.as_text().parse_uint(&number)) number = 0;
  return out->append_uint(number);
}

// The programs an activity needs, each after those it needs itself.
class Libraries {
 public:
  Libraries(allocators::IAllocator& a, media::ZipReader& zip)
      : scripts(ai::Value::array(a)), styles(ai::Value::array(a)), folders(ai::Value::object(a)), allocator_(a), zip_(zip), seen_(a) {}

  // `list` is a "preloadedDependencies". False only if memory ran out: what the package lacks is left out.
  bool add_all(const ai::Value& list, uint32_t depth = 0) {
    for (uint64_t i = 0; list.is_array() && i < list.size(); ++i)
      if (!add(list.at(i), depth)) [[unlikely]] return false;
    return true;
  }

  ai::Value scripts, styles;   // addresses
  ai::Value folders;           // "H5P.Image-1.1" -> where it is in the package, if that is somewhere else ("H5P.Image-1.1.8")

 private:
  bool add(const ai::Value& wanted, uint32_t depth) {
    const StringView name = wanted.get("machineName").as_text();
    String id(allocator_), folder(allocator_), path(allocator_);
    if (name.empty() || name.contains('/') || depth > kMostDepth || seen_.count() >= kMostLibraries) return true;
    if (!id.assign(name) || !id.push_back('-') || !append_version(wanted.get("majorVersion"), &id) || !id.push_back('.') || !append_version(wanted.get("minorVersion"), &id)) [[unlikely]] return false;
    for (const String& s : seen_)
      if (s == id) return true;
    String key(allocator_);
    if (!key.assign(id) || !seen_.push_back(util::move(key)) || !find_folder(id, &folder)) [[unlikely]] return false;
    ai::Value about = ai::Value::object(allocator_);
    if (folder.empty() || !path.assign(folder) || !path.append("/library.json") || !read_json(allocator_, zip_, path, &about)) return true;
    if (folder != id && !folders.set_text(id, folder)) [[unlikely]] return false;
    return add_all(about.get("preloadedDependencies"), depth + 1) && add_files(about.get("preloadedCss"), folder, &styles) && add_files(about.get("preloadedJs"), folder, &scripts);
  }
  bool find_folder(StringView id, String* out) const {
    out->clear();
    for (const media::ZipEntry& e : zip_.entries()) {
      const StringView name = e.name.view();
      if (!name.ends_with("/library.json") || !name.starts_with(id)) continue;
      const StringView folder = name.without_suffix(StringView("/library.json").size());
      if (folder.contains('/') || (folder.size() > id.size() && folder[id.size()] != '.')) continue;
      return out->assign(folder);
    }
    return true;
  }
  bool add_files(const ai::Value& list, StringView folder, ai::Value* out) {
    String address(allocator_);
    for (uint64_t i = 0; list.is_array() && i < list.size(); ++i) {
      const StringView path = list.at(i).get("path").as_text().trimmed();
      if (path.empty()) continue;
      if (!address.assign("/") || !address.append(kH5pPackagePath) || !append_path(folder, &address) || !address.push_back('/') || !append_path(path, &address) ||
          !out->push(ai::Value::text(allocator_, address))) [[unlikely]] return false;
    }
    return true;
  }

  allocators::IAllocator& allocator_;
  media::ZipReader& zip_;
  List<String> seen_;
};

bool append_link(StringView address, bool script, String* page) {
  return page->append(script ? "<script src=\"" : "<link rel=\"stylesheet\" href=\"") && append_escaped(address, page) && page->append(script ? "\"></script>" : "\">");
}

}  // namespace

ArrayView<const H5pFile> h5p_core() { return is_set() ? core() : built_in_h5p_core(); }
void use_h5p_core(ArrayView<const H5pFile> files) {
  core() = files;
  is_set() = true;
}

bool h5p_page(allocators::IAllocator& a, media::ZipReader& zip, StringView title, StringView language, String* page) {
  ai::Value about = ai::Value::object(a);
  ByteBuffer content(a);
  if (!read_json(a, zip, "h5p.json", &about)) return false;
  const StringView main = about.get("mainLibrary").as_text();
  const media::ZipEntry* e = zip.find("content/content.json");
  if (main.empty() || !e || !zip.extract(*e, kMostText, &content)) return false;
  StringView params(content.view());
  if (params.starts_with("\xEF\xBB\xBF")) params = params.without_prefix(3);
  if (ai::parse_json(a, params).is_null()) return false;

  const ai::Value& needed = about.get("preloadedDependencies");
  Libraries libraries(a, zip);
  if (!libraries.add_all(needed)) [[unlikely]] return false;
  // "H5P.CoursePresentation 1.22": the version of the main program is only in the list of those it needs.
  String library(a);
  for (uint64_t i = 0; needed.is_array() && i < needed.size() && library.empty(); ++i) {
    const ai::Value& d = needed.at(i);
    if (d.get("machineName").as_text() != main) continue;
    if (!library.assign(main) || !library.push_back(' ') || !append_version(d.get("majorVersion"), &library) || !library.push_back('.') || !append_version(d.get("minorVersion"), &library)) [[unlikely]] return false;
  }
  if (library.empty() || libraries.scripts.size() == 0) return false;

  ai::Value state = ai::Value::object(a);
  if (!state.set_text("library", library) || !state.set_text("content", params) || !state.set_text("title", title) || !state.set("folders", libraries.folders)) [[unlikely]] return false;
  if (!page->assign("<!DOCTYPE html><html lang=\"") || !append_escaped(language.empty() ? StringView("en") : language, page) || !page->append("\"><head><meta charset=\"utf-8\"><title>") || !append_escaped(title, page) ||
      !page->append("</title>")) [[unlikely]] return false;
  String address(a);
  for (const bool script : {false, true}) {
    // (the page's own part comes before the core, which looks at what it sets)
    if (script && (!page->append("<style>body{margin:0;font-family:sans-serif}.h5p-content{border:0}</style><script type=\"application/json\" id=\"state\">") || !append_state(state, page) || !page->append("</script><script>") ||
                   !page->append(kH5pScript) || !page->append("</script>"))) [[unlikely]] return false;
    for (const H5pFile& f : h5p_core())
      if (f.path.ends_with(script ? ".js" : ".css") && (!address.assign("/") || !address.append(kH5pCorePath) || !address.append(f.path) || !append_link(address, script, page))) [[unlikely]] return false;
    const ai::Value& list = script ? libraries.scripts : libraries.styles;
    for (uint64_t i = 0; i < list.size(); ++i)
      if (!append_link(list.at(i).as_text(), script, page)) [[unlikely]] return false;
  }
  return page->append("</head><body><div class=\"h5p-content\" data-content-id=\"1\"></div></body></html>");
}

}  // namespace education
