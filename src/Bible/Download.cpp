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

#include "Bible/Download.hpp"
#include "Bible/Library.hpp"
#include "Media/Zip.hpp"
#include "Media/Zlib.hpp"

namespace bible {

namespace {

constexpr uint64_t kMaxIndexBytes = 2ull << 20;
constexpr uint64_t kMaxConfigArchiveBytes = 2ull << 20;
constexpr uint64_t kMaxConfigsBytes = 4ull << 20;
constexpr uint64_t kMaxConfBytes = 64ull << 10;

bool fail_message(String* error, StringView text) {
  (void)error->assign(text);
  return false;
}

char lower_ascii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

bool starts_with_ignore_case(StringView text, StringView prefix) {
  if (prefix.size() > text.size()) return false;
  for (uint64_t i = 0; i < prefix.size(); ++i)
    if (lower_ascii(text[i]) != lower_ascii(prefix[i])) return false;
  return true;
}

bool ends_with_ignore_case(StringView text, StringView suffix) {
  if (suffix.size() > text.size()) return false;
  return starts_with_ignore_case(text.substr(text.size() - suffix.size()), suffix);
}

bool equals_ignore_case(StringView a, StringView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i)
    if (lower_ascii(a[i]) != lower_ascii(b[i])) return false;
  return true;
}

bool is_plain_file_name(StringView name) {
  if (name.empty() || name.equals(".") || name.equals("..")) return false;
  for (const char c : name.chars())
    if (c == '/' || c == '\\' || static_cast<uint8_t>(c) < 0x20) return false;
  return true;
}

// A number with an optional decimal part and a K, M or G ending, as an Apache folder list writes sizes ("4.3M", "17K", "22").
bool parse_file_size(StringView text, uint64_t* out) {
  text = text.trimmed();
  if (text.empty()) return false;
  uint64_t whole = 0, tenths = 0;
  bool any = false, point = false;
  uint32_t decimals = 0;
  uint64_t at = 0;
  for (; at < text.size(); ++at) {
    const char c = text[at];
    if (c == '.' && !point) {
      point = true;
      continue;
    }
    if (c < '0' || c > '9') break;
    any = true;
    if (point) {
      if (decimals >= 1) continue;
      tenths = static_cast<uint64_t>(c - '0');
      ++decimals;
    } else {
      if (whole > (UINT64_MAX - 9) / 10) return false;
      whole = whole * 10 + static_cast<uint64_t>(c - '0');
    }
  }
  if (!any) return false;
  uint64_t multiplier = 1;
  if (at < text.size()) {
    const StringView rest = text.substr(at).trimmed();
    if (rest.size() != 1) return false;
    const char unit = lower_ascii(rest[0]);
    if (unit == 'k') multiplier = 1024ull;
    else if (unit == 'm') multiplier = 1024ull * 1024ull;
    else if (unit == 'g') multiplier = 1024ull * 1024ull * 1024ull;
    else return false;
  }
  if (whole > UINT64_MAX / multiplier) return false;
  uint64_t value = whole * multiplier;
  if (tenths) {
    const uint64_t extra = (multiplier * tenths) / 10;
    if (value > UINT64_MAX - extra) return false;
    value += extra;
  }
  *out = value;
  return true;
}

bool append_percent_encoded(String* out, StringView text) {
  constexpr char kHex[] = "0123456789ABCDEF";
  for (const char c : text.chars()) {
    const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
    if (plain) {
      if (!out->push_back(c)) return false;
    } else {
      const uint8_t b = static_cast<uint8_t>(c);
      if (!out->push_back('%') || !out->push_back(kHex[b >> 4]) || !out->push_back(kHex[b & 15])) return false;
    }
  }
  return true;
}

bool zip_module_name(StringView name) {
  return is_plain_file_name(name) && name.size() > 4 && ends_with_ignore_case(name, ".zip");
}

StringView find_text(StringView text, StringView needle, uint64_t from) {
  if (from >= text.size()) return StringView();
  const uint64_t found = text.find(needle, from);
  return found == StringView::npos ? StringView() : text.substr(found);
}

bool to_int_octal(ConstByteView field, uint64_t* out) {
  uint64_t at = 0, value = 0;
  bool any = false;
  while (at < field.size() && (field[at] == ' ' || field[at] == 0)) ++at;
  for (; at < field.size(); ++at) {
    const uint8_t c = field[at];
    if (c == 0 || c == ' ') break;
    if (c < '0' || c > '7') return false;
    if (value > (UINT64_MAX >> 3)) return false;
    value = (value << 3) | static_cast<uint64_t>(c - '0');
    any = true;
  }
  if (!any) return false;
  *out = value;
  return true;
}

// gzip (RFC 1952): header, deflate data, CRC-32 and length.
bool gunzip(ConstByteView in, ByteBuffer* out, uint64_t max_output) {
  if (in.size() < 18 || in[0] != 0x1F || in[1] != 0x8B || in[2] != 8) return false;
  const uint8_t flags = in[3];
  uint64_t at = 10;
  if (flags & 0x04) {   // extra field
    if (at + 2 > in.size()) return false;
    const uint64_t skip = 2 + (in[at] | (static_cast<uint64_t>(in[at + 1]) << 8));
    if (skip > in.size() - at) return false;
    at += skip;
  }
  const uint8_t text_fields[2] = {0x08, 0x10};
  for (const uint8_t bit : text_fields) {
    if ((flags & bit) == 0) continue;
    bool found = false;
    while (at < in.size()) {
      if (in[at++] == 0) {
        found = true;
        break;
      }
    }
    if (!found) return false;
  }
  if (flags & 0x02) {
    if (at + 2 > in.size()) return false;
    at += 2;
  }
  if (at + 8 > in.size()) return false;
  out->clear();
  if (!media::inflate(in.subview(at, in.size() - at - 8), out, max_output, /*raw=*/true)) return false;
  const uint64_t trailer = in.size() - 8;
  uint32_t crc = 0, length = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    crc |= static_cast<uint32_t>(in[trailer + i]) << (8 * i);
    length |= static_cast<uint32_t>(in[trailer + 4 + i]) << (8 * i);
  }
  return length == static_cast<uint32_t>(out->size()) && crc == media::crc32(out->view());
}

