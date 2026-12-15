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
#include "Database/Mongo/MongoCommands.hpp"

namespace database::mongo {

namespace {

// How an option of the shell travels: under which name, and as what.
enum class As : uint8_t { Any, Document, Integer, Flag, Text, List };
struct Option {
  const char* shell;
  const char* command;
  As as;
};

constexpr Option kFindOptions[] = {
    {"projection", "projection", As::Document}, {"project", "projection", As::Document}, {"sort", "sort", As::Any}, {"limit", "limit", As::Integer}, {"skip", "skip", As::Integer}, {"hint", "hint", As::Any},
    {"batchSize", "batchSize", As::Integer}, {"maxTimeMS", "maxTimeMS", As::Integer}, {"collation", "collation", As::Document}, {"comment", "comment", As::Any}, {"min", "min", As::Document},
    {"max", "max", As::Document}, {"returnKey", "returnKey", As::Flag}, {"showRecordId", "showRecordId", As::Flag}, {"allowDiskUse", "allowDiskUse", As::Flag}, {"let", "let", As::Document},
    {"readConcern", "readConcern", As::Any}, {"noCursorTimeout", "noCursorTimeout", As::Flag}, {"allowPartialResults", "allowPartialResults", As::Flag},
};
constexpr Option kAggregateOptions[] = {
    {"allowDiskUse", "allowDiskUse", As::Flag}, {"maxTimeMS", "maxTimeMS", As::Integer}, {"hint", "hint", As::Any}, {"comment", "comment", As::Any}, {"collation", "collation", As::Document}, {"let", "let", As::Document},
    {"bypassDocumentValidation", "bypassDocumentValidation", As::Flag}, {"readConcern", "readConcern", As::Any}, {"writeConcern", "writeConcern", As::Document},
};
constexpr Option kCountOptions[] = {
    {"limit", "limit", As::Integer}, {"skip", "skip", As::Integer}, {"hint", "hint", As::Any}, {"maxTimeMS", "maxTimeMS", As::Integer}, {"collation", "collation", As::Document}, {"readConcern", "readConcern", As::Any},
    {"comment", "comment", As::Any},
};
constexpr Option kDistinctOptions[] = {{"maxTimeMS", "maxTimeMS", As::Integer}, {"collation", "collation", As::Document}, {"readConcern", "readConcern", As::Any}, {"comment", "comment", As::Any}, {"hint", "hint", As::Any}};
// What belongs to a whole write command ...
constexpr Option kWriteOptions[] = {
    {"ordered", "ordered", As::Flag}, {"writeConcern", "writeConcern", As::Document}, {"bypassDocumentValidation", "bypassDocumentValidation", As::Flag}, {"let", "let", As::Document}, {"comment", "comment", As::Any},
    {"maxTimeMS", "maxTimeMS", As::Integer},
};
// ... and to the one change in it.
constexpr Option kUpdateOptions[] = {{"upsert", "upsert", As::Flag}, {"collation", "collation", As::Document}, {"arrayFilters", "arrayFilters", As::List}, {"hint", "hint", As::Any}, {"sort", "sort", As::Document}};
constexpr Option kDeleteOptions[] = {{"collation", "collation", As::Document}, {"hint", "hint", As::Any}};
constexpr Option kFindAndModifyOptions[] = {
    {"projection", "fields", As::Document}, {"sort", "sort", As::Document}, {"upsert", "upsert", As::Flag}, {"arrayFilters", "arrayFilters", As::List}, {"collation", "collation", As::Document}, {"hint", "hint", As::Any},
    {"maxTimeMS", "maxTimeMS", As::Integer}, {"writeConcern", "writeConcern", As::Document}, {"bypassDocumentValidation", "bypassDocumentValidation", As::Flag}, {"let", "let", As::Document}, {"comment", "comment", As::Any},
};

// Calls on db. A collection with one of these names needs db.getCollection("...").
constexpr const char* kDatabaseCalls[] = {"getCollection", "getSiblingDB", "getCollectionNames", "getCollectionInfos", "createCollection", "createView", "runCommand", "adminCommand", "dropDatabase", "getName", "stats",
                                          "version", "serverStatus", "hostInfo", "hello", "currentOp", "killOp", "aggregate", "getUsers", "getMongo", "auth", "help", "watch", "toString", "constructor"};

bool is(StringView name, const char* a, const char* b = "", const char* c = "") { return name == StringView(a) || (b[0] && name == StringView(b)) || (c[0] && name == StringView(c)); }

// The fields of a command in the order they were set; one set again takes the new value.
class Fields {
 public:
  explicit Fields(allocators::IAllocator& allocator) : fields_(allocator) {}
  struct Field {
    StringView name;
    BsonValue value;        // (a view of the statement's arguments)
    int64_t integer = 0;    // with value.type End: a number
  };
  [[nodiscard]] bool set(const Field& field) {
    for (Field& f : fields_) {
      if (f.name != field.name) continue;
      f = field;
      return true;
    }
    return fields_.push_back(field);
  }
  const Field* get(StringView name) const {
    for (const Field& f : fields_)
      if (f.name == name) return &f;
    return nullptr;
  }
  void remove(StringView name) {
    for (uint64_t i = fields_.count(); i > 0; --i)
      if (fields_[i - 1].name == name) (void)fields_.remove_at(i - 1);
  }
  void write(BsonWriter* w) const {
    for (const Field& f : fields_) {
      if (f.value.type == BsonType::End) w->put_int64(f.name, f.integer);
      else w->put(f.name, f.value);
    }
  }

