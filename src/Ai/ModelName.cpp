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

#include "Ai/ModelName.hpp"

namespace ai {

namespace {

constexpr StringView kOllama = "registry.ollama.ai", kHuggingFace = "huggingface.co", kLibrary = "library", kLatest = "latest", kLocal = "local";
constexpr uint64_t kMaxPart = 96, kMaxTag = 160, kMaxFolder = 240, kMaxTyped = 1024;
constexpr uint32_t kMaxPieces = 12;

constexpr char lower(char c) { return static_cast<uint8_t>(c - 'A') < 26 ? static_cast<char>(c + 32) : c; }
constexpr bool digit(char c) { return static_cast<uint8_t>(c - '0') < 10; }
constexpr bool letter(char c) { return static_cast<uint8_t>(lower(c) - 'a') < 26; }

bool valid_part(StringView s, uint64_t limit = kMaxPart) {
  if (s.empty() || s.size() > limit || s.front() == '.' || s.front() == '-' || s.back() == '.' || s.contains("..")) return false;
  for (char c : s)
    if (!letter(c) && !digit(c) && c != '.' && c != '_' && c != '-') return false;
  return true;
}

// A host name with an optional port. It must have a point in it: that is what tells it from a user's name.
bool valid_host(StringView s) {
  StringView name = s, port;
  if (s.split_once(':', &name, &port)) {
    uint64_t number = 0;
    if (!port.parse_uint(&number) || number - 1 >= 65535) return false;
  }
  return valid_part(name) && name.contains('.') && !name.contains('_');
}

bool assign_lower(StringView text, String* out) {
  if (!out->assign(text)) [[unlikely]] return false;
  for (uint64_t i = 0; i < out->size(); ++i) out->set(i, lower((*out)[i]));
  return true;
}

bool strip_prefix(StringView prefix, StringView* text) {
  StringView head;
  if (!text->try_substr(0, prefix.size(), &head) || !head.equals_ignore_case(prefix)) return false;
  *text = text->without_prefix(prefix.size()).trimmed();
  return true;
}

bool is_ollama(StringView host) {
  return host.equals_ignore_case(kOllama) || host.equals_ignore_case("ollama.com") || host.equals_ignore_case("www.ollama.com") || host.equals_ignore_case("ollama.ai");
}
bool is_hugging_face(StringView host) {
  return host.equals_ignore_case("hf.co") || host.equals_ignore_case(kHuggingFace) || host.equals_ignore_case("www.huggingface.co");
}

// "repo" or "repo:tag" into the two.
bool split_tag(StringView text, StringView* repository, StringView* tag) {
  *repository = text;
  *tag = kLatest;
  if (text.contains(':') && !text.split_once(':', repository, tag)) return false;
  return valid_part(*repository) && valid_part(*tag, kMaxTag);
}

// display and folder from the other fields. Neither '+' nor '=' can be part of a name, so different names never share a folder.
bool name_it(ModelName* n) {
  String& d = n->display;
  d.clear();
  bool ok = true;
  if (n->source == ModelName::Source::Local) {
    ok = d.append(kLocal) && d.push_back('/') && d.append(n->repository);
  } else if (n->source == ModelName::Source::File) {
    ok = d.append(kHuggingFace) && d.push_back('/') && d.append(n->space) && d.push_back('/') && d.append(n->repository) && d.append("/resolve/") &&
         d.append(n->revision) && d.push_back('/') && d.append(n->path);
  } else {
    if (n->hugging_face) ok = d.append("hf.co/");
    else if (n->host != kOllama) ok = d.append(n->host) && d.push_back('/');
    if (n->host != kOllama || n->space != kLibrary) ok = ok && d.append(n->space) && d.push_back('/');
    ok = ok && d.append(n->repository);
  }
  if (!ok || !assign_lower(d, &n->folder)) [[unlikely]] return false;
  if (n->source == ModelName::Source::Registry) {      // (the folder always has the tag; the name shown leaves "latest" out)
    String tag(n->folder.allocator());
    if (!assign_lower(n->tag, &tag) || !n->folder.push_back(':') || !n->folder.append(tag)) [[unlikely]] return false;
    if (tag != kLatest && (!d.push_back(':') || !d.append(n->tag))) [[unlikely]] return false;
  }
  for (uint64_t i = 0; i < n->folder.size(); ++i) {
    const char c = n->folder[i];
    n->folder.set(i, c == '/' ? '+' : c == ':' ? '=' : c);
  }
  return n->folder.size() <= kMaxFolder;
}

bool registry_name(StringView host, StringView space, StringView last, ModelName* out) {
  StringView repository, tag;
  if (!valid_part(space) || !split_tag(last, &repository, &tag)) return false;
  const bool ollama = host == kOllama;
  if (ollama && space.equals_ignore_case(kLocal)) return false;      // (the name "local/..." is taken by imported files)
  out->source = ModelName::Source::Registry;
  return assign_lower(host, &out->host) && (ollama ? assign_lower(space, &out->space) && assign_lower(repository, &out->repository)
                                                   : out->space.assign(space) && out->repository.assign(repository)) &&
         out->tag.assign(tag) && name_it(out);
}

// What follows "huggingface.co/".
bool hugging_face_name(ArrayView<const StringView> p, ModelName* out) {
  out->hugging_face = true;
  if (p.size() == 2 || (p.size() == 4 && p[2] == "tree" && p[3] == "main")) return registry_name(kHuggingFace, p[0], p[1], out);
  if (p.size() < 5 || (p[2] != "resolve" && p[2] != "blob" && p[2] != "raw")) return false;
  const StringView file = p[p.size() - 1];
  if (file.size() <= 5 || !file.last(5).equals_ignore_case(".gguf") || !valid_part(p[0]) || !valid_part(p[1]) || !valid_part(p[3])) return false;
  for (StringView piece : p.dropped(4))
    if (!valid_part(piece, kMaxTag)) return false;
  if (p.size() == 5 && p[3] == "main") {      // the registry takes the name of a file as a tag, and then also tells what the model is
    String last(out->display.allocator());
    return last.assign(p[1]) && last.push_back(':') && last.append(file) && registry_name(kHuggingFace, p[0], last, out);
  }
  out->source = ModelName::Source::File;
  if (!out->host.assign(kHuggingFace) || !out->space.assign(p[0]) || !out->repository.assign(p[1]) || !out->revision.assign(p[3])) [[unlikely]] return false;
  for (StringView piece : p.dropped(4))
    if ((!out->path.empty() && !out->path.push_back('/')) || !out->path.append(piece)) [[unlikely]] return false;
  return name_it(out);
}

}  // namespace

bool parse_model_name(StringView typed, ModelName* out) {
  ModelName n(out->display.allocator());
  StringView text = typed.trimmed();
  if (text.size() > kMaxTyped) return false;
  if (!strip_prefix("ollama run ", &text)) strip_prefix("ollama pull ", &text);
  const bool link = strip_prefix("https://", &text);
  if (link) {      // what a browser's address bar has after the path
    StringView rest;
    text.split_once('#', &text, &rest);
    text.split_once('?', &text, &rest);
  }
  if (text.ends_with('/')) text = text.without_suffix(1);
  StringView pieces[kMaxPieces];
  uint32_t count = 0;
  if (text.empty() || text.ends_with('/')) return false;
  for (StringView piece; text.next_token('/', &piece);) {
    if (count == kMaxPieces || piece.empty()) return false;
    pieces[count++] = piece;
  }
  const ArrayView<const StringView> all(pieces, count);
  const StringView first = all[0];
  // With two parts only the well-known hosts are hosts ("ollama.com/qwen3"): anything else is a user's name, which may have a point in it.
  const bool has_host = link || count > 2 || (count == 2 && (is_ollama(first) || is_hugging_face(first)));
  bool ok = false;
  if (!has_host) {
    if (count == 2 && first.equals_ignore_case(kLocal)) {
      n.source = ModelName::Source::Local;
      ok = valid_part(all[1], kMaxTag) && n.space.assign(kLocal) && n.repository.assign(all[1]) && name_it(&n);
    } else {
      ok = registry_name(kOllama, count == 1 ? kLibrary : first, all[count - 1], &n);
    }
  } else {
    const ArrayView<const StringView> rest = all.dropped(1);
    if (is_ollama(first)) ok = (rest.size() == 1 || rest.size() == 2) && registry_name(kOllama, rest.size() == 1 ? kLibrary : rest[0], rest[rest.size() - 1], &n);
    else if (is_hugging_face(first)) ok = hugging_face_name(rest, &n);
    else ok = rest.size() == 2 && valid_host(first) && registry_name(first, rest[0], rest[1], &n);
  }
  if (!ok) return false;
  *out = static_cast<ModelName&&>(n);
  return true;
}

bool model_name_of_folder(StringView folder, ModelName* out) {
  String text(out->display.allocator());
  if (!text.assign(folder)) [[unlikely]] return false;
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    text.set(i, c == '+' ? '/' : c == '=' ? ':' : c);
  }
  return parse_model_name(text, out) && out->folder.view().equals_ignore_case(folder);
}

