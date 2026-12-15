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
#include "Database/Redis/RedisShape.hpp"
#include "Database/Redis/RedisText.hpp"

namespace database::redis {

namespace {

enum class Shape : uint8_t {
  Plain,          // by what the answer looks like
  Pairs,          // field, value, field, value, ...
  Scores,         // member, score
  ScoresIfAsked,  // ... when WITHSCORES is among the words
  ValuesIfAsked,  // field, value when WITHVALUES is
  IndexIfAsked,   // field, value when IDX is (LCS)
  Records,        // a list of maps (or of lists of pairs)
  Grid,           // a list of lists: the columns have names
  Row,            // one list: the columns have names
  KeyItems,       // LMPOP: [key, [item, ...]]
  KeyScores,      // ZMPOP: [key, [[member, score], ...]]
  Scan, ScanPairs, ScanScores,
  Entries,        // XRANGE: [[id, [field, value, ...]], ...]
  StreamEntries,  // XREAD: those, for each stream
  AutoClaim,      // XAUTOCLAIM: [cursor, entries, deleted ids]
  Pending,        // XPENDING
  Info,           // "# Section" and "field:value" lines
  Clients,        // lines of "name=value"
  Lines,
  Exec,
};

struct CommandShape {
  const char* command;
  const char* sub;       // the second word ("" for any)
  Shape shape;
  const char* columns;   // for Grid and Row, separated by commas
};
constexpr CommandShape kShapes[] = {
    {"HGETALL", "", Shape::Pairs, ""},
    {"CONFIG", "GET", Shape::Pairs, ""},
    {"MEMORY", "STATS", Shape::Pairs, ""},
    {"XINFO", "STREAM", Shape::Pairs, ""},
    {"PUBSUB", "NUMSUB", Shape::Pairs, ""},
    {"PUBSUB", "SHARDNUMSUB", Shape::Pairs, ""},
    {"ACL", "GETUSER", Shape::Pairs, ""},
    {"FUNCTION", "STATS", Shape::Pairs, ""},
    {"CLIENT", "TRACKINGINFO", Shape::Pairs, ""},
    {"SENTINEL", "MASTER", Shape::Pairs, ""},
    {"COMMAND", "DOCS", Shape::Pairs, ""},
    {"LATENCY", "HISTOGRAM", Shape::Pairs, ""},
    {"HELLO", "", Shape::Pairs, ""},
    {"HRANDFIELD", "", Shape::ValuesIfAsked, ""},
    {"LCS", "", Shape::IndexIfAsked, ""},
    {"ZRANGE", "", Shape::ScoresIfAsked, ""},
    {"ZREVRANGE", "", Shape::ScoresIfAsked, ""},
    {"ZRANGEBYSCORE", "", Shape::ScoresIfAsked, ""},
    {"ZREVRANGEBYSCORE", "", Shape::ScoresIfAsked, ""},
    {"ZRANDMEMBER", "", Shape::ScoresIfAsked, ""},
    {"ZINTER", "", Shape::ScoresIfAsked, ""},
    {"ZUNION", "", Shape::ScoresIfAsked, ""},
    {"ZDIFF", "", Shape::ScoresIfAsked, ""},
    {"ZPOPMIN", "", Shape::Scores, ""},
    {"ZPOPMAX", "", Shape::Scores, ""},
    {"BZPOPMIN", "", Shape::Row, "key,member,score"},
    {"BZPOPMAX", "", Shape::Row, "key,member,score"},
    {"BLPOP", "", Shape::Row, "key,value"},
    {"BRPOP", "", Shape::Row, "key,value"},
    {"TIME", "", Shape::Row, "seconds,microseconds"},
    {"LMPOP", "", Shape::KeyItems, ""},
    {"BLMPOP", "", Shape::KeyItems, ""},
    {"ZMPOP", "", Shape::KeyScores, ""},
    {"BZMPOP", "", Shape::KeyScores, ""},
    {"XINFO", "GROUPS", Shape::Records, ""},
    {"XINFO", "CONSUMERS", Shape::Records, ""},
    {"MODULE", "LIST", Shape::Records, ""},
    {"FUNCTION", "LIST", Shape::Records, ""},
    {"ACL", "LOG", Shape::Records, ""},
    {"CLUSTER", "LINKS", Shape::Records, ""},
    {"SENTINEL", "MASTERS", Shape::Records, ""},
    {"SENTINEL", "REPLICAS", Shape::Records, ""},
    {"SENTINEL", "SLAVES", Shape::Records, ""},
    {"SENTINEL", "SENTINELS", Shape::Records, ""},
    {"COMMAND", "LIST", Shape::Plain, ""},
    {"COMMAND", "COUNT", Shape::Plain, ""},
    {"COMMAND", "GETKEYS", Shape::Plain, ""},
    {"COMMAND", "GETKEYSANDFLAGS", Shape::Grid, "key,flags"},
    {"COMMAND", "", Shape::Grid, "name,arity,flags,first_key,last_key,step,categories,tips,key_specs,subcommands"},
    {"GEOPOS", "", Shape::Grid, "longitude,latitude"},
    {"SLOWLOG", "GET", Shape::Grid, "id,time,microseconds,command,client,client_name"},
    {"LATENCY", "LATEST", Shape::Grid, "event,time,latest_ms,max_ms"},
    {"LATENCY", "HISTORY", Shape::Grid, "time,latency_ms"},
    {"SCAN", "", Shape::Scan, "key"},
    {"SSCAN", "", Shape::Scan, "member"},
    {"HSCAN", "", Shape::ScanPairs, ""},
    {"ZSCAN", "", Shape::ScanScores, ""},
    {"XRANGE", "", Shape::Entries, ""},
    {"XREVRANGE", "", Shape::Entries, ""},
    {"XCLAIM", "", Shape::Entries, ""},
    {"XREAD", "", Shape::StreamEntries, ""},
    {"XREADGROUP", "", Shape::StreamEntries, ""},
    {"XAUTOCLAIM", "", Shape::AutoClaim, ""},
    {"XPENDING", "", Shape::Pending, ""},
    {"INFO", "", Shape::Info, ""},
    {"CLUSTER", "INFO", Shape::Info, ""},
    {"CLIENT", "LIST", Shape::Clients, ""},
    {"CLIENT", "INFO", Shape::Clients, ""},
    {"CLUSTER", "NODES", Shape::Lines, ""},
    {"EXEC", "", Shape::Exec, ""},
};

constexpr uint64_t kMaxFieldColumns = 64;   // a stream whose entries have more fields than this between them gets one row for each field instead
constexpr uint64_t kMaxRecordColumns = 200;

// One value found by going through the pairs of an answer, which come as a map, as a flat list or as a list of lists of two.
class PairWalker {
 public:
  // Does `r` hold pairs?
  static bool fits(const ReplyRef& r) {
    if (!r.is_container()) return false;
    if (r.type() == ReplyType::Map) return true;
    return nested(r) || r.count() % 2 == 0;
  }
  explicit PairWalker(const ReplyRef& r) : items_(r), nested_(r.type() != ReplyType::Map && nested(r)) {}
  bool next(ReplyRef* first, ReplyRef* second) {
    if (!nested_) return items_.next(first) && items_.next(second);
    ReplyRef pair;
    if (!items_.next(&pair)) return false;
    ReplyItems two(pair);
    return two.next(first) && two.next(second);
  }