 private:
  List<Field> fields_;
};

class Builder {
 public:
  Builder(const MongoStatement& statement, StringView current, const MongoClock& clock, MongoCommand* out, DbError* error)
      : s_(statement), clock_(clock), out_(*out), error_(*error), w_(&out->body), allocator_(out->database.allocator()), database_(statement.database.empty() ? current : statement.database.view()) {}

  DbStatus build() {
    if (!out_.database.assign(database_)) [[unlikely]] return no_memory();
    switch (s_.kind) {
      case MongoStatement::Kind::Current: return text(database_);
      case MongoStatement::Kind::Show: return show();
      case MongoStatement::Kind::Use: return refuse("use is not a command of the server");
      case MongoStatement::Kind::Command: {
        BsonValue document;
        if (!arg(0, &document) || !document.is_document()) [[unlikely]] return refuse("a command is a document");
        return plain(document);
      }
      case MongoStatement::Kind::Calls: break;
    }
    if (s_.calls.count() == 0) [[unlikely]] return refuse("there is nothing to call");
    return s_.collection.empty() ? database_call() : collection_call();
  }

 private:
  // --- What can go wrong
  DbStatus refuse(StringView why) {
    if (error_.status == DbStatus::Ok) error_.set(DbStatus::InvalidArgument, why);
    return error_.status;
  }
  DbStatus refuse_call(StringView name, StringView why) {
    if (error_.status != DbStatus::Ok) return error_.status;
    error_.set(DbStatus::InvalidArgument, name);
    error_.message.append("()");
    error_.message.append(why);
    return DbStatus::InvalidArgument;
  }
  DbStatus no_memory() {
    error_.set(DbStatus::OutOfMemory, "out of memory");
    return DbStatus::OutOfMemory;
  }
  // The command is written: label and answer, and whether all of it fitted.
  DbStatus finish(uint64_t start, Answer answer, StringView field = StringView(), StringView label = StringView()) {
    w_.end(start);
    out_.answer = answer;
    if (!w_.ok() || !out_.field.assign(field) || !out_.label.assign(label.empty() ? name() : label)) [[unlikely]] return no_memory();
    return DbStatus::Ok;
  }
  DbStatus text(StringView value) {
    out_.answer = Answer::Text;
    return out_.text.assign(value) && out_.label.assign("db") ? DbStatus::Ok : no_memory();
  }

  // --- Arguments of the first call
  StringView name() const { return s_.calls.count() ? s_.calls[0].name.view() : StringView(); }
  uint32_t arguments() const { return bson_count(s_.arguments_of(s_.calls[0])); }
  static bool arg_of(const BsonValue& list, uint32_t index, BsonValue* out) {
    BsonReader reader(list);
    BsonElement e;
    for (uint32_t i = 0; reader.next(&e); ++i) {
      if (i != index) continue;
      *out = e.value;
      return true;
    }
    return false;
  }
  bool arg(uint32_t index, BsonValue* out) const { return arg_of(s_.arguments_of(s_.calls[0]), index, out); }
  // An argument that must be a document when it is there (null and undefined count as not there). False when it is something else.
  bool document_arg(uint32_t index, BsonValue* out, bool* there) const {
    BsonValue v;
    *there = arg(index, &v) && !v.is_null();
    if (*there) *out = v;
    return !*there || v.is_document();
  }
  bool no_more_than(uint32_t count) {
    if (arguments() <= count) return true;
    refuse_call(name(), " has too many arguments");
    return false;
  }
  bool only_this_call() {
    if (s_.calls.count() == 1) return true;
    refuse_call(s_.calls[1].name.view(), " cannot follow here");
    return false;
  }

