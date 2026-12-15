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

// The statements other than SELECT.
#include "Database/Sqlite/Parser.hpp"

namespace database::sqlite {

bool Parser::parse_statement(Statement** out) {
  *out = nullptr;
  while (accept(Tok::Semicolon)) {}
  if (is(Tok::End)) return true;
  Statement* s = arena_.make<Statement>();
  if (!s) [[unlikely]] return false;
  const uint64_t start = token_start_;
  bool ok = false;
  switch (token_.type) {
    case Tok::Explain:
      advance();
      if (accept(Tok::Query) && !expect(Tok::Plan)) return false;
      s->kind = StatementKind::Explain;
      while (!is(Tok::End) && !is(Tok::Semicolon)) advance();
      ok = true;
      break;
    case Tok::Select: case Tok::Values: ok = parse_select(&s->select); break;
    case Tok::With: {
      // WITH belongs to what follows it, which may be a SELECT or a change.
      With* with;
      if (!parse_with(&with)) return false;
      if (is(Tok::Select) || is(Tok::Values)) {
        ok = parse_select(&s->select);
        if (ok) s->select->with = with;
      } else {
        s->with = with;
        ok = is(Tok::Insert) || is(Tok::Replace) ? parse_insert(s, false) : is(Tok::Update) ? parse_update(s, false) : is(Tok::Delete) ? parse_delete(s, false) : syntax_error();
      }
      break;
    }
    case Tok::Insert: case Tok::Replace: ok = parse_insert(s, false); break;
    case Tok::Update: ok = parse_update(s, false); break;
    case Tok::Delete: ok = parse_delete(s, false); break;
    case Tok::Create: ok = parse_create(s); break;
    case Tok::Drop: ok = parse_drop(s); break;
    case Tok::Alter: ok = parse_alter(s); break;
    case Tok::Begin:
      s->kind = StatementKind::Begin;
      advance();
      if (is(Tok::Deferred) || is(Tok::Immediate) || is(Tok::Exclusive)) {
        s->begin_mode = is(Tok::Deferred) ? 0 : is(Tok::Immediate) ? 1 : 2;
        advance();
      }
      if (accept(Tok::Transaction) && at_name() && !parse_name(&s->name)) return false;
      ok = true;
      break;
    case Tok::Commit: case Tok::EndKey:
      s->kind = StatementKind::Commit;
      advance();
      if (accept(Tok::Transaction) && at_name() && !parse_name(&s->name)) return false;
      ok = true;
      break;
    case Tok::Rollback:
      s->kind = StatementKind::Rollback;
      advance();
      if (accept(Tok::Transaction) && at_name() && !parse_name(&s->name)) return false;
      if (accept(Tok::To)) {
        (void)accept(Tok::Savepoint);
        if (!parse_name(&s->table)) return false;
      }
      ok = true;
      break;
    case Tok::Savepoint:
      s->kind = StatementKind::Savepoint;
      advance();
      ok = parse_name(&s->name);
      break;
    case Tok::Release:
      s->kind = StatementKind::Release;
      advance();
      (void)accept(Tok::Savepoint);
      ok = parse_name(&s->name);
      break;
    case Tok::Pragma: ok = parse_pragma(s); break;
    case Tok::Attach:
      s->kind = StatementKind::Attach;
      advance();
      (void)accept(Tok::Database);
      ok = parse_expr(&s->value) && expect(Tok::As) && parse_expr(&s->value_as);
      break;
    case Tok::Detach:
      s->kind = StatementKind::Detach;
      advance();
      (void)accept(Tok::Database);
      ok = parse_expr(&s->value_as);
      break;
    case Tok::Vacuum:
      s->kind = StatementKind::Vacuum;
      advance();
      if (at_name() && !parse_name(&s->schema)) return false;
      if (accept(Tok::Into) && !parse_expr(&s->value)) return false;
      ok = true;
      break;
    case Tok::Reindex: case Tok::Analyze:
      s->kind = is(Tok::Reindex) ? StatementKind::Reindex : StatementKind::Analyze;
      advance();
      ok = is(Tok::End) || is(Tok::Semicolon) || parse_qualified(&s->schema, &s->name);
      break;
    default: return syntax_error();
  }
  if (!ok) return false;
  s->span = text_from(start);
  if (!is(Tok::End) && !is(Tok::Semicolon)) return syntax_error();
  (void)accept(Tok::Semicolon);
  *out = s;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// INSERT, UPDATE, DELETE

bool Parser::parse_conflict_word(Conflict* out) {
  switch (token_.type) {
    case Tok::Rollback: *out = Conflict::Rollback; break;
    case Tok::Abort: *out = Conflict::Abort; break;
    case Tok::Fail: *out = Conflict::Fail; break;
    case Tok::Ignore: *out = Conflict::Ignore; break;
    case Tok::Replace: *out = Conflict::Replace; break;
    default: return syntax_error();
  }
  advance();
  return true;
}

bool Parser::parse_target(Statement* s, bool in_trigger) {
  SourceItem* item = arena_.make<SourceItem>();
  if (!item || !parse_qualified(&item->schema, &item->name)) return false;
  s->target = item;
  if (in_trigger && !item->schema.empty()) return fault_.set(Code::Error, "qualified table names are not allowed on INSERT, UPDATE, and DELETE statements within triggers");
  if (accept(Tok::As) && !parse_name(&item->alias)) return false;
  if (in_trigger && !item->alias.empty()) return fault_.set(Code::Error, "near \"AS\": syntax error");
  if (is(Tok::Indexed)) {
    if (in_trigger) return fault_.set(Code::Error, "the INDEXED BY clause is not allowed on UPDATE or DELETE statements within triggers");
    advance();
    return expect(Tok::By) && parse_name(&item->indexed_by);
  }
  if (is(Tok::Not) && peek_type() == Tok::Indexed) {
    if (in_trigger) return fault_.set(Code::Error, "the NOT INDEXED clause is not allowed on UPDATE or DELETE statements within triggers");
    advance();
    advance();
    item->not_indexed = true;
  }
  return true;
}

bool Parser::parse_insert(Statement* s, bool in_trigger) {
  s->kind = StatementKind::Insert;
  if (accept(Tok::Replace)) {
    s->on_conflict = Conflict::Replace;
  } else {
    advance();
    if (accept(Tok::Or) && !parse_conflict_word(&s->on_conflict)) return false;
  }
  if (!expect(Tok::Into) || !parse_target(s, in_trigger)) return false;
  if (accept(Tok::LeftParen)) {
    s->has_columns = true;
    do {
      Name column;
      if (!parse_name(&column) || !s->columns.push(arena_, column)) return false;
    } while (accept(Tok::Comma));
    if (!expect(Tok::RightParen)) return false;
  }
  if (accept(Tok::Default)) {
    s->default_values = true;
    if (!expect(Tok::Values)) return false;
  } else {
    if (!at_select()) return syntax_error();
    if (!parse_select(&s->select)) return false;
    if (!parse_upserts(s)) return false;
  }
  return in_trigger || parse_returning(s);
}

bool Parser::parse_upserts(Statement* s) {
  while (accept(Tok::On)) {
    Upsert* u = arena_.make<Upsert>();
    if (!u || !expect(Tok::Conflict)) return false;
    if (accept(Tok::LeftParen)) {
      if (!parse_indexed_columns(&u->target) || !expect(Tok::RightParen)) return false;
      if (accept(Tok::Where) && !parse_expr(&u->target_where)) return false;
    }
    if (!expect(Tok::Do)) return false;
    if (accept(Tok::Nothing)) {
      u->nothing = true;
    } else {
      if (!expect(Tok::Update) || !expect(Tok::Set) || !parse_assignments(&u->set)) return false;
      if (accept(Tok::Where) && !parse_expr(&u->where)) return false;
    }
    if (!s->upserts.push(arena_, u)) [[unlikely]] return false;
    if (u->target.empty()) break;   // only the last one may be for any conflict
  }
  return true;
}

bool Parser::parse_assignments(Vec<Assignment>* out) {
  do {
    Assignment a;
    if (accept(Tok::LeftParen)) {
      do {
        Name column;
        if (!parse_name(&column) || !a.columns.push(arena_, column)) return false;
      } while (accept(Tok::Comma));
      if (!expect(Tok::RightParen)) return false;
    } else {
      Name column;
      if (!parse_name_or_text(&column) || !a.columns.push(arena_, column)) return false;
    }
    if (!expect(Tok::Equal) || !parse_expr(&a.value) || !out->push(arena_, a)) return false;
  } while (accept(Tok::Comma));
  return true;
}

bool Parser::parse_returning(Statement* s) {
  if (!accept(Tok::Returning)) return true;
  s->has_returning = true;
  return parse_result_columns(&s->returning);
}

bool Parser::parse_tail(Statement* s) {
  if (accept(Tok::Order) && (!expect(Tok::By) || !parse_order_list(&s->order_by))) return false;
  return parse_limit(&s->limit, &s->offset);
}

bool Parser::parse_update(Statement* s, bool in_trigger) {
  s->kind = StatementKind::Update;
  advance();
  if (accept(Tok::Or) && !parse_conflict_word(&s->on_conflict)) return false;
  if (!parse_target(s, in_trigger) || !expect(Tok::Set) || !parse_assignments(&s->set)) return false;
  if (accept(Tok::From) && !parse_from(&s->from)) return false;
  if (accept(Tok::Where) && !parse_expr(&s->where)) return false;
  return in_trigger || (parse_returning(s) && parse_tail(s));
}

bool Parser::parse_delete(Statement* s, bool in_trigger) {
  s->kind = StatementKind::Delete;
  advance();
  if (!expect(Tok::From) || !parse_target(s, in_trigger)) return false;
  if (accept(Tok::Where) && !parse_expr(&s->where)) return false;
  return in_trigger || (parse_returning(s) && parse_tail(s));
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// CREATE

bool Parser::parse_create(Statement* s) {
  advance();
  if (accept(Tok::Temp)) s->temp = true;
  if (is(Tok::Table) || is(Tok::View) || is(Tok::Trigger)) {
    s->kind = is(Tok::Table) ? StatementKind::CreateTable : is(Tok::View) ? StatementKind::CreateView : StatementKind::CreateTrigger;
  } else if (!s->temp && (is(Tok::Index) || is(Tok::Unique))) {
    s->kind = StatementKind::CreateIndex;
    s->unique = accept(Tok::Unique);
    if (!is(Tok::Index)) return syntax_error();
  } else if (!s->temp && is(Tok::Virtual)) {
    s->kind = StatementKind::CreateVirtual;
    advance();
    if (!is(Tok::Table)) return syntax_error();
  } else {
    return syntax_error();
  }
  advance();
  if (is(Tok::If) && peek_type() == Tok::Not) {
    advance();
    advance();
    if (!expect(Tok::Exists)) return false;
    s->if_exists = true;
  }
  const uint64_t qualified = token_start_;
  if (!parse_qualified(&s->schema, &s->name)) return false;
  // (the text that is kept starts with the name, without the schema in front of it)
  const uint64_t body = s->schema.empty() ? qualified : last_end_ - s->name.token.size();
  switch (s->kind) {
    case StatementKind::CreateTable: {
      if (accept(Tok::As)) {
        if (!parse_select(&s->select)) return false;
      } else if (!parse_table_definition(s)) {
        return false;
      }
      break;
    }
    case StatementKind::CreateIndex:
      if (!expect(Tok::On) || !parse_name(&s->table) || !expect(Tok::LeftParen) || !parse_indexed_columns(&s->indexed) || !expect(Tok::RightParen)) return false;
      if (accept(Tok::Where)) {
        const uint64_t start = token_start_;
        if (!parse_expr(&s->index_where)) return false;
        s->index_where_text = text_from(start);
      }
      break;
    case StatementKind::CreateView: {
      if (accept(Tok::LeftParen)) {
        s->has_columns = true;
        do {
          Name column;
          if (!parse_name(&column) || !s->columns.push(arena_, column)) return false;
        } while (accept(Tok::Comma));
        if (!expect(Tok::RightParen)) return false;
      }
      if (!expect(Tok::As) || !parse_select(&s->select)) return false;
      break;
    }
    case StatementKind::CreateTrigger:
      if (!parse_trigger(s)) return false;
      break;
    default: {   // a virtual table: USING module(anything)
      if (!expect(Tok::Using) || !parse_name(&s->module)) return false;
      if (accept(Tok::LeftParen)) {
        for (uint32_t depth = 1; depth;) {
          if (is(Tok::End) || is(Tok::Illegal)) return syntax_error();
          if (is(Tok::LeftParen)) ++depth;
          if (is(Tok::RightParen)) --depth;
          advance();
        }
      }
      break;
    }
  }
  s->body = text_from(body);
  return true;
}

bool Parser::parse_table_definition(Statement* s) {
  TableDef* table = arena_.make<TableDef>();
  if (!table || !expect(Tok::LeftParen)) return false;
  s->definition = table;
  bool constraints = false;
  for (;;) {
    bool found = false;
    if (table->columns.count() && !parse_table_constraint(table, &found)) return false;
    if (found) {
      constraints = true;
    } else {
      if (constraints) return syntax_error();
      ColumnDef column;
      if (!parse_column(&column, table) || !table->columns.push(arena_, column)) return false;
    }
    if (accept(Tok::RightParen)) break;
    // (commas between constraints may be left out)
    if (!accept(Tok::Comma) && !constraints) return syntax_error();
    if (constraints && is(Tok::RightParen)) return syntax_error();
  }
  if (is(Tok::End) || is(Tok::Semicolon)) return true;
  do {
    if (accept(Tok::Without)) {
      Name option;
      if (!parse_name(&option)) return false;
      if (!same_name(option.text, "rowid")) return fault_.set(Code::Error, "unknown table option: ", option.text);
      table->without_rowid = true;
    } else {
      Name option;
      if (!parse_name(&option)) return false;
      if (!same_name(option.text, "strict")) return fault_.set(Code::Error, "unknown table option: ", option.text);
      table->strict = true;
    }
  } while (accept(Tok::Comma));
  return true;
}

// The words of a type and an optional (n) or (n, m); the text as it is written.
bool Parser::parse_type(StringView* out) {
  const uint64_t start = token_start_;
  bool any = false;
  while ((at_name() || is(Tok::String)) && !(is(Tok::Generated) && peek_type() == Tok::Always)) {
    advance();
    any = true;
  }
  if (any && accept(Tok::LeftParen)) {
    for (uint32_t i = 0; i < 2; ++i) {
      if (!accept(Tok::Plus)) (void)accept(Tok::Minus);
      if (!is(Tok::Integer) && !is(Tok::Float)) return syntax_error();
      advance();
      if (i == 1 || !accept(Tok::Comma)) break;
    }
    if (!expect(Tok::RightParen)) return false;
  }
  *out = any ? text_from(start) : StringView("", 0);
  return true;
}

bool Parser::parse_on_conflict(Conflict* out) {
  if (!is(Tok::On)) return true;
  advance();
  return expect(Tok::Conflict) && parse_conflict_word(out);
}

bool Parser::parse_column(ColumnDef* column, TableDef* table) {
  const uint64_t start = token_start_;
  if (!parse_name_or_text(&column->name) || !parse_type(&column->type) || !parse_column_constraints(column, table)) return false;
  column->span = text_from(start);
  return true;
}

bool Parser::parse_column_constraints(ColumnDef* column, TableDef* table) {
  Name constraint;
  for (;;) {
    switch (token_.type) {
      case Tok::Constraint:
        advance();
        if (!parse_name(&constraint)) return false;
        continue;
      case Tok::Default: {
        advance();
        const uint64_t start = token_start_;
        if (accept(Tok::LeftParen)) {
          const uint64_t inner = token_start_;
          if (!parse_expr(&column->default_expr)) return false;
          column->default_text = text_from(inner);
          column->default_parenthesized = true;
          if (!expect(Tok::RightParen)) return false;
        } else {
          const bool literal = is(Tok::Plus) || is(Tok::Minus) || is(Tok::Null) || is(Tok::Integer) || is(Tok::Float) || is(Tok::String) || is(Tok::Blob) || is(Tok::CurrentDate) ||
                               is(Tok::CurrentTime) || is(Tok::CurrentTimestamp);
          if (literal) {
            if (!parse_prefix(&column->default_expr)) return false;
          } else {   // a word: its text
            Name word;
            if (!parse_name(&word)) return false;
            column->default_expr = node(Op::Name);
            if (!column->default_expr) [[unlikely]] return false;
            column->default_expr->name = word;
            column->default_expr->quoted = !(same_name(word.token, "true") || same_name(word.token, "false"));
          }
          column->default_text = text_from(start);
        }
        break;
      }
      case Tok::Null: {
        advance();
        Conflict ignored;
        if (!parse_on_conflict(&ignored)) return false;
        break;
      }
      case Tok::Not:
        advance();
        if (!expect(Tok::Null)) return false;
        column->not_null = true;
        column->not_null_conflict = Conflict::Abort;
        if (!parse_on_conflict(&column->not_null_conflict)) return false;
        break;
      case Tok::Primary: {
        advance();
        if (!expect(Tok::Key)) return false;
        if (column->primary_key) return fault_.set(Code::Error, "table has more than one primary key");   // (the caller puts the name in)
        column->primary_key = true;
        if (accept(Tok::Desc)) column->primary_descending = true;
        else (void)accept(Tok::Asc);
        if (!parse_on_conflict(&column->primary_conflict)) return false;
        if (accept(Tok::Autoincrement)) column->autoincrement = true;
        KeyDef key;
        key.primary = true;
        key.on_conflict = column->primary_conflict;
        IndexedColumn self;
        self.expr = node(Op::Name);
        if (!self.expr) [[unlikely]] return false;
        self.expr->name = column->name;
        self.descending = column->primary_descending;
        if (!key.columns.push(arena_, self) || !table->keys.push(arena_, key)) [[unlikely]] return false;
        break;
      }
      case Tok::Unique: {
        advance();
        KeyDef key;
        if (!parse_on_conflict(&key.on_conflict)) return false;
        column->unique = true;
        IndexedColumn self;
        self.expr = node(Op::Name);
        if (!self.expr) [[unlikely]] return false;
        self.expr->name = column->name;
        if (!key.columns.push(arena_, self) || !table->keys.push(arena_, key)) [[unlikely]] return false;
        break;
      }
      case Tok::Check: {
        advance();
        CheckDef check;
        check.name = constraint;
        if (!expect(Tok::LeftParen)) return false;
        const uint64_t start = token_start_;
        if (!parse_expr(&check.expr)) return false;
        check.text = text_from(start);
        if (!expect(Tok::RightParen) || !table->checks.push(arena_, check)) return false;
        break;
      }
      case Tok::References: {
        ForeignKeyDef key;
        if (!key.columns.push(arena_, column->name) || !parse_references(&key) || !table->foreign_keys.push(arena_, key)) return false;
        break;
      }
      case Tok::Deferrable:
        if (table->foreign_keys.empty()) return syntax_error();
        if (!parse_deferrable(&table->foreign_keys.back())) return false;
        break;
      case Tok::Collate:
        advance();
        if (!parse_name_or_text(&column->collation)) return false;
        break;
      case Tok::Generated: case Tok::As: {
        if (accept(Tok::Generated) && !expect(Tok::Always)) return false;
        if (!expect(Tok::As) || !expect(Tok::LeftParen)) return false;
        const uint64_t start = token_start_;
        if (!parse_expr(&column->generated)) return false;
        column->generated_text = text_from(start);
        if (!expect(Tok::RightParen)) return false;
        if (is(Tok::Id) && same_name(token_.text, "stored")) {
          column->stored = true;
          advance();
        } else if (is(Tok::Virtual)) {
          advance();
        } else if (is(Tok::Id)) {
          return fault_.set(Code::Error, "error in generated column \"", column->name.text, "\"");
        }
        break;
      }
      default: return true;
    }
    constraint = Name();
  }
}

bool Parser::parse_deferrable(ForeignKeyDef* key) {
  const bool not_deferrable = accept(Tok::Not);
  if (!expect(Tok::Deferrable)) return false;
  bool deferred = false;
  if (is(Tok::Initially)) {
    advance();
    if (is(Tok::Deferred)) deferred = true;
    else if (!is(Tok::Immediate)) return syntax_error();
    advance();
  }
  key->deferred = deferred && !not_deferrable;
  return true;
}

bool Parser::parse_references(ForeignKeyDef* key) {
  advance();   // REFERENCES
  if (!parse_name(&key->parent)) return false;
  if (accept(Tok::LeftParen)) {
    do {
      Name column;
      if (!parse_name(&column) || !key->parent_columns.push(arena_, column)) return false;
    } while (accept(Tok::Comma));
    if (!expect(Tok::RightParen)) return false;
  }
  for (;;) {
    if (is(Tok::On) && (peek_type() == Tok::Delete || peek_type() == Tok::Update || peek_type() == Tok::Insert)) {
      advance();
      const Tok event = token_.type;
      advance();
      ForeignKeyDef::Action action;
      if (accept(Tok::Set)) {
        if (accept(Tok::Null)) action = ForeignKeyDef::Action::SetNull;
        else if (accept(Tok::Default)) action = ForeignKeyDef::Action::SetDefault;
        else return syntax_error();
      } else if (accept(Tok::Cascade)) {
        action = ForeignKeyDef::Action::Cascade;
      } else if (accept(Tok::Restrict)) {
        action = ForeignKeyDef::Action::Restrict;
      } else if (accept(Tok::No)) {
        if (!expect(Tok::Action)) return false;
        action = ForeignKeyDef::Action::NoAction;
      } else {
        return syntax_error();
      }
      if (event == Tok::Delete) key->on_delete = action;
      else if (event == Tok::Update) key->on_update = action;
    } else if (is(Tok::Match)) {
      advance();
      Name ignored;
      if (!parse_name(&ignored)) return false;
    } else if (is(Tok::Deferrable) || (is(Tok::Not) && peek_type() == Tok::Deferrable)) {
      if (!parse_deferrable(key)) return false;
    } else {
      return true;
    }
  }
}

bool Parser::parse_table_constraint(TableDef* table, bool* found) {
  CheckDef check;
  *found = false;
  if (is(Tok::Constraint)) {
    advance();
    if (!parse_name(&check.name)) return false;
    *found = true;
  }
  switch (token_.type) {
    case Tok::Primary: case Tok::Unique: {
      KeyDef key;
      key.primary = is(Tok::Primary);
      advance();
      if (key.primary && !expect(Tok::Key)) return false;
      if (!expect(Tok::LeftParen) || !parse_indexed_columns(&key.columns)) return false;
      if (key.primary && accept(Tok::Autoincrement)) table->autoincrement = true;
      if (!expect(Tok::RightParen) || !parse_on_conflict(&key.on_conflict) || !table->keys.push(arena_, key)) return false;
      break;
    }
    case Tok::Check: {
      advance();
      if (!expect(Tok::LeftParen)) return false;
      const uint64_t start = token_start_;
      if (!parse_expr(&check.expr)) return false;
      check.text = text_from(start);
      Conflict ignored;
      if (!expect(Tok::RightParen) || !parse_on_conflict(&ignored) || !table->checks.push(arena_, check)) return false;
      break;
    }
    case Tok::Foreign: {
      ForeignKeyDef key;
      advance();
      if (!expect(Tok::Key) || !expect(Tok::LeftParen)) return false;
      do {
        Name column;
        if (!parse_name(&column) || !key.columns.push(arena_, column)) return false;
      } while (accept(Tok::Comma));
      if (!expect(Tok::RightParen)) return false;
      if (!is(Tok::References)) return syntax_error();
      if (!parse_references(&key) || !table->foreign_keys.push(arena_, key)) return false;
      break;
    }
    default: return true;
  }
  *found = true;
  return true;
}

bool Parser::parse_indexed_columns(Vec<IndexedColumn>* out) {
  do {
    IndexedColumn column;
    const uint64_t start = token_start_;
    if (!parse_expr(&column.expr)) return false;
    column.span = text_from(start);
    if (accept(Tok::Desc)) column.descending = true;
    else (void)accept(Tok::Asc);
    if (is(Tok::Nulls)) {
      advance();
      const bool first = is(Tok::First);
      if (!first && !is(Tok::Last)) return syntax_error();
      return fault_.set(Code::Error, "unsupported use of NULLS ", first ? "FIRST" : "LAST");
    }
    if (!out->push(arena_, column)) [[unlikely]] return false;
  } while (accept(Tok::Comma));
  return true;
}

bool Parser::parse_trigger(Statement* s) {
  s->time = TriggerTime::Before;
  if (accept(Tok::Before)) {
  } else if (accept(Tok::After)) {
    s->time = TriggerTime::After;
  } else if (accept(Tok::Instead)) {
    if (!expect(Tok::Of)) return false;
    s->time = TriggerTime::InsteadOf;
  }
  if (accept(Tok::Delete)) {
    s->event = TriggerEvent::Delete;
  } else if (accept(Tok::Insert)) {
    s->event = TriggerEvent::Insert;
  } else if (accept(Tok::Update)) {
    s->event = TriggerEvent::Update;
    if (accept(Tok::Of)) {
      do {
        Name column;
        if (!parse_name(&column) || !s->update_of.push(arena_, column)) return false;
      } while (accept(Tok::Comma));
    }
  } else {
    return syntax_error();
  }
  Name schema;
  if (!expect(Tok::On) || !parse_qualified(&schema, &s->table)) return false;
  if (accept(Tok::For) && (!expect(Tok::Each) || !expect(Tok::Row))) return false;
  if (accept(Tok::When) && !parse_expr(&s->when)) return false;
  if (!expect(Tok::Begin)) return false;
  do {
    Statement* step = arena_.make<Statement>();
    if (!step) [[unlikely]] return false;
    const uint64_t start = token_start_;
    bool ok;
    if (is(Tok::Insert) || is(Tok::Replace)) ok = parse_insert(step, true);
    else if (is(Tok::Update)) ok = parse_update(step, true);
    else if (is(Tok::Delete)) ok = parse_delete(step, true);
    else if (is(Tok::Select) || is(Tok::Values)) ok = parse_select(&step->select);
    else if (is(Tok::With)) {
      if (!parse_select(&step->select)) return false;
      ok = true;
    } else return syntax_error();
    if (!ok) return false;
    step->span = text_from(start);
    if (!s->steps.push(arena_, step) || !expect(Tok::Semicolon)) return false;
  } while (!is(Tok::EndKey));
  advance();
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The rest

bool Parser::parse_drop(Statement* s) {
  advance();
  switch (token_.type) {
    case Tok::Table: s->kind = StatementKind::DropTable; break;
    case Tok::Index: s->kind = StatementKind::DropIndex; break;
    case Tok::View: s->kind = StatementKind::DropView; break;
    case Tok::Trigger: s->kind = StatementKind::DropTrigger; break;
    default: return syntax_error();
  }
  advance();
  if (is(Tok::If) && peek_type() == Tok::Exists) {
    advance();
    advance();
    s->if_exists = true;
  }
  return parse_qualified(&s->schema, &s->name);
}

bool Parser::parse_alter(Statement* s) {
  advance();
  if (!expect(Tok::Table) || !parse_qualified(&s->schema, &s->name)) return false;
  if (accept(Tok::Rename)) {
    if (accept(Tok::To)) {
      s->kind = StatementKind::RenameTable;
      return parse_name_or_text(&s->new_name);
    }
    s->kind = StatementKind::RenameColumn;
    if (is(Tok::Column) && peek_type() != Tok::To) advance();
    return parse_name(&s->table) && expect(Tok::To) && parse_name(&s->new_name);
  }
  if (accept(Tok::Add)) {
    s->kind = StatementKind::AddColumn;
    if (is(Tok::Column)) advance();
    s->column = arena_.make<ColumnDef>();
    s->definition = arena_.make<TableDef>();
    return s->column && s->definition && parse_column(s->column, s->definition);
  }
  if (accept(Tok::Drop)) {
    s->kind = StatementKind::DropColumn;
    if (is(Tok::Column)) advance();
    return parse_name(&s->table);
  }
  return syntax_error();
}

bool Parser::parse_pragma(Statement* s) {
  s->kind = StatementKind::Pragma;
  advance();
  if (!parse_qualified(&s->schema, &s->name)) return false;
  const bool call = is(Tok::LeftParen);
  if (!call && !is(Tok::Equal)) return true;
  advance();
  s->has_argument = true;
  bool minus = false;
  if (accept(Tok::Minus)) minus = true;
  else (void)accept(Tok::Plus);
  const bool number = is(Tok::Integer) || is(Tok::Float);
  const bool word = at_name() || is(Tok::String) || is(Tok::On) || is(Tok::Delete) || is(Tok::Default);
  if (!number && (minus || !word)) return syntax_error();
  if (!unquote(arena_, token_.text, &s->argument)) [[unlikely]] return false;
  advance();
  if (minus) {
    const ByteView text = arena_.allocate(s->argument.size() + 1);
    if (text.empty()) [[unlikely]] return false;
    text[0] = '-';
    (void)text.dropped(1).copy_from(s->argument.bytes());
    s->argument = StringView(ConstByteView(text));
  }
  return !call || expect(Tok::RightParen);
}

}  // namespace database::sqlite