 private:
  static bool nested(const ReplyRef& r) {
    ReplyItems items(r);
    ReplyRef item;
    while (items.next(&item))
      if (!item.is_list() || item.count() != 2) return false;
    return r.count() > 0;
  }
  ReplyItems items_;
  bool nested_;
};

DbType type_of(const ReplyRef& r) {
  switch (r.type()) {
    case ReplyType::Integer: case ReplyType::BigNumber: return DbType::Integer;
    case ReplyType::Double: return DbType::Real;
    case ReplyType::Boolean: return DbType::Boolean;
    default: return DbType::Text;
  }
}

// The type of a column: that of its values when they agree.
class ColumnType {
 public:
  void see(const ReplyRef& r) {
    if (r.is_null()) return;
    const DbType t = type_of(r);
    type_ = !any_ || type_ == t ? t : DbType::Text;
    any_ = true;
  }
  DbType get() const { return any_ ? type_ : DbType::Text; }

 private:
  DbType type_ = DbType::Text;
  bool any_ = false;
};

class Shaper {
 public:
  // What came of trying one shape: No means the answer does not look like that (and nothing was written).
  enum class Fit : uint8_t { Yes, No, NoMemory };

  Shaper(TextResultSet* out, String* notes) : out_(*out), notes_(*notes), scratch_(notes->allocator()) {}