  // --- Options
  bool set_option(const Option& o, const BsonValue& value, Fields* fields) {
    Fields::Field f{StringView(o.command), value, 0};
    bool good = true;
    switch (o.as) {
      case As::Any: break;
      case As::Document: good = value.is_document(); break;
      case As::List: good = value.is_array(); break;
      case As::Text: good = value.type == BsonType::String; break;
      case As::Flag: good = value.type == BsonType::Boolean || value.get_int(&f.integer); break;
      case As::Integer:
        good = value.type != BsonType::Boolean && value.get_int(&f.integer);
        f.value = BsonValue();
        break;
    }
    if (!good) {
      error_.set(DbStatus::InvalidArgument, o.shell);
      error_.message.append(o.as == As::Document ? " must be a document" : o.as == As::List ? " must be a list" : o.as == As::Text ? " must be a text" : o.as == As::Flag ? " must be true or false" : " must be a whole number");
      return false;
    }
    return fields->set(f) || (no_memory(), false);
  }
  template <uint64_t N>
  static const Option* find_option(const Option (&options)[N], StringView name) {
    for (const Option& o : options)
      if (name == StringView(o.shell)) return &o;
    return nullptr;
  }
  // Sorts the options of argument `index` into those of the command and those of the change in it. False for one that neither knows.
  template <uint64_t N, uint64_t M>
  bool read_options(uint32_t index, const Option (&whole)[N], Fields* fields, const Option (&inner)[M], Fields* inner_fields) {
    BsonValue options;
    bool there;
    if (!document_arg(index, &options, &there)) return refuse_call(name(), " takes its options as a document"), false;
    if (!there) return true;
    BsonReader reader(options);
    BsonElement e;
    while (reader.next(&e)) {
      if (e.value.type == BsonType::Undefined) continue;
      const Option* o = find_option(whole, e.name);
      const Option* i = o ? nullptr : find_option(inner, e.name);
      if (!o && !i) {
        error_.set(DbStatus::InvalidArgument, name());
        error_.message.append("() has no option ");
        error_.message.append(e.name);
        return false;
      }
      if (!set_option(o ? *o : *i, e.value, o ? fields : inner_fields)) return false;
    }
    return true;
  }
  template <uint64_t N>
  bool read_options(uint32_t index, const Option (&whole)[N], Fields* fields) {
    return read_options(index, whole, fields, whole, fields);
  }

  // Starts a command on the collection.
  uint64_t begin(StringView command) {
    const uint64_t start = w_.begin();
    w_.put_string(command, s_.collection.view());
    return start;
  }
  void put_document(StringView field, const BsonValue& document, bool there) {
    if (there) w_.put(field, document);
    else w_.end(w_.begin(field));
  }

  // --- Commands that are written out
  DbStatus plain(const BsonValue& document) {
    BsonReader reader(document);
    BsonElement first;
    if (!reader.next(&first)) return refuse("a command is a document with the command's name first: {ping: 1}");
    const uint64_t start = w_.begin();
    w_.put_elements_of(document.bytes);
    return finish(start, Answer::Whole, StringView(), first.name);
  }
  DbStatus simple(StringView command, Answer answer, StringView field = StringView(), bool admin = false) {
    if (!only_this_call()) return error_.status;
    if (admin && !out_.database.assign("admin")) [[unlikely]] return no_memory();
    const uint64_t start = w_.begin();
    w_.put_int32(command, 1);
    return finish(start, answer, field);
  }
  DbStatus list_collections(bool names_only, StringView columns, StringView label) {
    BsonValue filter;
    bool there = false;
    if (!names_only && s_.calls.count() && !document_arg(0, &filter, &there)) return refuse_call(name(), " takes a filter document");
    const uint64_t start = w_.begin();
    w_.put_int32("listCollections", 1);
    if (there) w_.put("filter", filter);
    if (names_only) {
      w_.put_bool("nameOnly", true);
      w_.put_bool("authorizedCollections", true);
    }
    return out_.columns.assign(columns) ? finish(start, Answer::Cursor, StringView(), label) : no_memory();
  }

  DbStatus show() {
    const StringView what = s_.name.view();
    if (is(what, "collections", "tables")) return list_collections(true, "name,type", "show collections");
    const uint64_t start = w_.begin();
    if (is(what, "dbs", "databases")) {
      w_.put_int32("listDatabases", 1);
      return out_.database.assign("admin") ? finish(start, Answer::List, "databases", "show dbs") : no_memory();
    }
    if (is(what, "users")) {
      w_.put_int32("usersInfo", 1);
      return finish(start, Answer::List, "users", "show users");
    }
    if (is(what, "roles")) {
      w_.put_int32("rolesInfo", 1);
      w_.put_bool("showBuiltinRoles", true);
      return finish(start, Answer::List, "roles", "show roles");
    }
    return refuse("show knows dbs, collections, users and roles");
  }

  // --- Calls on the database
  DbStatus database_call() {
    const StringView n = name();
    BsonValue v;
    if (is(n, "aggregate")) return aggregate();
    if (!only_this_call()) return error_.status;
    if (is(n, "runCommand", "adminCommand")) {
      if (is(n, "adminCommand") && !out_.database.assign("admin")) [[unlikely]] return no_memory();
      if (!arg(0, &v) || (!v.is_document() && v.type != BsonType::String)) return refuse_call(n, " takes a command document");
      if (v.is_document()) return plain(v);
      const uint64_t start = w_.begin();
      w_.put_int32(v.string(), 1);
      return finish(start, Answer::Whole, StringView(), v.string());
    }
    if (is(n, "getCollectionNames")) return list_collections(true, "name", n);
    if (is(n, "getCollectionInfos")) return list_collections(false, "", n);
    if (is(n, "createCollection")) return create_collection();
    if (is(n, "createView")) return create_view();
    if (is(n, "getName")) return text(database_);
    if (is(n, "dropDatabase")) return no_more_than(0) ? simple("dropDatabase", Answer::Done) : error_.status;
    if (is(n, "stats")) return simple("dbStats", Answer::Whole);
    if (is(n, "version")) return simple("buildInfo", Answer::Value, "version");
    if (is(n, "serverStatus")) return simple("serverStatus", Answer::Whole, StringView(), true);
    if (is(n, "hostInfo")) return simple("hostInfo", Answer::Whole, StringView(), true);
    if (is(n, "hello")) return simple("hello", Answer::Whole);
    if (is(n, "currentOp")) return simple("currentOp", Answer::List, "inprog", true);
    if (is(n, "getUsers")) return simple("usersInfo", Answer::List, "users");
    if (is(n, "killOp")) {
      if (!arg(0, &v) || !out_.database.assign("admin")) return refuse_call(n, " takes the number of an operation");
      const uint64_t start = w_.begin();
      w_.put_int32("killOp", 1);
      w_.put("op", v);
      return finish(start, Answer::Whole);
    }
    return refuse_call(n, " is not a call on a database that is known here");
  }