// One .conf file of a module, from CrossWire's mods.d.tar.gz.
struct ModuleConf {
  explicit ModuleConf(allocators::IAllocator& a)
      : name(a), title(a), language(a), version(a), date(a), mod_drv(a), compress(a), block(a), versification(a), source(a), encoding(a), cipher(a) {}
  String name, title, language, version, date;
  String mod_drv, compress, block, versification, source, encoding, cipher;
  bool has_cipher = false;
};

void parse_conf_lines(StringView text, ModuleConf* conf) {
  uint64_t at = 0;
  while (at < text.size()) {
    uint64_t end = text.find('\n', at);
    if (end == StringView::npos) end = text.size();
    StringView line = text.substr(at, end - at);
    at = end < text.size() ? end + 1 : text.size();
    if (!line.empty() && line[line.size() - 1] == '\r') line = line.first(line.size() - 1);
    line = line.trimmed();
    if (line.empty() || line[0] == '#' || line[0] == ';') continue;
    if (line.size() >= 3 && line[0] == '[' && line[line.size() - 1] == ']') {
      if (conf->name.empty()) (void)conf->name.assign(line.substr(1, line.size() - 2).trimmed());
      continue;
    }
    const uint64_t equals = line.find('=');
    if (equals == StringView::npos) continue;
    const StringView key = line.first(equals).trimmed(), value = line.without_prefix(equals + 1).trimmed();
    String* target = nullptr;
    if (equals_ignore_case(key, "Description")) target = &conf->title;
    else if (equals_ignore_case(key, "Lang") || equals_ignore_case(key, "Language")) target = &conf->language;
    else if (equals_ignore_case(key, "Version")) target = &conf->version;
    else if (equals_ignore_case(key, "SwordVersionDate")) target = &conf->date;
    else if (equals_ignore_case(key, "ModDrv")) target = &conf->mod_drv;
    else if (equals_ignore_case(key, "CompressType")) target = &conf->compress;
    else if (equals_ignore_case(key, "BlockType")) target = &conf->block;
    else if (equals_ignore_case(key, "Versification")) target = &conf->versification;
    else if (equals_ignore_case(key, "SourceType")) target = &conf->source;
    else if (equals_ignore_case(key, "Encoding")) target = &conf->encoding;
    else if (equals_ignore_case(key, "CipherKey")) {
      conf->has_cipher = true;
      target = &conf->cipher;
    }
    if (target && target->empty()) (void)target->assign(value);
  }
}

