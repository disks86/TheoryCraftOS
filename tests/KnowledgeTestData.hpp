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
#pragma once

// What the tests of the Knowledge Base share: the small library (tests/make_knowledge_data.py) and a pretended server that has it, as the Kiwix project's does,
// with a description beside each archive and the list of all.
#include <stdio.h>
#include <string>
#include <vector>
#include "Crypto/Crypto.hpp"
#include "Knowledge/KnowledgeCatalog.hpp"
#include "MapTestData.hpp"

namespace knowledge_test {

inline std::string read_data(const char* path) {
  std::string out;
  if (FILE* f = fopen(path, "rb")) {
    char piece[4096];
    for (size_t n; (n = fread(piece, 1, sizeof(piece), f)) > 0;) out.append(piece, n);
    fclose(f);
  }
  return out;
}
inline const std::string& field_guide() {
  static const std::string bytes = read_data("tests/data/knowledge.zim");
  return bytes;
}

inline std::string sha256(const std::string& bytes) {
  crypto::Hasher hasher(crypto::HashKind::Sha256);
  hasher.update(ConstByteView(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
  uint8_t digest[32] = {};
  hasher.finish(digest);
  std::string text;
  for (const uint8_t b : digest) text += "0123456789abcdef"[b >> 4], text += "0123456789abcdef"[b & 15];
  return text;
}

struct Published {
  std::string id, version, title, url;
  uint64_t bytes = 0;
};
inline std::string url_of(const std::string& id, const std::string& version) { return "https://download.kiwix.org/zim/other/" + id + "_" + version + ".zim"; }
inline std::string metalink(const std::string& bytes) {
  return "<?xml version=\"1.0\"?><metalink xmlns=\"urn:ietf:params:xml:ns:metalink\"><file name=\"x.zim\"><size>" + std::to_string(bytes.size()) + "</size><hash type=\"md5\">00</hash><hash type=\"sha-256\">" +
         sha256(bytes) + "</hash><pieces length=\"4194304\" type=\"sha-1\"><hash>11</hash></pieces></file></metalink>";
}
inline std::string library(const std::vector<Published>& books) {
  std::string xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><feed xmlns=\"http://www.w3.org/2005/Atom\"><title>All Entries</title>";
  for (const Published& b : books)
    xml += "<entry><id>urn:uuid:1</id><title>" + b.title + "</title><summary>About " + b.title + "</summary><language>eng</language><name>" + b.id + "</name><link type=\"text/html\" href=\"/content/x\" />"
           "<link rel=\"http://opds-spec.org/acquisition/open-access\" type=\"application/x-zim\" href=\"" + b.url + ".meta4\" length=\"" + std::to_string(b.bytes) + "\" /></entry>";
  return xml + "</feed>";
}

inline std::string text_of(const String& s) { return std::string(s.c_str(), s.size()); }

// Puts an archive on the server, and into the list of its versions.
inline std::string publish(allocators::IAllocator& a, map_test::Server& server, const std::string& id, const std::string& version, const std::string& title, const std::string& bytes) {
  const std::string url = url_of(id, version);
  server.files[url] = bytes;
  server.files[url + ".meta4"] = metalink(bytes);
  String versions(a);
  if (knowledge::library_versions_url(StringView(id.data(), id.size()), &versions)) server.files[text_of(versions)] = library({{id, version, title, url, bytes.size()}});
  return url;
}
// The collections as the project publishes them, with one set of the books given (a third of them in each step).
inline std::string collections(const std::string& group, const std::vector<Published>& books) {
  std::string json = "{\"categories\":[{\"name\":\"" + group + "\",\"slug\":\"x\",\"language\":\"en\",\"tiers\":[";
  for (size_t t = 0; t < 3; ++t) {
    json += std::string(t ? "," : "") + "{\"name\":\"x\",\"resources\":[";
    for (size_t i = t, n = 0; i < books.size(); i += 3, ++n)
      json += std::string(n ? "," : "") + "{\"id\":\"" + books[i].id + "\",\"version\":\"" + books[i].version + "\",\"title\":\"" + books[i].title + "\",\"description\":\"About it\",\"url\":\"" + books[i].url + "\",\"size_mb\":1}";
    json += "]}";
  }
  return json + "]}]}";
}

}  // namespace knowledge_test