  DbStatus create_collection() {
    BsonValue v, options;
    bool there;
    if (!arg(0, &v) || v.type != BsonType::String || v.string().empty() || !document_arg(1, &options, &there)) return refuse_call(name(), " takes a name and a document of options");
    const uint64_t start = w_.begin();
    w_.put("create", v);
    if (there) w_.put_elements_of(options.bytes);
    return finish(start, Answer::Done);
  }
  DbStatus create_view() {
    BsonValue v, source, pipeline, options;
    bool there;
    if (!arg(0, &v) || v.type != BsonType::String || !arg(1, &source) || source.type != BsonType::String || !document_arg(3, &options, &there)) return refuse_call(name(), " takes a name, a collection, a pipeline and options");
    const bool given = arg(2, &pipeline) && !pipeline.is_null();
    if (given && !pipeline.is_container()) return refuse_call(name(), " takes its pipeline as a list");
    const uint64_t start = w_.begin();
    w_.put("create", v);
    w_.put("viewOn", source);
    if (given && pipeline.is_array()) {
      w_.put("pipeline", pipeline);
    } else {   // (a single stage may stand for itself)
      const uint64_t list = w_.begin("pipeline", BsonType::Array);
      if (given) w_.put("0", pipeline);
      w_.end(list);
    }
    if (there) w_.put_elements_of(options.bytes);
    return finish(start, Answer::Done);
  }

  // --- Calls on a collection
  DbStatus collection_call() {
    const StringView n = name();
    if (is(n, "find", "findOne")) return find();
    if (is(n, "aggregate")) return aggregate();
    if (!only_this_call()) return error_.status;
    if (is(n, "countDocuments")) return count_documents();
    if (is(n, "estimatedDocumentCount", "count")) return count();
    if (is(n, "distinct")) return distinct();
    if (is(n, "insertOne", "insertMany", "insert")) return insert();
    if (is(n, "updateOne", "updateMany", "replaceOne")) return update();
    if (is(n, "deleteOne", "deleteMany", "remove")) return remove();
    if (is(n, "findOneAndUpdate", "findOneAndReplace", "findOneAndDelete")) return find_and_modify();
    if (is(n, "createIndex", "createIndexes")) return create_indexes();
    if (is(n, "dropIndex", "dropIndexes")) return drop_indexes();
    if (is(n, "getIndexes", "getIndices")) {
      if (!no_more_than(0)) return error_.status;
      return finish(begin("listIndexes"), Answer::Cursor);
    }
    if (is(n, "drop")) return finish(begin("drop"), Answer::Done);
    if (is(n, "stats")) return finish(begin("collStats"), Answer::Whole);
    if (is(n, "validate")) return finish(begin("validate"), Answer::Whole);
    if (is(n, "renameCollection")) return rename();
    return refuse_call(n, " is not a call on a collection that is known here");
  }