// The checks a module file must pass in SwordModule::open, from its .conf alone.
bool conf_is_readable(const ModuleConf& conf) {
  if (conf.has_cipher || !conf.cipher.empty() || conf.mod_drv.empty()) return false;   // any CipherKey line: publisher locked
  const bool raw = conf.mod_drv.view().equals_ignore_case("RawText") || conf.mod_drv.view().equals_ignore_case("RawText4");
  const bool zipped = conf.mod_drv.view().equals_ignore_case("zText") || conf.mod_drv.view().equals_ignore_case("zText4");
  if (!raw && !zipped) return false;
  if (!conf.versification.empty() && !conf.versification.view().equals_ignore_case("KJV")) return false;
  if (!conf.source.empty() && !conf.source.view().equals_ignore_case("OSIS")) return false;
  if (!conf.encoding.empty() && !conf.encoding.view().equals_ignore_case("UTF-8") && !conf.encoding.view().equals_ignore_case("UTF8") &&
      !conf.encoding.view().equals_ignore_case("Latin-1") && !conf.encoding.view().equals_ignore_case("ISO-8859-1") && !conf.encoding.view().equals_ignore_case("CP1252"))
    return false;
  if (zipped) {
    if (!conf.compress.view().equals_ignore_case("ZIP")) return false;
    if (!conf.block.empty() && !conf.block.view().equals_ignore_case("BOOK") && !conf.block.view().equals_ignore_case("CHAPTER") && !conf.block.view().equals_ignore_case("VERSE"))
      return false;
  }
  return true;
}

struct ZipFile {
  explicit ZipFile(allocators::IAllocator& a) : name(a) {}
  String name;
  uint64_t bytes = 0;
};

// CrossWire's rawzip folder list: one row for each .zip with its name and size.
bool parse_zip_index(allocators::IAllocator& a, StringView html, List<ZipFile>* out) {
  out->clear();
  uint64_t at = 0;
  while (at < html.size()) {
    const StringView href_text = find_text(html, "href=\"", at);
    if (href_text.empty()) break;
    const uint64_t value_at = html.size() - href_text.size() + 6;
    const uint64_t end_quote = html.find('"', value_at);
    if (end_quote == StringView::npos) break;
    const StringView href = html.substr(value_at, end_quote - value_at);
    at = end_quote + 1;
    if (!zip_module_name(href)) continue;
    uint64_t row_end = html.find("</tr>", at);
    if (row_end == StringView::npos) row_end = html.size();
    const StringView row = html.substr(at, row_end - at);
    uint64_t bytes = 0;
    const StringView size_tag = find_text(row, "align=\"right\"", 0);
    if (!size_tag.empty()) {
      // The last right-aligned cell of the row is the size (the cell before it is the date).
      uint64_t scan = row.size() - size_tag.size();
      StringView last = size_tag;
      for (;;) {
        const StringView next = find_text(row, "align=\"right\"", scan + 1);
        if (next.empty()) break;
        last = next;
        scan = row.size() - next.size();
      }
      const uint64_t gt = row.find('>', scan);
      const uint64_t close = gt == StringView::npos ? StringView::npos : row.find("</td>", gt);
      if (gt != StringView::npos && close != StringView::npos) (void)parse_file_size(row.substr(gt + 1, close - gt - 1), &bytes);
    }
    ZipFile file(a);
    if (!file.name.assign(href)) return false;
    file.bytes = bytes;
    if (!out->push_back(static_cast<ZipFile&&>(file))) return false;
  }
  return true;
}

