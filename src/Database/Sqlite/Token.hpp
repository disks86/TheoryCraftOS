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

// Cutting SQL into words.
#pragma once
#include "Database/Sqlite/Common.hpp"

namespace database::sqlite {

enum class Tok : uint8_t {
  End, Illegal, Id, QuotedId /* "x": a text when there is no column of that name */, String, Integer, Float, Blob, Variable,
  LeftParen, RightParen, Semicolon, Comma, Dot, Plus, Minus, Star, Slash, Percent, Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual, Concat, BitAnd, BitOr, BitNot,
  ShiftLeft, ShiftRight, Arrow, ArrowArrow,
  // Keywords
  Abort, Action, Add, After, All, Alter, Always, Analyze, And, As, Asc, Attach, Autoincrement, Before, Begin, Between, By, Cascade, Case, Cast, Check, Collate, Column, Commit,
  Conflict, Constraint, Create, Cross, Current, CurrentDate, CurrentTime, CurrentTimestamp, Database, Default, Deferrable, Deferred, Delete, Desc, Detach, Distinct, Do, Drop,
  Each, Else, EndKey, Escape, Except, Exclude, Exclusive, Exists, Explain, Fail, Filter, First, Following, For, Foreign, From, Full, Generated, Glob, Group, Groups, Having,
  If, Ignore, Immediate, In, Index, Indexed, Initially, Inner, Insert, Instead, Intersect, Into, Is, IsNull, Join, Key, Last, Left, Like, Limit, Match, Materialized, Natural,
  No, Not, Nothing, NotNull, Null, Nulls, Of, Offset, On, Or, Order, Others, Outer, Over, Partition, Plan, Pragma, Preceding, Primary, Query, Raise, Range, Recursive,
  References, Regexp, Reindex, Release, Rename, Replace, Restrict, Returning, Right, Rollback, Row, Rows, Savepoint, Select, Set, Table, Temp, Then, Ties, To, Transaction,
  Trigger, Unbounded, Union, Unique, Update, Using, Vacuum, Values, View, Virtual, When, Where, Window, With, Without,
};

struct Token {
  Tok type = Tok::End;
  StringView text;   // as it is in the SQL
};

// Reads the token at `*at` and moves behind it; blanks and comments are passed over.
Token next_token(StringView sql, uint64_t* at);
// Whether a keyword may also be a name where a name is expected.
bool is_name_keyword(Tok type);
// Whether a name has to be quoted to be read back as that name.
bool needs_quotes(StringView name);
// Takes the quotes off a name or a text ('it''s', "a""b", [a], `a`); anything else is left alone.
[[nodiscard]] bool unquote(Arena& arena, StringView text, StringView* out);

}  // namespace database::sqlite