  DbStatus find() {
    const bool one = is(name(), "findOne");
    if (!no_more_than(3)) return error_.status;
    Fields fields(allocator_);
    BsonValue filter, projection;
    bool filtered, projected;
    if (!document_arg(0, &filter, &filtered) || !document_arg(1, &projection, &projected)) return refuse_call(name(), " takes a filter and a projection, as documents");
    if (projected && !fields.set({"projection", projection, 0})) [[unlikely]] return no_memory();
    if (!read_options(2, kFindOptions, &fields)) return error_.status;
    bool explain = false, count = false, limited = false;
    StringView verbosity = "queryPlanner";
    for (uint64_t i = 1; i < s_.calls.count(); ++i) {
      const StringView n = s_.calls[i].name.view();
      const BsonValue list = s_.arguments_of(s_.calls[i]);
      const uint32_t given = bson_count(list);
      BsonValue v;
      (void)arg_of(list, 0, &v);
      if (count || explain) return refuse_call(n, " cannot follow here");
      if (is(n, "toArray", "pretty") && given == 0) continue;
      if (is(n, "explain") && given <= 1) {
        if (!explain_verbosity(v, &verbosity)) return error_.status;
        explain = true;
        continue;
      }
      if (is(n, "count", "size", "itcount") && !one) {   // (count() does not look at limit and skip unless it is told to)
        count = true;
        limited = !is(n, "count") || v.truth();
        continue;
      }
      const Option* o = find_option(kFindOptions, n);
      if (!o || one || is(n, "let", "readConcern")) return refuse_call(n, " is not a call on the result of find() that is known here");
      if (o->as == As::Flag && given == 0) {
        if (!fields.set({StringView(o->command), BsonValue{BsonType::Boolean, kYes}, 0})) [[unlikely]] return no_memory();
        continue;
      }
      if (given != 1) return refuse_call(n, " takes one value");
      if (!set_option(*o, v, &fields)) return error_.status;
    }
    if (count) {
      static constexpr const char* kNotCounted[] = {"projection", "sort", "batchSize", "min", "max", "returnKey", "showRecordId", "allowDiskUse", "noCursorTimeout", "allowPartialResults", "let"};
      for (const char* other : kNotCounted) fields.remove(other);
      if (!limited) fields.remove("limit"), fields.remove("skip");
      const uint64_t start = begin("count");
      put_document("query", filter, filtered);
      fields.write(&w_);
      return finish(start, Answer::Value, "n", "count");
    }
    // A negative limit asks for that many documents at once.
    bool single = one;
    const Fields::Field* limit = fields.get("limit");
    int64_t rows = one ? 1 : limit ? limit->integer : 0;
    if (rows < 0) {
      if (rows == INT64_MIN) return refuse("limit is out of range");
      rows = -rows;
      single = true;
    }
    if (rows && !fields.set({"limit", BsonValue(), rows})) [[unlikely]] return no_memory();
    const uint64_t outer = explain ? w_.begin() : 0;
    const uint64_t start = explain ? w_.begin("explain") : w_.begin();
    w_.put_string("find", s_.collection.view());
    put_document("filter", filter, filtered);
    fields.write(&w_);
    if (single) w_.put_bool("singleBatch", true);
    if (!explain) return finish(start, Answer::Cursor);
    w_.end(start);
    w_.put_string("verbosity", verbosity);
    return finish(outer, Answer::Whole, StringView(), "explain");
  }

  bool explain_verbosity(const BsonValue& v, StringView* verbosity) {
    if (v.type == BsonType::String) *verbosity = v.string();
    else if (v.type == BsonType::Boolean) *verbosity = v.truth() ? "allPlansExecution" : "queryPlanner";
    else if (!v.is_null()) return refuse_call("explain", " takes \"queryPlanner\", \"executionStats\" or \"allPlansExecution\""), false;
    return true;
  }

  DbStatus aggregate() {
    Fields fields(allocator_);
    const BsonValue list = s_.arguments_of(s_.calls[0]);
    BsonValue pipeline;
    const bool as_list = arg(0, &pipeline) && pipeline.is_array();
    if (as_list ? !no_more_than(2) || !read_options(1, kAggregateOptions, &fields) : false) return error_.status;
    BsonReader stages(as_list ? pipeline : list);
    BsonElement e;
    while (stages.next(&e))
      if (!e.value.is_document()) return refuse_call(name(), " takes a list of stages, each a document");
    bool explain = false;
    int64_t batch = 0;
    StringView verbosity = "queryPlanner";
    for (uint64_t i = 1; i < s_.calls.count(); ++i) {
      const StringView n = s_.calls[i].name.view();
      BsonValue v;
      const uint32_t given = bson_count(s_.arguments_of(s_.calls[i]));
      (void)arg_of(s_.arguments_of(s_.calls[i]), 0, &v);
      if (explain) return refuse_call(n, " cannot follow here");
      if (is(n, "toArray", "pretty") && given == 0) continue;
      if (is(n, "explain") && given <= 1) {
        if (!explain_verbosity(v, &verbosity)) return error_.status;
        explain = true;
        continue;
      }
      if (is(n, "batchSize") && v.get_int(&batch) && batch > 0 && batch <= INT32_MAX) continue;
      const Option* o = find_option(kAggregateOptions, n);
      if (!o || given > 1) return refuse_call(n, " is not a call on the result of aggregate() that is known here");
      if (given == 0 && o->as != As::Flag) return refuse_call(n, " takes one value");
      if (!set_option(*o, given ? v : BsonValue{BsonType::Boolean, kYes}, &fields)) return error_.status;
    }
    const uint64_t outer = explain ? w_.begin() : 0;
    const uint64_t start = explain ? w_.begin("explain") : w_.begin();
    if (s_.collection.empty()) w_.put_int32("aggregate", 1);
    else w_.put_string("aggregate", s_.collection.view());
    w_.put("pipeline", as_list ? pipeline : list);
    const uint64_t cursor = w_.begin("cursor");
    if (batch) w_.put_int32("batchSize", static_cast<int32_t>(batch));
    w_.end(cursor);
    fields.write(&w_);
    if (!explain) return finish(start, Answer::Cursor);
    w_.end(start);
    w_.put_string("verbosity", verbosity);
    return finish(outer, Answer::Whole, StringView(), "explain");
  }