  Fit plain(const ReplyRef& r) {
    if (r.type() == ReplyType::Map) return pairs(r, "field", "value", false);
    if (r.type() == ReplyType::Verbatim) return lines(r);
    if (!r.is_container()) {
      ColumnType type;
      type.see(r);
      return done(out_.add_column("value", type.get()) && out_.begin_row() && cell(r));
    }
    Fit fit = records(r);
    if (fit == Fit::No) fit = grid(r, StringView());
    return fit == Fit::No ? list(r, "value") : fit;
  }

  // One row for each item.
  Fit list(const ReplyRef& r, StringView column) {
    if (!r.is_list()) return Fit::No;
    ColumnType type;
    ReplyRef item;
    for (ReplyItems items(r); items.next(&item);) type.see(item);
    if (!out_.add_column(column, type.get())) [[unlikely]] return Fit::NoMemory;
    for (ReplyItems items(r); items.next(&item);)
      if (!out_.begin_row() || !cell(item)) [[unlikely]] return Fit::NoMemory;
    return Fit::Yes;
  }

  Fit pairs(const ReplyRef& r, StringView first_name, StringView second_name, bool scores) {
    if (!PairWalker::fits(r)) return Fit::No;
    ColumnType type;
    ReplyRef first, second;
    for (PairWalker walk(r); walk.next(&first, &second);) type.see(second);
    if (!out_.add_column(first_name, DbType::Text) || !out_.add_column(second_name, scores ? DbType::Real : type.get())) [[unlikely]] return Fit::NoMemory;
    for (PairWalker walk(r); walk.next(&first, &second);)
      if (!out_.begin_row() || !cell(first) || !cell(second)) [[unlikely]] return Fit::NoMemory;
    return Fit::Yes;
  }

  // A list of lists. Without names only when they are all of the same length, and the columns are then called 1, 2, ...; with names a list may be shorter (or missing).
  Fit grid(const ReplyRef& r, StringView names) {
    if (!r.is_list() || r.count() == 0) return Fit::No;
    const bool named = !names.empty();
    uint32_t width = 0;
    if (named) {
      StringView rest = names, name;
      while (rest.next_token(',', &name)) ++width;
    }
    ReplyRef item, value;
    for (ReplyItems items(r); items.next(&item);) {
      if (named && item.is_null()) continue;
      if (!item.is_list()) return Fit::No;
      if (!named && width == 0) width = item.count();
      if (width == 0 || width > 16 || (named ? item.count() > width : item.count() != width)) return Fit::No;
    }
    ColumnType types[16];
    for (ReplyItems items(r); items.next(&item);) {
      if (!item.is_list()) continue;
      uint32_t at = 0;
      for (ReplyItems values(item); values.next(&value);) types[at++].see(value);
    }
    StringView rest = names, name;
    for (uint32_t i = 0; i < width; ++i) {
      scratch_.clear();
      if (!named && !scratch_.append_uint(i + 1)) [[unlikely]] return Fit::NoMemory;
      if (named) rest.next_token(',', &name);
      if (!out_.add_column(named ? name : scratch_.view(), types[i].get())) [[unlikely]] return Fit::NoMemory;
    }
    for (ReplyItems items(r); items.next(&item);) {
      if (!out_.begin_row() || !grid_row(item, width)) [[unlikely]] return Fit::NoMemory;
    }
    return Fit::Yes;
  }

  // One list as one row (no row when there is none: BLPOP after its time).
  Fit row(const ReplyRef& r, StringView names) {
    uint32_t width = 0;
    StringView rest = names, name;
    while (rest.next_token(',', &name)) ++width;
    if (!r.is_null() && (!r.is_list() || r.count() != width)) return Fit::No;
    rest = names;
    while (rest.next_token(',', &name))
      if (!out_.add_column(name, name == StringView("score") ? DbType::Real : DbType::Text)) [[unlikely]] return Fit::NoMemory;
    if (r.is_null()) return Fit::Yes;
    return done(out_.begin_row() && grid_row(r, width));
  }