bool find_zip(const List<ZipFile>& files, StringView stem, const ZipFile** found) {
  for (const ZipFile& file : files.view()) {
    const StringView name = file.name.view();
    if (name.size() == stem.size() + 4 && starts_with_ignore_case(name, stem) && ends_with_ignore_case(name, ".zip")) {
      *found = &file;
      return true;
    }
  }
  return false;
}

bool build_zip_url(StringView name, String* out) {
  return out->assign(kZipIndexUrl) && append_percent_encoded(out, name);
}

// Reads the members of a tar archive that are configuration files of CrossWire modules.
bool parse_config_tar(allocators::IAllocator& a, ConstByteView tar, const List<ZipFile>& zips, Offers* out) {
  uint64_t at = 0;
  const auto read_field = [&](const uint8_t* header, uint64_t offset, uint64_t length) {
    const uint64_t limit = length < 512 - offset ? length : 512 - offset;
    return ConstByteView(header + offset, limit);
  };
  const auto field_text = [&](ConstByteView field, String* text) {
    uint64_t length = 0;
    while (length < field.size() && field[length] != 0) ++length;
    return text->assign(StringView(reinterpret_cast<const char*>(field.data()), length));
  };
  while (at + 512 <= tar.size()) {
    const uint8_t* header = tar.data() + at;
    bool empty = true;
    for (uint64_t i = 0; i < 512 && empty; ++i) empty = header[i] == 0;
    if (empty) break;
    uint64_t stored = 0, size = 0;
    if (!to_int_octal(read_field(header, 148, 8), &stored) || !to_int_octal(read_field(header, 124, 12), &size) || size > kMaxConfBytes) return false;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < 512; ++i) sum += (i >= 148 && i < 156) ? static_cast<uint8_t>(' ') : header[i];
    if (sum != stored) return false;
    const uint64_t data_at = at + 512;
    if (size > tar.size() - data_at) return false;
    const uint8_t type = header[156];
    const bool regular = type == '0' || type == 0;
    if (regular) {
      String name(a), prefix(a), path(a), base(a);
      if (!field_text(read_field(header, 0, 100), &name) || !field_text(read_field(header, 345, 155), &prefix)) return false;
      if (!path.assign(prefix.view()) || (!prefix.empty() && !path.push_back('/')) || !path.append(name.view())) return false;
      StringView full = path.view();
      if (full.starts_with("./")) full = full.without_prefix(2);
      constexpr StringView folder("mods.d/");
      if (full.starts_with(folder) && ends_with_ignore_case(full, ".conf")) {
        const StringView leaf = full.without_prefix(folder.size());
        if (is_plain_file_name(leaf)) {
          StringView stem = leaf.first(leaf.size() - 5);
          const ZipFile* zip = nullptr;
          if (find_zip(zips, stem, &zip)) {
            ModuleConf conf(a);
            parse_conf_lines(StringView(reinterpret_cast<const char*>(tar.data() + data_at), size), &conf);
            if (conf_is_readable(conf)) {
              UniquePointer<Offer> offer = UniquePointer<Offer>::make(a, a);
              if (!offer) return false;
              const StringView caption = conf.name.empty() ? stem : conf.name.view();
              const StringView title = conf.title.empty() ? caption : conf.title.view();
              offer->kind = ModuleKind::Bible;
              offer->bytes = zip->bytes;
              if (!offer->title.assign(title) || !offer->caption.assign(caption) || !offer->language.assign(conf.language.view()) ||
                  !offer->version.assign(conf.version.view()) || !offer->date.assign(conf.date.view())) [[unlikely]] return false;
              ModuleFile file(a);
              if (!build_zip_url(zip->name.view(), &file.url) || !file.name.assign(zip->name.view())) [[unlikely]] return false;
              file.bytes = zip->bytes;
              if (!offer->files.push_back(static_cast<ModuleFile&&>(file))) [[unlikely]] return false;
              if (!out->push_back(static_cast<UniquePointer<Offer>&&>(offer))) [[unlikely]] return false;
            }
          }
        }
      }
    }
    const uint64_t blocks = (size + 511) / 512;
    if (blocks > (tar.size() - data_at) / 512) return false;
    at = data_at + blocks * 512;
  }
  return true;
}

