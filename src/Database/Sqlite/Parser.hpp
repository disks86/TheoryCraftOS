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

// The grammar of SQLite's SQL. Turns text into the trees of Ast.hpp, one statement at a time.
#pragma once
#include "Database/Sqlite/Ast.hpp"
#include "Database/Sqlite/Token.hpp"

namespace database::sqlite {

class Parser {
 public:
  // `sql` must live as long as what is made from it does (it is pointed into). `first_variable`: how many "?" came before.
  Parser(Arena& arena, Fault& fault, const StackLimit& stack, StringView sql, uint64_t at = 0, uint32_t first_variable = 0);

  // The next statement, or nullptr in *out when there is none left.
  [[nodiscard]] bool parse_statement(Statement** out);
  // Only an expression, or only a SELECT, in the whole text.
  [[nodiscard]] bool parse_expression_text(Expr** out);
  [[nodiscard]] bool parse_select_text(Select** out);
  uint64_t position() const { return token_start_; }
  uint32_t variables() const { return variables_; }
  // The name of variable `number` (from 1), or "".
  StringView variable_name(uint32_t number) const;

 private:
  // --- Tokens. token_ is the one that is looked at.
  void advance();
  Tok peek_type(uint32_t ahead = 1);   // what comes after token_
  bool is(Tok type) const { return token_.type == type; }
  bool accept(Tok type) {
    if (token_.type != type) return false;
    advance();
    return true;
  }
  bool expect(Tok type) { return accept(type) || syntax_error(); }
  bool syntax_error();
  bool at_name() const { return token_.type == Tok::Id || token_.type == Tok::QuotedId || is_name_keyword(token_.type); }
  bool parse_name(Name* out);             // a name, quoted or not
  bool parse_name_or_text(Name* out);     // 'x' will do as well
  bool parse_qualified(Name* schema, Name* name);
  StringView text_from(uint64_t start) const;   // the SQL from there up to the end of the last token

  // --- Expressions
  bool parse_expr(Expr** out, uint32_t level = 0);
  bool parse_prefix(Expr** out);
  bool parse_primary(Expr** out);
  bool parse_function(Expr** out, const Name& name, uint64_t start);
  bool parse_case(Expr** out);
  bool parse_raise(Expr** out);
  bool parse_list(Vec<Expr*>* out);
  bool parse_order_list(Vec<OrderTerm>* out);
  bool parse_window(WindowSpec* out);
  bool parse_bound(FrameBound* bound, Expr** offset, bool start);
  bool parse_variable(Expr** out);
  bool make_function(Expr** out, const char* name, Expr* a, Expr* b, Expr* c = nullptr);
  bool finish(Expr* e, uint64_t start);
  Expr* node(Op op, Expr* left = nullptr, Expr* right = nullptr) { return make_expr(arena_, op, left, right); }

  // --- SELECT
  bool parse_with(With** out);
  bool parse_select(Select** out);        // with its WITH, ORDER BY and LIMIT
  bool parse_select_core(Select** out);
  bool parse_result_columns(Vec<ResultColumn>* out);
  bool parse_from(Vec<SourceItem*>* out);
  bool parse_source(SourceItem** out);
  bool parse_limit(Expr** limit, Expr** offset);
  bool at_select() const { return is(Tok::Select) || is(Tok::Values) || is(Tok::With); }

  // --- The other statements
  bool parse_create(Statement* s);
  bool parse_table_definition(Statement* s);
  bool parse_column(ColumnDef* column, TableDef* table);
  bool parse_column_constraints(ColumnDef* column, TableDef* table);
  bool parse_type(StringView* out);
  bool parse_table_constraint(TableDef* table, bool* found);
  bool parse_references(ForeignKeyDef* key);
  bool parse_deferrable(ForeignKeyDef* key);
  bool parse_on_conflict(Conflict* out);
  bool parse_conflict_word(Conflict* out);
  bool parse_indexed_columns(Vec<IndexedColumn>* out);
  bool parse_trigger(Statement* s);
  bool parse_insert(Statement* s, bool in_trigger);
  bool parse_update(Statement* s, bool in_trigger);
  bool parse_delete(Statement* s, bool in_trigger);
  bool parse_target(Statement* s, bool in_trigger);
  bool parse_assignments(Vec<Assignment>* out);
  bool parse_upserts(Statement* s);
  bool parse_returning(Statement* s);
  bool parse_tail(Statement* s);          // ORDER BY and LIMIT of UPDATE and DELETE
  bool parse_alter(Statement* s);
  bool parse_drop(Statement* s);
  bool parse_pragma(Statement* s);

  Arena& arena_;
  Fault& fault_;
  const StackLimit& stack_;
  StringView sql_;
  uint64_t at_;                // behind token_
  uint64_t token_start_ = 0;
  uint64_t last_end_ = 0;      // the end of the token before token_
  Token token_;
  Tok last_type_ = Tok::End;
  uint32_t variables_;
  struct NamedVariable {
    StringView name;
    uint32_t number;
  };
  Vec<NamedVariable> names_;
};

}  // namespace database::sqlite