  // A list of maps, or of what RESP2 makes of them (only when the command says so: `asked`): a column for each field.
  Fit records(const ReplyRef& r, bool asked = false) {
    if (!r.is_list() || r.count() == 0) return Fit::No;
    ReplyRef item, field, value;
    for (ReplyItems items(r); items.next(&item);)
      if (item.type() != ReplyType::Map && (!asked || !item.is_list() || item.count() % 2)) return Fit::No;
    List<StringView> names(notes_.allocator());
    for (ReplyItems items(r); items.next(&item);) {
      for (PairWalker walk(item); walk.next(&field, &value);) {
        if (field.is_container()) return Fit::No;
        if (find(names, field.text()) < names.count()) continue;
        if (names.count() >= kMaxRecordColumns) return Fit::No;
        if (!names.push_back(field.text())) [[unlikely]] return Fit::NoMemory;
      }
    }
    if (names.count() == 0) return Fit::No;
    List<ColumnType> types(notes_.allocator());
    if (!types.resize(names.count())) [[unlikely]] return Fit::NoMemory;
    for (ReplyItems items(r); items.next(&item);)
      for (PairWalker walk(item); walk.next(&field, &value);) types[find(names, field.text())].see(value);
    for (uint64_t i = 0; i < names.count(); ++i)
      if (!display_column(names[i], types[i].get())) [[unlikely]] return Fit::NoMemory;
    for (ReplyItems items(r); items.next(&item);)
      if (!out_.begin_row() || !field_cells(item, names)) [[unlikely]] return Fit::NoMemory;
    return Fit::Yes;
  }

  // [key, [item, ...]], the items scored or not.
  Fit key_items(const ReplyRef& r, bool scores) {
    ReplyRef key, items_of_key;
    if (!r.is_null()) {
      if (!r.is_list() || r.count() != 2) return Fit::No;
      ReplyItems two(r);
      if (!two.next(&key) || !two.next(&items_of_key) || !items_of_key.is_list() || (scores && !PairWalker::fits(items_of_key))) return Fit::No;
    }
    if (!out_.add_column("key", DbType::Text) || !out_.add_column(scores ? "member" : "value", DbType::Text) || (scores && !out_.add_column("score", DbType::Real))) [[unlikely]]
      return Fit::NoMemory;
    if (r.is_null()) return Fit::Yes;
    ReplyRef first, second;
    if (scores) {
      for (PairWalker walk(items_of_key); walk.next(&first, &second);)
        if (!out_.begin_row() || !cell(key) || !cell(first) || !cell(second)) [[unlikely]] return Fit::NoMemory;
      return Fit::Yes;
    }
    for (ReplyItems items(items_of_key); items.next(&first);)
      if (!out_.begin_row() || !cell(key) || !cell(first)) [[unlikely]] return Fit::NoMemory;
    return Fit::Yes;
  }

  // [cursor, items]
  Fit scan(const ReplyRef& r, Shape shape, StringView column) {
    ReplyRef cursor, found;
    if (!r.is_list() || r.count() != 2) return Fit::No;
    ReplyItems two(r);
    if (!two.next(&cursor) || !two.next(&found) || cursor.is_container() || !found.is_container()) return Fit::No;
    Fit fit = Fit::No;
    if (shape == Shape::ScanPairs) fit = pairs(found, "field", "value", false);
    else if (shape == Shape::ScanScores) fit = pairs(found, "member", "score", true);
    else fit = list(found, column);
    return fit == Fit::Yes ? note_cursor(cursor) : fit;
  }

  Fit entries(const ReplyRef& r) { return entry_table(r, false); }

  Fit stream_entries(const ReplyRef& r) {
    if (r.is_null()) return done(out_.add_column("stream", DbType::Text) && out_.add_column("id", DbType::Text));   // (nothing new)
    if (!PairWalker::fits(r)) return Fit::No;
    ReplyRef stream, list_of_entries;
    for (PairWalker walk(r); walk.next(&stream, &list_of_entries);)
      if (stream.is_container() || !list_of_entries.is_list()) return Fit::No;
    return entry_table(r, true);
  }