bool local_model_name(StringView path, ModelName* out) {
  const uint64_t slash = path.rfind('/');
  StringView file = slash == StringView::npos ? path : path.without_prefix(slash + 1);
  if (file.size() > 5 && file.last(5).equals_ignore_case(".gguf")) file = file.without_suffix(5);
  if (file.size() > kMaxTag) file = file.first(kMaxTag);
  String text(out->display.allocator());
  if (!text.assign("local/")) [[unlikely]] return false;
  const uint64_t start = text.size();
  for (char c : file) {
    const bool plain = letter(c) || digit(c) || c == '_';
    const bool after_mark = text.size() == start || text[text.size() - 1] == '-' || text[text.size() - 1] == '.';
    const bool inner = !after_mark && (c == '.' || c == '-');
    if (!plain && after_mark) continue;      // (no mark first, and not several in a row)
    if (!text.push_back(plain || inner ? c : '-')) [[unlikely]] return false;
  }
  while (text.size() > start && (text[text.size() - 1] == '.' || text[text.size() - 1] == '-')) text.truncate(text.size() - 1);
  if (text.size() == start && !text.append("model")) [[unlikely]] return false;
  return parse_model_name(text, out);
}

StringView quantization_in(StringView text) {
  if (text.size() > 5 && text.last(5).equals_ignore_case(".gguf")) text = text.without_suffix(5);
  StringView found, token;
  while (!text.empty()) {      // (the last one: "Qwen3-4B-Q4_K_M")
    uint64_t end = 0;
    while (end < text.size() && text[end] != '-' && text[end] != '.') ++end;
    token = text.first(end);
    text = text.without_prefix(end + 1);
    const uint64_t q = token.size() > 1 && lower(token[0]) == 'i' ? 1 : 0;
    const bool quantized = token.size() > q + 1 && lower(token[q]) == 'q' && digit(token[q + 1]);
    if (quantized || token.equals_ignore_case("f16") || token.equals_ignore_case("bf16") || token.equals_ignore_case("f32")) found = token;
  }
  return found;
}

}  // namespace ai