int32_t compare_titles(const Offer& a, const Offer& b) {
  const StringView x = a.title.view(), y = b.title.view();
  for (uint64_t i = 0; i < x.size() && i < y.size(); ++i) {
    const char lx = lower_ascii(x[i]), ly = lower_ascii(y[i]);
    if (lx != ly) return lx < ly ? -1 : 1;
  }
  if (x.size() != y.size()) return x.size() < y.size() ? -1 : 1;
  const StringView cx = a.caption.view(), cy = b.caption.view();
  for (uint64_t i = 0; i < cx.size() && i < cy.size(); ++i) {
    const char lx = lower_ascii(cx[i]), ly = lower_ascii(cy[i]);
    if (lx != ly) return lx < ly ? -1 : 1;
  }
  if (cx.size() != cy.size()) return cx.size() < cy.size() ? -1 : 1;
  return 0;
}

struct FetchContext {
  filesystem::IFile* file = nullptr;
  uint64_t at = 0;
  const String* name = nullptr;
  uint32_t index = 0, count = 0;
  uint64_t total = 0;
  IDownloadObserver* observer = nullptr;
  DownloadStatus failure = DownloadStatus::Ok;   // set by the sink: WriteFailed / NoSpace / Stopped
  filesystem::Status file_status = filesystem::Status::Ok;
};

bool fetch_sink(void* raw, ConstByteView bytes) {
  FetchContext& c = *static_cast<FetchContext*>(raw);
  if (!bytes.empty()) {
    uint64_t put = 0;
    const filesystem::Status status = c.file->write(c.at, bytes, &put);
    if (status != filesystem::Status::Ok || put != bytes.size()) {
      c.failure = status == filesystem::Status::NoSpace ? DownloadStatus::NoSpace : DownloadStatus::WriteFailed;
      c.file_status = status;
      return false;
    }
    c.at += bytes.size();
  }
  if (c.observer) {
    DownloadProgress progress;
    progress.file = c.name->view();
    progress.index = c.index;
    progress.count = c.count;
    progress.done = c.at;
    progress.total = c.total;
    if (!c.observer->on_downloaded(progress)) {
      c.failure = DownloadStatus::Stopped;
      return false;
    }
  }
  return true;
}

}  // namespace

bool is_readable_module(StringView name) { return zip_module_name(name); }

bool repository_url(StringView path, String* out) {
  path = path.trimmed();
  if (path.empty()) return false;
  if (path.starts_with("https://") || path.starts_with("http://")) return out->assign(path);
  if (!path.starts_with('/')) return false;
  return out->assign(StringView(kRepositoryBase)) && out->append(path);
}

bool parse_crosswire_catalog(allocators::IAllocator& allocator, StringView zip_index_html, ConstByteView config_archive_gz, Offers* out) {
  out->clear();
  List<ZipFile> zips(allocator);
  if (!parse_zip_index(allocator, zip_index_html, &zips) || zips.count() == 0) return false;
  ByteBuffer tar(allocator);
  if (!gunzip(config_archive_gz, &tar, kMaxConfigsBytes)) return false;
  Offers listed(allocator);
  if (!parse_config_tar(allocator, tar.view(), zips, &listed)) return false;
  // Sort by title, then module name.
  for (uint64_t i = 1; i < listed.count(); ++i) {
    UniquePointer<Offer> moving = static_cast<UniquePointer<Offer>&&>(listed[i]);
    uint64_t at = i;
    while (at > 0 && compare_titles(*listed[at - 1], *moving) > 0) {
      listed[at] = static_cast<UniquePointer<Offer>&&>(listed[at - 1]);
      --at;
    }
    listed[at] = static_cast<UniquePointer<Offer>&&>(moving);
  }
  return out->swap(listed);
}

// -------------------------------------------------------------------------------------------------------------------- Downloader