  DbStatus count_documents() {
    Fields fields(allocator_);
    BsonValue filter;
    bool there;
    if (!no_more_than(2)) return error_.status;
    if (!document_arg(0, &filter, &there)) return refuse_call(name(), " takes a filter document");
    if (!read_options(1, kCountOptions, &fields)) return error_.status;
    const Fields::Field *skip = fields.get("skip"), *limit = fields.get("limit");
    const int64_t skipped = skip ? skip->integer : 0, most = limit ? limit->integer : 0;
    fields.remove("skip");
    fields.remove("limit");
    const uint64_t start = begin("aggregate");
    const uint64_t pipeline = w_.begin("pipeline", BsonType::Array);
    uint32_t n = 0;
    const char* const kIndex[] = {"0", "1", "2", "3"};
    auto stage = [&](auto&& fill) {
      const uint64_t s = w_.begin(kIndex[n++]);
      fill();
      w_.end(s);
    };
    stage([&] { put_document("$match", filter, there); });
    if (skipped) stage([&] { w_.put_int64("$skip", skipped); });
    if (most) stage([&] { w_.put_int64("$limit", most); });
    stage([&] {
      const uint64_t group = w_.begin("$group");
      w_.put_int32("_id", 1);
      const uint64_t sum = w_.begin("n");
      w_.put_int32("$sum", 1);
      w_.end(sum);
      w_.end(group);
    });
    w_.end(pipeline);
    w_.end(w_.begin("cursor"));
    fields.write(&w_);
    return finish(start, Answer::Counted);
  }

  DbStatus count() {
    const bool estimated = is(name(), "estimatedDocumentCount");
    Fields fields(allocator_);
    BsonValue query;
    bool there = false;
    if (!no_more_than(estimated ? 1 : 2)) return error_.status;
    if (!estimated && !document_arg(0, &query, &there)) return refuse_call(name(), " takes a filter document");
    if (!read_options(estimated ? 0 : 1, kCountOptions, &fields)) return error_.status;
    const uint64_t start = begin("count");
    if (there) w_.put("query", query);
    fields.write(&w_);
    return finish(start, Answer::Value, "n");
  }

  DbStatus distinct() {
    Fields fields(allocator_);
    BsonValue key, query;
    bool there;
    if (!no_more_than(3)) return error_.status;
    if (!arg(0, &key) || key.type != BsonType::String || !document_arg(1, &query, &there)) return refuse_call(name(), " takes the name of a field and a filter");
    if (!read_options(2, kDistinctOptions, &fields)) return error_.status;
    const uint64_t start = begin("distinct");
    w_.put("key", key);
    put_document("query", query, there);
    fields.write(&w_);
    return finish(start, Answer::List, "values");
  }

  // Notes the _id of a document that is inserted; one that has none gets a new one in front (the server would do so too, but not say which).
  bool insert_document(uint32_t index, const BsonValue& document) {
    BsonValue id;
    uint8_t made[12];
    const bool has = bson_find(document, "_id", &id);
    if (!has) {
      if (!new_object_id(clock_, made)) {
        w_.put_indexed(index, document);
        return true;
      }
      id = BsonValue{BsonType::ObjectId, ConstByteView(made, 12)};
    }
    if (!out_.notes.append("inserted _id: ") || !append_json(&out_.notes, id) || !out_.notes.push_back('\n')) [[unlikely]] return false;
    if (has) {
      w_.put_indexed(index, document);
      return true;
    }
    ByteBuffer whole(allocator_);
    BsonWriter w(&whole);
    const uint64_t start = w.begin();
    w.put("_id", id);
    w.put_elements_of(document.bytes);
    w.end(start);
    w_.put_indexed(index, BsonValue{BsonType::Document, whole.view()});
    return w.ok();
  }

  DbStatus insert() {
    Fields fields(allocator_);
    BsonValue v;
    if (!no_more_than(2)) return error_.status;
    const bool there = arg(0, &v), many = there && v.is_array();
    if (!there || (is(name(), "insertOne") ? !v.is_document() : is(name(), "insertMany") ? !many : !v.is_container()))
      return refuse_call(name(), is(name(), "insertMany") ? " takes a list of documents" : " takes a document");
    if (many && bson_count(v) == 0) return refuse_call(name(), " has no documents to insert");
    if (!read_options(1, kWriteOptions, &fields)) return error_.status;
    const uint64_t start = begin("insert");
    const uint64_t list = w_.begin("documents", BsonType::Array);
    if (many) {
      BsonReader reader(v);
      BsonElement e;
      for (uint32_t i = 0; reader.next(&e); ++i) {
        if (!e.value.is_document()) return refuse_call(name(), " takes documents only");
        if (!insert_document(i, e.value)) [[unlikely]] return no_memory();
      }
    } else if (!insert_document(0, v)) [[unlikely]] {
      return no_memory();
    }
    w_.end(list);
    fields.write(&w_);
    return finish(start, Answer::Write);
  }

