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
// What a MongoDB server holds, for a browser: databases, collections and views, their indexes, and the fields their documents have.
#include "Database/Mongo/MongoConnection.hpp"

namespace database::mongo {

namespace {
constexpr int64_t kUnauthorized = 13, kNotOnViews = 166;
constexpr uint32_t kSampleDocuments = 100;   // how many documents are looked at to find out what fields there are
constexpr uint32_t kMaxFields = 1000;
constexpr uint64_t kListLimit = 16u << 20;   // for the lists below, whatever the limit for results is

constexpr DbObjectKind kObjects[] = {DbObjectKind::Collection, DbObjectKind::View};
constexpr DbObjectKind kParts[] = {DbObjectKind::Column, DbObjectKind::Index};

bool is_system_database(StringView name) { return name == StringView("admin") || name == StringView("config") || name == StringView("local"); }

// Puts objects in the order of their names, in place (heap sort: no memory, and never slow).
void sort_objects(DbObjectList* list) {
  const uint64_t n = list->count();
  auto less = [&](uint64_t a, uint64_t b) { return (*list)[a].name.view() < (*list)[b].name.view(); };
  auto swap = [&](uint64_t a, uint64_t b) {
    DbObject t(util::move((*list)[a]));
    (*list)[a] = util::move((*list)[b]);
    (*list)[b] = util::move(t);
  };
  auto sink = [&](uint64_t at, uint64_t end) {
    for (;;) {
      uint64_t child = 2 * at + 1;
      if (child >= end) return;
      if (child + 1 < end && less(child, child + 1)) ++child;
      if (!less(at, child)) return;
      swap(at, child);
      at = child;
    }
  };
  for (uint64_t i = n / 2; i > 0; --i) sink(i - 1, n);
  for (uint64_t end = n; end > 1; --end) {
    swap(0, end - 1);
    sink(0, end - 1);
  }
}

bool append_size(String* out, int64_t bytes) {
  static constexpr const char* kUnits[] = {" bytes", " KB", " MB", " GB", " TB"};
  uint32_t unit = 0;
  while (bytes >= 10240 && unit < 4) bytes /= 1024, ++unit;
  return out->append_int(bytes) && out->append(kUnits[unit]);
}

StringView text_of(const BsonValue& document, StringView name) {
  BsonValue v;
  return bson_find(document, name, &v) ? v.string() : StringView();
}

// Calls fn(document) for each of the documents that lie one behind the other. Stops when it gives false.
template <class Fn>
bool each_document(ConstByteView rest, Fn&& fn) {
  while (rest.size() >= 5) {
    const uint64_t size = uint64_t{rest[0]} | (uint64_t{rest[1]} << 8) | (uint64_t{rest[2]} << 16) | (uint64_t{rest[3]} << 24);
    if (size < 5 || size > rest.size()) [[unlikely]] return false;
    if (!fn(BsonValue{BsonType::Document, rest.first(size)})) return false;
    rest = rest.subview(size);
  }
  return true;
}

// "customer, date descending, place 2dsphere; unique"
bool append_index_detail(String* out, const BsonValue& index) {
  BsonValue keys, v;
  BsonElement e;
  bool any = false;
  for (BsonReader reader(bson_find(index, "key", &keys) ? keys : BsonValue()); reader.next(&e); any = true) {
    if ((any && !out->append(", ")) || !out->append(e.name)) [[unlikely]] return false;
    double direction = 0;
    if (e.value.get_double(&direction) ? direction < 0 && !out->append(" descending") : !e.value.string().empty() && (!out->push_back(' ') || !out->append(e.value.string()))) [[unlikely]] return false;
  }
  bool first = true;
  auto note = [&](StringView text) {
    const bool ok = out->append(first ? "; " : ", ") && out->append(text);
    first = false;
    return ok;
  };
  static constexpr const char* kFlags[] = {"unique", "sparse", "hidden"};
  for (const char* flag : kFlags)
    if (bson_find(index, flag, &v) && v.truth() && !note(flag)) [[unlikely]] return false;
  if (bson_find(index, "partialFilterExpression", &v) && !note("partial")) [[unlikely]] return false;
  int64_t seconds;
  if (bson_find(index, "expireAfterSeconds", &v) && v.get_int(&seconds) && (!note("expires after ") || !out->append_int(seconds) || !out->append(" s"))) [[unlikely]] return false;
  return true;
}
}  // namespace

DbCatalogShape MongoConnection::catalog_shape() const {
  DbCatalogShape shape;
  shape.databases = true;
  shape.cross_database = true;
  shape.objects = ArrayView<const DbObjectKind>(kObjects);
  shape.table_parts = ArrayView<const DbObjectKind>(kParts);
  return shape;
}

DbStatus MongoConnection::current_scope(String* database, String* schema) {
  schema->clear();
  return database->assign(database_.view()) ? DbStatus::Ok : DbStatus::OutOfMemory;
}

DbStatus MongoConnection::use_database(StringView name) {
  const DbStatus s = start_call();
  if (s != DbStatus::Ok) return s;
  // (a database that does not exist is no mistake: it is made when something is put in it)
  if (!is_database_name(name)) return failed(DbStatus::InvalidArgument, "this cannot be the name of a MongoDB database");
  return database_.assign(name) ? DbStatus::Ok : no_memory();
}

DbStatus MongoConnection::list_databases(DbObjectList* out) {
  DbStatus s = command("admin", [](BsonWriter& w) { w.put_int32("listDatabases", 1); });
  auto add = [&](StringView name, int64_t size) {
    DbObject o(allocator_);
    o.kind = DbObjectKind::Database;
    o.system = is_system_database(name);
    return o.name.assign(name) && (size < 0 || append_size(&o.detail, size)) && out->push_back(util::move(o));
  };
  if (s == DbStatus::Server && error_code() == kUnauthorized) {   // this user may not know: there is the one that is in use
    error_.clear();
    return add(database_.view(), -1) ? DbStatus::Ok : no_memory();
  }
  if (s != DbStatus::Ok) return s;
  BsonValue list, size;
  BsonElement e;
  for (BsonReader reader(bson_find(reply(), "databases", &list) ? list : BsonValue()); reader.next(&e);) {
    int64_t bytes = -1;
    if (!bson_find(e.value, "sizeOnDisk", &size) || !size.get_int(&bytes)) bytes = -1;
    const StringView name = text_of(e.value, "name");
    if (!name.empty() && !add(name, bytes)) [[unlikely]] return no_memory();
  }
  return DbStatus::Ok;
}

DbStatus MongoConnection::list_collections(StringView database, DbObjectKind kind, DbObjectList* out) {
  auto ask = [&](bool names_only) {
    return command(database, [&](BsonWriter& w) {
      w.put_int32("listCollections", 1);
      if (!names_only) return;
      w.put_bool("nameOnly", true);
      w.put_bool("authorizedCollections", true);
    });
  };
  DbStatus s = ask(false);
  if (s == DbStatus::Server && error_code() == kUnauthorized) s = ask(true);   // (a user who may see some collections may still ask for their names)
  if (s != DbStatus::Ok) return s;
  ByteBuffer documents(allocator_);
  error_.clear();
  s = fetch(&documents, kListLimit);
  if (s != DbStatus::Ok) return s;
  const bool ok = each_document(documents.view(), [&](const BsonValue& d) {
    const StringView name = text_of(d, "name"), type = text_of(d, "type");
    if (name.empty() || (type == StringView("view")) != (kind == DbObjectKind::View)) return true;
    DbObject o(allocator_);
    o.kind = kind;
    o.system = name.starts_with("system.");
    BsonValue options, v;
    (void)bson_find(d, "options", &options);
    const StringView source = text_of(options, "viewOn");
    bool good = o.name.assign(name);
    if (type == StringView("timeseries")) good = good && o.detail.assign("time series");
    else if (!source.empty()) good = good && o.detail.assign("on ") && o.detail.append(source);
    else if (bson_find(options, "capped", &v) && v.truth()) good = good && o.detail.assign("capped");
    return good && out->push_back(util::move(o));
  });
  if (!ok) [[unlikely]] return no_memory();
  sort_objects(out);
  return DbStatus::Ok;
}

DbStatus MongoConnection::list_indexes(const DbScope& scope, DbObjectList* out) {
  DbStatus s = command(database_of(scope), [&](BsonWriter& w) { w.put_string("listIndexes", scope.object); });
  if (s == DbStatus::Server && error_code() == kNotOnViews) {   // a view has none of its own
    error_.clear();
    return DbStatus::Ok;
  }
  if (s != DbStatus::Ok) return s;
  ByteBuffer documents(allocator_);
  s = fetch(&documents, kListLimit);
  if (s != DbStatus::Ok) return s;
  const bool ok = each_document(documents.view(), [&](const BsonValue& d) {
    DbObject o(allocator_);
    o.kind = DbObjectKind::Index;
    return o.name.assign(text_of(d, "name")) && append_index_detail(&o.detail, d) && out->push_back(util::move(o));
  });
  if (!ok) [[unlikely]] return no_memory();
  sort_objects(out);
  return DbStatus::Ok;
}

DbStatus MongoConnection::list_fields(const DbScope& scope, DbObjectList* out) {
  DbStatus s = command(database_of(scope), [&](BsonWriter& w) {
    w.put_string("find", scope.object);
    w.put_int32("limit", kSampleDocuments);
  });
  if (s != DbStatus::Ok) return s;
  ByteBuffer documents(allocator_);
  s = fetch(&documents, uint64_t{kSampleDocuments} * (17u << 20));   // (a document is at most 16 MB; the connection's limit has been applied to each part already)
  if (s != DbStatus::Ok) return s;
  // The types a field was seen with, a bit for each: the numbers of the types are small but for MinKey and MaxKey.
  struct Field {
    StringView name;
    uint32_t types = 0;
    uint32_t values = 0;   // in how many documents it has one that is not null
    uint32_t last = 0;     // the last document it was seen in (a name may be there twice)
  };
  auto bit = [](BsonType t) { return t == BsonType::MinKey ? 1u << 30 : t == BsonType::MaxKey ? 1u << 31 : 1u << (static_cast<uint32_t>(t) & 31); };
  List<Field> fields(allocator_);
  uint32_t seen = 0;
  const bool ok = each_document(documents.view(), [&](const BsonValue& d) {
    ++seen;
    BsonElement e;
    uint64_t guess = 0;
    for (BsonReader reader(d); reader.next(&e);) {
      uint64_t at = guess < fields.count() && fields[guess].name == e.name ? guess : 0;
      while (at < fields.count() && fields[at].name != e.name) ++at;
      guess = at + 1;
      if (at == fields.count()) {
        if (at >= kMaxFields) continue;
        Field f;
        f.name = e.name;
        if (!fields.push_back(f)) [[unlikely]] return false;
      }
      Field& f = fields[at];
      if (f.last == seen) continue;
      f.last = seen;
      f.types |= bit(e.value.type);
      f.values += !e.value.is_null();
    }
    return true;
  });
  if (!ok) [[unlikely]] return no_memory();
  for (const Field& f : fields) {
    DbObject o(allocator_);
    o.kind = DbObjectKind::Column;
    o.primary_key = f.name == StringView("_id");
    o.nullable = f.values < seen;
    bool good = o.name.assign(f.name);
    const uint32_t nothing = bit(BsonType::Null) | bit(BsonType::Undefined);
    const uint32_t types = f.types & ~nothing ? f.types & ~nothing : f.types;   // (null says nothing beside other types)
    for (uint32_t i = 0; i < 32; ++i) {
      if (!(types >> i & 1)) continue;
      const BsonType type = i == 30 ? BsonType::MinKey : i == 31 ? BsonType::MaxKey : static_cast<BsonType>(i);
      good = good && (o.detail.empty() || o.detail.append(", ")) && o.detail.append(bson_type_name(type));
    }
    if (!good || !out->push_back(util::move(o))) [[unlikely]] return no_memory();
  }
  return DbStatus::Ok;
}

DbStatus MongoConnection::list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) {
  out->clear();
  DbStatus s = start_call();
  if (s != DbStatus::Ok) return s;
  if (!is_database_name(database_of(scope))) return failed(DbStatus::InvalidArgument, "this cannot be the name of a MongoDB database");
  switch (kind) {
    case DbObjectKind::Database: s = list_databases(out); break;
    case DbObjectKind::Collection: case DbObjectKind::View: s = list_collections(database_of(scope), kind, out); break;
    case DbObjectKind::Index: s = list_indexes(scope, out); break;
    case DbObjectKind::Column: s = list_fields(scope, out); break;
    default: return failed(DbStatus::NotSupported, "a MongoDB server has no objects of this kind");
  }
  if (s != DbStatus::Ok) out->clear();
  return s;
}