  Fit auto_claim(const ReplyRef& r) {
    if (!r.is_list() || r.count() < 2) return Fit::No;
    ReplyItems parts(r);
    ReplyRef cursor, claimed, deleted;
    if (!parts.next(&cursor) || !parts.next(&claimed) || cursor.is_container()) return Fit::No;
    Fit fit = entry_table(claimed, false);
    if (fit == Fit::No) fit = list(claimed, "id");   // (JUSTID)
    if (fit != Fit::Yes) return fit;
    if (parts.next(&deleted) && deleted.is_list() && deleted.count()) {
      if (!notes_.append("entries that no longer exist: ") || !inline_text(&notes_, deleted) || !notes_.push_back('\n')) [[unlikely]] return Fit::NoMemory;
    }
    return note_cursor(cursor);
  }

  // The long form has [id, consumer, idle, deliveries] for each entry, the short one [count, first id, last id, [[consumer, count], ...]].
  Fit pending(const ReplyRef& r) {
    if (!r.is_list()) return Fit::No;
    ReplyRef item;
    ReplyItems items(r);
    if (r.count() != 4 || !items.next(&item) || item.is_container()) return grid(r, "id,consumer,idle_ms,deliveries");
    if (!out_.add_column("field", DbType::Text) || !out_.add_column("value", DbType::Text)) [[unlikely]] return Fit::NoMemory;
    static constexpr const char* kNames[] = {"entries", "first id", "last id"};
    for (const char* name : kNames) {
      if (!out_.begin_row() || !out_.add_cell(name) || !cell(item)) [[unlikely]] return Fit::NoMemory;
      (void)items.next(&item);
    }
    if (item.is_list() && PairWalker::fits(item)) {
      ReplyRef consumer, count;
      for (PairWalker walk(item); walk.next(&consumer, &count);) {
        scratch_.clear();
        if (!scratch_.append("consumer ") || !append_display(&scratch_, consumer.text()) || !out_.begin_row() || !out_.add_cell(scratch_.view()) || !cell(count)) [[unlikely]]
          return Fit::NoMemory;
      }
    }
    return Fit::Yes;
  }

  // "# Memory" starts a section, "used_memory:1048576" is a field of it.
  Fit info(const ReplyRef& r) {
    if (r.is_container() || r.is_null()) return Fit::No;
    const bool sections = r.text().starts_with("# ") || r.text().contains(StringView("\n# "));
    if ((sections && !out_.add_column("section", DbType::Text)) || !out_.add_column("field", DbType::Text) || !out_.add_column("value", DbType::Text)) [[unlikely]]
      return Fit::NoMemory;
    StringView rest = r.text(), line, section;
    while (rest.next_token('\n', &line)) {
      line = line.trimmed();
      if (line.starts_with("# ")) {
        section = line.substr(2);
        continue;
      }
      if (line.empty()) continue;
      StringView field = line, value;
      (void)line.split_once(':', &field, &value);
      if (!out_.begin_row() || (sections && !text_cell(section)) || !text_cell(field) || !text_cell(value)) [[unlikely]] return Fit::NoMemory;
    }
    return Fit::Yes;
  }

  Fit clients(const ReplyRef& r) {
    if (r.is_container() || r.is_null()) return Fit::No;
    List<StringView> names(notes_.allocator());
    StringView rest = r.text(), line, token, name, value;
    while (rest.next_token('\n', &line)) {
      StringView words = line.trimmed();
      while (words.next_token(' ', &token)) {
        if (!token.split_once('=', &name, &value) || find(names, name) < names.count()) continue;
        if (names.count() >= kMaxRecordColumns) return Fit::No;
        if (!names.push_back(name)) [[unlikely]] return Fit::NoMemory;
      }
    }
    if (names.count() == 0) return Fit::No;
    for (const StringView& n : names)
      if (!display_column(n, DbType::Text)) [[unlikely]] return Fit::NoMemory;
    rest = r.text();
    while (rest.next_token('\n', &line)) {
      line = line.trimmed();
      if (line.empty()) continue;
      if (!out_.begin_row()) [[unlikely]] return Fit::NoMemory;
      for (const StringView& wanted : names) {
        StringView words = line;
        bool found = false;
        while (!found && words.next_token(' ', &token)) found = token.split_once('=', &name, &value) && name == wanted;
        if (!(found ? text_cell(value) : out_.add_null())) [[unlikely]] return Fit::NoMemory;
      }
    }
    return Fit::Yes;
  }