  // Does a document of changes say what to change ({$set: ...}), as it must for an update and must not for a replacement? An empty one does neither.
  static bool has_operators(const BsonValue& document) {
    BsonReader reader(document);
    BsonElement e;
    return reader.next(&e) && e.name.starts_with('$');
  }
  bool check_change(const BsonValue& change, bool there, bool replace) {
    if (!there) return refuse_call(name(), " takes a filter and the change"), false;
    if (replace) {
      if (change.is_document() && !has_operators(change)) return true;
      return refuse_call(name(), " takes a whole document, without operators such as $set"), false;
    }
    if ((change.is_document() && has_operators(change)) || (change.is_array() && bson_count(change) > 0)) return true;
    return refuse_call(name(), " takes operators such as {$set: {...}} (replaceOne() replaces the whole document)"), false;
  }

  DbStatus update() {
    const bool many = is(name(), "updateMany"), replace = is(name(), "replaceOne");
    Fields fields(allocator_), inner(allocator_);
    BsonValue filter, change;
    bool filtered;
    if (!no_more_than(3)) return error_.status;
    if (!document_arg(0, &filter, &filtered) || !filtered) return refuse_call(name(), " takes a filter document first ({} for all)");
    if (!check_change(change, arg(1, &change), replace)) return error_.status;
    if (!read_options(2, kWriteOptions, &fields, kUpdateOptions, &inner)) return error_.status;
    const uint64_t start = begin("update");
    const uint64_t list = w_.begin("updates", BsonType::Array), item = w_.begin("0");
    w_.put("q", filter);
    w_.put("u", change);
    w_.put_bool("multi", many);
    inner.write(&w_);
    w_.end(item);
    w_.end(list);
    fields.write(&w_);
    return finish(start, Answer::Write);
  }

  DbStatus remove() {
    Fields fields(allocator_), inner(allocator_);
    BsonValue filter, just_one;
    bool there;
    if (!no_more_than(2)) return error_.status;
    if (!document_arg(0, &filter, &there) || !there) return refuse_call(name(), " takes a filter document ({} for all)");
    bool one = is(name(), "deleteOne");
    if (is(name(), "remove") && arg(1, &just_one) && !just_one.is_document()) {
      one = just_one.truth();   // remove(filter, justOne), from the older shell
    } else if (is(name(), "remove") && just_one.is_document()) {
      BsonValue v;
      if (bson_count(just_one) != 1 || !bson_find(just_one, "justOne", &v)) return refuse_call(name(), " takes only the option justOne");
      one = v.truth();
    } else if (!read_options(1, kWriteOptions, &fields, kDeleteOptions, &inner)) {
      return error_.status;
    }
    const uint64_t start = begin("delete");
    const uint64_t list = w_.begin("deletes", BsonType::Array), item = w_.begin("0");
    w_.put("q", filter);
    w_.put_int32("limit", one);
    inner.write(&w_);
    w_.end(item);
    w_.end(list);
    fields.write(&w_);
    return finish(start, Answer::Write);
  }

  DbStatus find_and_modify() {
    const bool removes = is(name(), "findOneAndDelete"), replace = is(name(), "findOneAndReplace");
    const uint32_t at = removes ? 1 : 2;   // where the options are
    Fields fields(allocator_), returned(allocator_);
    BsonValue filter, change;
    bool filtered;
    if (!no_more_than(at + 1)) return error_.status;
    if (!document_arg(0, &filter, &filtered) || !filtered) return refuse_call(name(), " takes a filter document first");
    if (!removes && !check_change(change, arg(1, &change), replace)) return error_.status;
    // The shell has had three ways to ask for the document as it is after the change.
    static constexpr Option kReturn[] = {{"returnDocument", "returnDocument", As::Text}, {"returnNewDocument", "returnNewDocument", As::Flag}, {"returnOriginal", "returnOriginal", As::Flag}};
    if (!read_options(at, kFindAndModifyOptions, &fields, kReturn, &returned)) return error_.status;
    bool after = false;
    if (const Fields::Field* f = returned.get("returnDocument")) {
      after = f->value.string() == StringView("after");
      if (!after && f->value.string() != StringView("before")) return refuse("returnDocument must be \"before\" or \"after\"");
    }
    if (const Fields::Field* f = returned.get("returnNewDocument")) after = f->value.truth();
    if (const Fields::Field* f = returned.get("returnOriginal")) after = !f->value.truth();
    const uint64_t start = begin("findAndModify");
    w_.put("query", filter);
    if (removes) w_.put_bool("remove", true);
    else w_.put("update", change);
    if (!removes && after) w_.put_bool("new", true);
    fields.write(&w_);
    return finish(start, Answer::Document, "value");
  }