namespace {
// The call that makes an index: db.orders.createIndex({"customer": 1}, {"name": "by_customer", "unique": true})
bool append_index_definition(String* out, StringView collection, const BsonValue& index) {
  allocators::IAllocator& allocator = out->allocator();
  ByteBuffer keys(allocator), options(allocator);
  BsonValue key, weights;
  BsonElement e;
  (void)bson_find(index, "key", &key);
  BsonWriter k(&keys);
  uint64_t start = k.begin();
  for (BsonReader reader(key); reader.next(&e);) {
    if (e.name == StringView("_ftsx")) continue;
    if (e.name != StringView("_fts")) {
      k.put(e.name, e.value);
      continue;
    }
    // A text index keeps its fields elsewhere: in their weights.
    BsonElement field;
    for (BsonReader names(bson_find(index, "weights", &weights) ? weights : BsonValue()); names.next(&field);) k.put_string(field.name, "text");
  }
  k.end(start);
  BsonWriter o(&options);
  start = o.begin();
  for (BsonReader reader(index); reader.next(&e);)
    if (e.name != StringView("v") && e.name != StringView("key") && e.name != StringView("ns")) o.put(e.name, e.value);   // (what the server adds by itself)
  o.end(start);
  return k.ok() && o.ok() && append_collection(out, StringView(), StringView(), collection) && out->append(".createIndex(") && append_json(out, BsonValue{BsonType::Document, keys.view()}) &&
         out->append(", ") && append_json(out, BsonValue{BsonType::Document, options.view()}) && out->append(");\n");
}
}  // namespace