  Fit lines(const ReplyRef& r) {
    if (r.is_container() || r.is_null()) return Fit::No;
    if (!out_.add_column("value", DbType::Text)) [[unlikely]] return Fit::NoMemory;
    StringView rest = r.text(), line;
    while (rest.next_token('\n', &line)) {
      if (line.ends_with('\r')) line = line.without_suffix(1);
      if (!out_.begin_row() || !text_cell(line)) [[unlikely]] return Fit::NoMemory;
    }
    return Fit::Yes;
  }

  Fit exec(const ReplyRef& r, ArrayView<const StringView> queued) {
    if (!r.is_list() || r.count() != queued.size()) return Fit::No;
    ReplyRef item;
    ColumnType type;
    for (ReplyItems items(r); items.next(&item);) type.see(item);
    if (!out_.add_column("command", DbType::Text) || !out_.add_column("value", type.get())) [[unlikely]] return Fit::NoMemory;
    uint64_t at = 0;
    for (ReplyItems items(r); items.next(&item);)
      if (!out_.begin_row() || !text_cell(queued[at++]) || !cell(item)) [[unlikely]] return Fit::NoMemory;
    return Fit::Yes;
  }

 private:
  static Fit done(bool ok) { return ok ? Fit::Yes : Fit::NoMemory; }

  static uint64_t find(const List<StringView>& names, StringView name) {
    uint64_t i = 0;
    while (i < names.count() && names[i] != name) ++i;
    return i;
  }

  bool display_column(StringView name, DbType type) {
    scratch_.clear();
    return append_display(&scratch_, name) && out_.add_column(scratch_.view(), type);
  }

  bool text_cell(StringView text) {
    scratch_.clear();
    return append_display(&scratch_, text) && out_.add_cell(scratch_.view());
  }

  bool cell(const ReplyRef& r) {
    if (r.is_null()) return out_.add_null();
    scratch_.clear();
    const bool ok = r.is_container() ? inline_text(&scratch_, r) : r.type() == ReplyType::Error ? scratch_.append("(error) ") && append_display(&scratch_, r.text()) : append_display(&scratch_, r.text());
    return ok && out_.add_cell(scratch_.view());
  }

  bool grid_row(const ReplyRef& r, uint32_t width) {
    uint32_t at = 0;
    ReplyRef value;
    if (r.is_list())
      for (ReplyItems values(r); values.next(&value); ++at)
        if (!cell(value)) [[unlikely]] return false;
    for (; at < width; ++at)
      if (!out_.add_null()) [[unlikely]] return false;
    return true;
  }

  // The cells of one record, in the order of `names`.
  bool field_cells(const ReplyRef& record, const List<StringView>& names) {
    ReplyRef field, value;
    for (const StringView& name : names) {
      bool found = false;
      if (record.is_container())
        for (PairWalker walk(record); !found && walk.next(&field, &value);) found = field.text() == name;
      if (!(found ? cell(value) : out_.add_null())) [[unlikely]] return false;
    }
    return true;
  }

  // A value inside a cell: [a, b], {a: b}; words that would be ambiguous there are quoted. (ReplyParser::kMaxDepth limits how deep this goes.)
  static bool inline_text(String* out, const ReplyRef& r) {
    if (r.is_null()) return out->append("(nil)");
    if (!r.is_container()) {
      if (r.type() == ReplyType::Error) return out->append("(error) ") && append_display(out, r.text());
      bool plain = !r.text().empty() && is_readable_text(r.text());
      for (const char c : r.text()) plain = plain && c != ',' && c != '[' && c != ']' && c != '{' && c != '}' && c != '"' && c != '\n' && c != '\r' && c != '\t';
      return plain ? out->append(r.text()) : append_quoted(out, r.text(), true);
    }
    const bool map = r.type() == ReplyType::Map;
    if (!out->push_back(map ? '{' : '[')) [[unlikely]] return false;
    uint64_t n = 0;
    ReplyRef item;
    for (ReplyItems items(r); items.next(&item); ++n)
      if ((n && !out->append(map && n % 2 ? ": " : ", ")) || !inline_text(out, item)) [[unlikely]] return false;
    return out->push_back(map ? '}' : ']');
  }