  // The name an index gets when it is not given one: its fields and their directions, "customer_1_date_-1".
  bool index_name(const BsonValue& keys, String* out) {
    BsonReader reader(keys);
    BsonElement e;
    while (reader.next(&e)) {
      int64_t n;
      if ((!out->empty() && !out->push_back('_')) || !out->append(e.name) || !out->push_back('_')) [[unlikely]] return false;
      if (!(e.value.get_int(&n) ? out->append_int(n) : append_plain(out, e.value))) [[unlikely]] return false;
    }
    return true;
  }
  DbStatus index(uint32_t at, const BsonValue& keys, const BsonValue& options, bool with_options) {
    if (!keys.is_document() || bson_count(keys) == 0) return refuse_call(name(), " takes the fields of the index as a document: {customer: 1}");
    BsonValue given;
    const bool named = with_options && bson_find(options, "name", &given);
    String made(allocator_);
    if (!named && !index_name(keys, &made)) [[unlikely]] return no_memory();
    ByteBuffer whole(allocator_);
    BsonWriter w(&whole);
    const uint64_t start = w.begin();
    w.put("key", keys);
    if (!named) w.put_string("name", made.view());
    if (with_options) w.put_elements_of(options.bytes);
    w.end(start);
    w_.put_indexed(at, BsonValue{BsonType::Document, whole.view()});
    if (!w.ok() || !out_.notes.append("index: ") || !out_.notes.append(named ? given.string() : made.view()) || !out_.notes.push_back('\n')) [[unlikely]] return no_memory();
    return DbStatus::Ok;
  }
  DbStatus create_indexes() {
    BsonValue keys, options, quorum;
    bool there;
    if (!no_more_than(3)) return error_.status;
    if (!arg(0, &keys) || !document_arg(1, &options, &there)) return refuse_call(name(), " takes the fields of the index and its options");
    const bool many = is(name(), "createIndexes");
    if (many != keys.is_array()) return refuse_call(name(), many ? " takes a list of documents" : " takes the fields of the index as a document: {customer: 1}");
    const uint64_t start = begin("createIndexes");
    const uint64_t list = w_.begin("indexes", BsonType::Array);
    if (many) {
      BsonReader reader(keys);
      BsonElement e;
      for (uint32_t i = 0; reader.next(&e); ++i) {
        const DbStatus s = index(i, e.value, options, there);
        if (s != DbStatus::Ok) return s;
      }
    } else {
      const DbStatus s = index(0, keys, options, there);
      if (s != DbStatus::Ok) return s;
    }
    w_.end(list);
    if (arg(2, &quorum)) w_.put("commitQuorum", quorum);
    return finish(start, Answer::Done);
  }
  DbStatus drop_indexes() {
    BsonValue which;
    const bool there = arg(0, &which), all = is(name(), "dropIndexes");
    if (!no_more_than(1)) return error_.status;
    if (!all && (!there || (which.type != BsonType::String && !which.is_document()) || which.string() == StringView("*")))
      return refuse_call(name(), " takes the name of an index or its fields (dropIndexes() drops all of them)");
    const uint64_t start = begin("dropIndexes");
    if (there) w_.put("index", which);
    else w_.put_string("index", "*");
    return finish(start, Answer::Done);
  }

  DbStatus rename() {
    BsonValue to, drop;
    if (!arg(0, &to) || to.type != BsonType::String || to.string().empty()) return refuse_call(name(), " takes the new name");
    String from(allocator_), target(allocator_);
    if (!from.assign(database_) || !from.push_back('.') || !from.append(s_.collection.view()) || !target.assign(database_) || !target.push_back('.') || !target.append(to.string()) ||
        !out_.database.assign("admin")) [[unlikely]]
      return no_memory();
    const uint64_t start = w_.begin();
    w_.put_string("renameCollection", from.view());
    w_.put_string("to", target.view());
    if (arg(1, &drop)) w_.put_bool("dropTarget", drop.truth());
    return finish(start, Answer::Done);
  }

  static constexpr uint8_t kTrueByte[1] = {1};
  static constexpr ConstByteView kYes{kTrueByte, 1};

  const MongoStatement& s_;
  const MongoClock& clock_;
  MongoCommand& out_;
  DbError& error_;
  BsonWriter w_;
  allocators::IAllocator& allocator_;
  StringView database_;
};
}  // namespace

DbStatus build_command(const MongoStatement& statement, StringView current, const MongoClock& clock, MongoCommand* out, DbError* error) {
  error->clear();
  return Builder(statement, current, clock, out, error).build();
}

bool is_plain_collection(StringView name) {
  bool start = true;
  for (const char c : name) {
    const bool letter = static_cast<uint32_t>((c | 32) - 'a') < 26 || c == '_', digit = static_cast<uint32_t>(c - '0') < 10;
    if (start ? !letter : !letter && !digit && c != '.') return false;
    start = c == '.';
  }
  if (start) return false;   // (empty, or a point at the end)
  StringView first = name, rest;
  (void)name.split_once('.', &first, &rest);
  for (const char* call : kDatabaseCalls)
    if (first == StringView(call)) return false;
  return true;
}

bool append_collection(String* out, StringView database, StringView current, StringView name) {
  auto quoted = [&](StringView text) { return append_json(out, text); };
  if (!out->append("db")) [[unlikely]] return false;
  if (!database.empty() && database != current && (!out->append(".getSiblingDB(") || !quoted(database) || !out->push_back(')'))) [[unlikely]] return false;
  if (is_plain_collection(name)) return out->push_back('.') && out->append(name);
  return out->append(".getCollection(") && quoted(name) && out->push_back(')');
}

bool is_database_name(StringView name) {
  if (name.empty() || name.size() > 63) return false;
  for (const char c : name)
    if (static_cast<uint8_t>(c) <= ' ' || StringView("/\\.\"$*<>:|?").contains(c)) return false;
  return true;
}

}  // namespace database::mongo