DbStatus MongoConnection::object_definition(DbObjectKind kind, const DbScope& scope, String* out) {
  out->clear();
  DbStatus s = start_call();
  if (s != DbStatus::Ok) return s;
  if (kind != DbObjectKind::Collection && kind != DbObjectKind::View) return failed(DbStatus::NotSupported, "only collections and views have a definition");
  if (!is_database_name(database_of(scope))) return failed(DbStatus::InvalidArgument, "this cannot be the name of a MongoDB database");
  s = command(database_of(scope), [&](BsonWriter& w) {
    w.put_int32("listCollections", 1);
    const uint64_t filter = w.begin("filter");
    w.put_string("name", scope.object);
    w.end(filter);
  });
  if (s != DbStatus::Ok) return s;
  ByteBuffer found(allocator_);
  s = fetch(&found, kListLimit);
  if (s != DbStatus::Ok) return s;
  if (found.size() == 0) return failed(DbStatus::Server, "there is no such collection or view");
  BsonValue options, pipeline;
  (void)bson_find(found.view(), "options", &options);
  const StringView source = text_of(options, "viewOn");
  // What is left of the options once the call has its other arguments.
  ByteBuffer rest(allocator_);
  BsonWriter w(&rest);
  const uint64_t start = w.begin();
  BsonElement e;
  for (BsonReader reader(options); reader.next(&e);)
    if (e.name != StringView("viewOn") && e.name != StringView("pipeline")) w.put(e.name, e.value);
  w.end(start);
  if (!w.ok()) [[unlikely]] return no_memory();
  const bool plain = rest.size() <= 5, view = !source.empty();
  bool ok = out->append(view ? "db.createView(" : "db.createCollection(") && append_json(out, scope.object);
  if (view) {
    ok = ok && out->append(", ") && append_json(out, source) && out->append(", ");
    ok = ok && (bson_find(options, "pipeline", &pipeline) ? append_json(out, pipeline) : out->append("[]"));
  }
  ok = ok && (plain || (out->append(", ") && append_json(out, BsonValue{BsonType::Document, rest.view()}))) && out->append(");\n");
  if (!ok) [[unlikely]] return no_memory();
  if (view) return DbStatus::Ok;

  s = command(database_of(scope), [&](BsonWriter& c) { c.put_string("listIndexes", scope.object); });
  if (s == DbStatus::Server) {   // (not allowed, or gone in the meantime: the collection itself is known)
    error_.clear();
    return DbStatus::Ok;
  }
  if (s != DbStatus::Ok) return s;
  ByteBuffer indexes(allocator_);
  s = fetch(&indexes, kListLimit);
  if (s != DbStatus::Ok) return s;
  ok = each_document(indexes.view(), [&](const BsonValue& index) {
    return text_of(index, "name") == StringView("_id_") || append_index_definition(out, scope.object, index);   // (every collection has the one on _id)
  });
  return ok ? DbStatus::Ok : no_memory();
}

bool MongoConnection::select_statement(DbObjectKind kind, const DbScope& scope, uint32_t limit, String* out) const {
  if (kind != DbObjectKind::Collection && kind != DbObjectKind::View) return false;
  out->clear();
  return append_collection(out, scope.database, database_.view(), scope.object) && out->append(".find({}).limit(") && out->append_uint(limit ? limit : 1) && out->push_back(')');   // (0 would mean all)
}

}  // namespace database::mongo