DownloadStatus Downloader::catalog(bool* cancel, Offers* out, String* error) {
  out->clear();
  error->clear();
  if (cancel && *cancel) return DownloadStatus::Stopped;
  String index(allocator_), configs(allocator_);
  uint32_t status = 0;
  if (!network_.fetch(StringView(kZipIndexUrl), kMaxIndexBytes, &index, &status)) {
    if (cancel && *cancel) return DownloadStatus::Stopped;
    if (!error->assign(network_.last_error()) || !error->append(" while reading the CrossWire module list")) return DownloadStatus::OutOfMemory;
    return DownloadStatus::Failed;
  }
  if (status != 200) {
    if (!error->assign("the server answered ") || !error->append_uint(status) || !error->append(" for the CrossWire module list")) return DownloadStatus::OutOfMemory;
    return DownloadStatus::Failed;
  }
  if (cancel && *cancel) return DownloadStatus::Stopped;
  if (!network_.fetch(StringView(kConfigArchiveUrl), kMaxConfigArchiveBytes, &configs, &status)) {
    if (cancel && *cancel) return DownloadStatus::Stopped;
    if (!error->assign(network_.last_error()) || !error->append(" while reading the CrossWire module details")) return DownloadStatus::OutOfMemory;
    return DownloadStatus::Failed;
  }
  if (status != 200) {
    if (!error->assign("the server answered ") || !error->append_uint(status) || !error->append(" for the CrossWire module details")) return DownloadStatus::OutOfMemory;
    return DownloadStatus::Failed;
  }
  if (cancel && *cancel) return DownloadStatus::Stopped;
  Offers parsed(allocator_);
  if (!parse_crosswire_catalog(allocator_, index.view(), configs.view().bytes(), &parsed)) {
    (void)error->assign("the CrossWire module list could not be read");
    return DownloadStatus::Failed;
  }
  if (!out->swap(parsed)) return DownloadStatus::OutOfMemory;
  return DownloadStatus::Ok;
}

DownloadStatus Downloader::fetch(const ModuleFile& file, StringView staged_path, uint32_t index, uint32_t count, const bool* cancel, IDownloadObserver* observer,
                                 String* error) {
  error->clear();
  if (cancel && *cancel) return DownloadStatus::Stopped;
  if (!is_readable_module(file.name.view())) {
    (void)fail_message(error, "the file is not a SWORD module (.zip)");
    return DownloadStatus::Failed;
  }
  if (!make_folders(files_)) {
    (void)fail_message(error, "the modules folder could not be made");
    return DownloadStatus::WriteFailed;
  }
  UniquePointer<filesystem::IFile> out;
  if (files_.open_file(staged_path, filesystem::OpenMode::CreateTruncate, &out) != filesystem::Status::Ok || !out) {
    (void)fail_message(error, "the file could not be made in the modules folder");
    return DownloadStatus::WriteFailed;
  }
  FetchContext context;
  context.file = out.get();
  context.name = &file.name;
  context.index = index;
  context.count = count;
  context.total = file.bytes;
  context.observer = observer;
  DownloadStatus result = DownloadStatus::Ok;
  // (the download starts at the beginning: IMapNetwork::download does not truncate)
  uint64_t start = 0;
  if (!network_.download(file.url.view(), 0, 0, &start, &fetch_sink, &context, cancel)) {
    if (context.failure != DownloadStatus::Ok) {
      result = context.failure;
      if (result == DownloadStatus::WriteFailed) (void)fail_message(error, "the file could not be written");
      else if (result == DownloadStatus::NoSpace) (void)fail_message(error, "there is not enough space for the file");
    } else if (cancel && *cancel) {
      result = DownloadStatus::Stopped;
    } else {
      result = DownloadStatus::Failed;
      (void)error->assign(network_.last_error());
    }
  } else if (out->flush() != filesystem::Status::Ok) {
    result = DownloadStatus::WriteFailed;
    (void)fail_message(error, "the file could not be written");
  }
  out = UniquePointer<filesystem::IFile>();
  if (result != DownloadStatus::Ok) (void)files_.remove(staged_path);
  return result;
}

}  // namespace bible