  Fit note_cursor(const ReplyRef& cursor) {
    const bool end = cursor.text() == StringView("0") || cursor.text() == StringView("0-0");
    return done(notes_.append("next cursor: ") && append_display(&notes_, cursor.text()) && notes_.append(end ? " (there is no more)\n" : "\n"));
  }

  // Is this a stream entry, [id, [field, value, ...]]? (One that was deleted has no fields: nil.)
  static bool is_entry(const ReplyRef& r, ReplyRef* id, ReplyRef* fields) {
    if (!r.is_list() || r.count() != 2) return false;
    ReplyItems two(r);
    return two.next(id) && two.next(fields) && !id->is_container() && (fields->is_null() || (fields->is_container() && fields->count() % 2 == 0));
  }

  // Calls fn(stream, id, fields) for each entry of a list of entries, or of each stream's list. False as soon as one is not an entry or fn says so.
  template <class Fn>
  static bool each_entry(const ReplyRef& r, bool streams, Fn&& fn) {
    ReplyRef stream, entries, entry, id, fields;
    auto all = [&](const ReplyRef& of) {
      for (ReplyItems items(of); items.next(&entry);)
        if (!is_entry(entry, &id, &fields) || !fn(stream, id, fields)) return false;
      return true;
    };
    if (!streams) return all(r);
    for (PairWalker walk(r); walk.next(&stream, &entries);)
      if (!all(entries)) return false;
    return true;
  }

  Fit entry_table(const ReplyRef& r, bool streams) {
    if (!streams && !r.is_list()) return Fit::No;
    List<StringView> names(notes_.allocator());
    bool wide = true, memory = true;   // wide: a column for each field
    const bool entries = each_entry(r, streams, [&](const ReplyRef&, const ReplyRef&, const ReplyRef& fields) {
      if (fields.is_null() || !wide) return true;
      ReplyRef field, value;
      uint64_t seen = 0, distinct = 0;
      for (PairWalker walk(fields); walk.next(&field, &value); ++seen) {
        if (field.is_container()) return false;
        const uint64_t at = find(names, field.text());
        if (at == names.count()) {
          if (names.count() >= kMaxFieldColumns) {
            wide = false;
            return true;
          }
          memory = names.push_back(field.text());
          if (!memory) [[unlikely]] return false;
        }
        // The first place this field has in the entry: a field that is there twice would lose a value in a wide table.
        ReplyRef other, other_value;
        uint64_t first = 0;
        for (PairWalker again(fields); again.next(&other, &other_value) && other.text() != field.text();) ++first;
        distinct += first == seen;
      }
      wide = distinct == seen;
      return true;
    });
    if (!memory) [[unlikely]] return Fit::NoMemory;
    if (!entries) return Fit::No;
    if ((streams && !out_.add_column("stream", DbType::Text)) || !out_.add_column("id", DbType::Text)) [[unlikely]] return Fit::NoMemory;
    if (wide) {
      for (const StringView& name : names)
        if (!display_column(name, DbType::Text)) [[unlikely]] return Fit::NoMemory;
    } else if (!out_.add_column("field", DbType::Text) || !out_.add_column("value", DbType::Text)) [[unlikely]] {
      return Fit::NoMemory;
    }
    return done(each_entry(r, streams, [&](const ReplyRef& stream, const ReplyRef& id, const ReplyRef& fields) {
      if (wide) return out_.begin_row() && (!streams || cell(stream)) && cell(id) && field_cells(fields, names);
      if (fields.is_null()) return out_.begin_row() && (!streams || cell(stream)) && cell(id) && out_.add_null() && out_.add_null();
      ReplyRef field, value;
      for (PairWalker walk(fields); walk.next(&field, &value);)
        if (!out_.begin_row() || (streams && !cell(stream)) || !cell(id) || !cell(field) || !cell(value)) [[unlikely]] return false;
      return true;
    }));
  }

  TextResultSet& out_;
  String& notes_;
  String scratch_;
};

// Is `option` among the words behind the keys (a key may be called WITHSCORES)?
bool has_option(ArrayView<const StringView> words, const char* option) {
  uint64_t from = 2;
  if (words[0].equals_ignore_case("ZINTER") || words[0].equals_ignore_case("ZUNION") || words[0].equals_ignore_case("ZDIFF")) {
    uint64_t keys = 0;
    if (words.size() < 2 || !words[1].parse_uint(&keys) || keys >= words.size()) return false;
    from = 2 + keys;
  }
  for (uint64_t i = from; i < words.size(); ++i)
    if (words[i].equals_ignore_case(option)) return true;
  return false;
}
}  // namespace

bool shape_reply(ArrayView<const StringView> words, const Reply& reply, ArrayView<const StringView> queued, TextResultSet* out, String* notes) {
  using Fit = Shaper::Fit;
  if (words.empty() || reply.empty()) return true;
  Shaper shaper(out, notes);
  const ReplyRef r(reply);
  CommandShape wanted{"", "", Shape::Plain, ""};
  for (const CommandShape& s : kShapes) {
    if (!words[0].equals_ignore_case(s.command) || (s.sub[0] && (words.size() < 2 || !words[1].equals_ignore_case(s.sub)))) continue;
    wanted = s;
    break;
  }
  Fit fit = Fit::No;
  if (r.type() != ReplyType::Status) {   // (a status is the answer of a command that was only put in a transaction's queue)
    switch (wanted.shape) {
      case Shape::Plain: break;
      case Shape::Pairs: fit = shaper.pairs(r, "field", "value", false); break;
      case Shape::Scores: fit = shaper.pairs(r, "member", "score", true); break;
      case Shape::ScoresIfAsked: if (has_option(words, "WITHSCORES")) fit = shaper.pairs(r, "member", "score", true); break;
      case Shape::ValuesIfAsked: if (has_option(words, "WITHVALUES")) fit = shaper.pairs(r, "field", "value", false); break;
      case Shape::IndexIfAsked: if (has_option(words, "IDX")) fit = shaper.pairs(r, "field", "value", false); break;
      case Shape::Records: fit = shaper.records(r, true); break;
      case Shape::Grid: fit = shaper.grid(r, wanted.columns); break;
      case Shape::Row: fit = shaper.row(r, wanted.columns); break;
      case Shape::KeyItems: fit = shaper.key_items(r, false); break;
      case Shape::KeyScores: fit = shaper.key_items(r, true); break;
      case Shape::Scan: case Shape::ScanPairs: case Shape::ScanScores:
        fit = shaper.scan(r, wanted.shape == Shape::ScanPairs && has_option(words, "NOVALUES") ? Shape::Scan : wanted.shape, wanted.shape == Shape::ScanPairs ? "field" : wanted.columns);
        break;
      case Shape::Entries: fit = shaper.entries(r); break;
      case Shape::StreamEntries: fit = shaper.stream_entries(r); break;
      case Shape::AutoClaim: fit = shaper.auto_claim(r); break;
      case Shape::Pending: fit = shaper.pending(r); break;
      case Shape::Info: fit = shaper.info(r); break;
      case Shape::Clients: fit = shaper.clients(r); break;
      case Shape::Lines: fit = shaper.lines(r); break;
      case Shape::Exec: fit = shaper.exec(r, queued); break;
    }
  }
  if (fit == Fit::No) fit = shaper.plain(r);
  return fit == Fit::Yes;
}

bool counts_changes(StringView command) {
  static constexpr const char* kCommands[] = {"DEL",  "UNLINK", "HSET", "HSETNX", "HDEL",  "SADD",   "SREM",    "SMOVE",   "ZADD",   "ZREM",   "ZREMRANGEBYRANK", "ZREMRANGEBYSCORE", "ZREMRANGEBYLEX",
                                             "LREM", "XDEL",   "XTRIM", "XACK",  "EXPIRE", "PEXPIRE", "EXPIREAT", "PEXPIREAT", "PERSIST", "RENAMENX", "SETNX", "MSETNX", "COPY", "MOVE", "PFADD", "GEOADD", "TOUCH"};
  for (const char* c : kCommands)
    if (command.equals_ignore_case(c)) return true;
  return false;
}

}  // namespace database::redis
