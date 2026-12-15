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

// Host test of the script splitter (Database/SqlScript): where the statements of a script begin and end in each dialect, the statement at the caret, and
// quoting. Every script is also cut off at every byte, and filled with odd characters, to see that the scanner never leaves its text.
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include "Database/SqlScript.hpp"

using namespace database;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static TestAllocator g_alloc;

static std::vector<std::string> split(const std::string& text, SqlDialect d) {
  List<SqlSpan> spans(g_alloc);
  std::vector<std::string> out;
  if (!split_script(StringView(text.data(), text.size()), d, &spans)) return {"<failed>"};
  for (const SqlSpan& s : spans)
    for (uint32_t i = 0; i < s.repeat; ++i) out.push_back(text.substr(s.begin, s.end - s.begin));
  return out;
}
using V = std::vector<std::string>;

static const struct {
  SqlDialect dialect;
  const char* text;
  V want;
} kCases[] = {
    {SqlDialect::Standard, "", {}},
    {SqlDialect::Standard, " ;; \n-- only a comment\n;/* and ; another */", {}},
    {SqlDialect::Standard, "SELECT 1; SELECT ';' ;\nSELECT \"a;b\"", {"SELECT 1", "SELECT ';'", "SELECT \"a;b\""}},
    {SqlDialect::Standard, "-- first; one\nSELECT 1 -- tail; x\n;SELECT 2 /* a;b */ + 3;", {"SELECT 1", "SELECT 2 /* a;b */ + 3"}},
    {SqlDialect::Postgres, "SELECT E'it\\';s'; SELECT 'a\\'; SELECT $$a;b$$; SELECT $x$ ; $$ ; $x$, $1;", {"SELECT E'it\\';s'", "SELECT 'a\\'", "SELECT $$a;b$$", "SELECT $x$ ; $$ ; $x$, $1"}},
    {SqlDialect::Postgres, "/* a /* b; */ c; */ SELECT 1;BEGIN; COMMIT", {"SELECT 1", "BEGIN", "COMMIT"}},
    {SqlDialect::Postgres, "CREATE FUNCTION f() RETURNS int LANGUAGE sql BEGIN ATOMIC SELECT 1; SELECT CASE WHEN true THEN 2 END; END; SELECT f();",
     {"CREATE FUNCTION f() RETURNS int LANGUAGE sql BEGIN ATOMIC SELECT 1; SELECT CASE WHEN true THEN 2 END; END", "SELECT f()"}},
    {SqlDialect::MySql, "SELECT 'a\\';b', \"c;d\", `e;f`; # x;y\nSELECT 5--1;SELECT 1 -- z;\n", {"SELECT 'a\\';b', \"c;d\", `e;f`", "SELECT 5--1", "SELECT 1"}},
    {SqlDialect::MySql, "DELIMITER $$\nCREATE PROCEDURE p() BEGIN SELECT 1; END$$\ndelimiter ;\nCALL p();", {"CREATE PROCEDURE p() BEGIN SELECT 1; END", "CALL p()"}},
    {SqlDialect::MySql, "DELIMITER //\nSELECT 1; SELECT 2//\nDELIMITER ;\nSELECT 3", {"SELECT 1; SELECT 2", "SELECT 3"}},
    {SqlDialect::MySql, "CREATE PROCEDURE p(x INT) BEGIN IF x > 1 THEN SELECT IF(x, 1, 2); END IF; again: LOOP LEAVE again; END LOOP; WHILE x DO SET x = 0; END WHILE;"
                        " CASE x WHEN 1 THEN SELECT REPEAT('a', 3); END CASE; IF (x) THEN SELECT 1; END IF; END; SELECT 9;",
     {"CREATE PROCEDURE p(x INT) BEGIN IF x > 1 THEN SELECT IF(x, 1, 2); END IF; again: LOOP LEAVE again; END LOOP; WHILE x DO SET x = 0; END WHILE;"
      " CASE x WHEN 1 THEN SELECT REPEAT('a', 3); END CASE; IF (x) THEN SELECT 1; END IF; END", "SELECT 9"}},
    {SqlDialect::MySql, "BEGIN; UPDATE t SET a = 1; COMMIT;", {"BEGIN", "UPDATE t SET a = 1", "COMMIT"}},
    {SqlDialect::MySql, "/*!40101 SET NAMES utf8 */; SELECT 1", {"/*!40101 SET NAMES utf8 */", "SELECT 1"}},
    {SqlDialect::SqlServer, "DECLARE @a int = 1;\nSELECT @a;\nGO\nSELECT [x;]]GO] \n  go 2 -- twice\nSELECT 'a\nGO\nb'", {"DECLARE @a int = 1;\nSELECT @a;", "SELECT [x;]]GO]", "SELECT [x;]]GO]", "SELECT 'a\nGO\nb'"}},
    {SqlDialect::SqlServer, "SELECT go FROM t\nGO\nGO\n", {"SELECT go FROM t"}},
    {SqlDialect::Sqlite, "CREATE TRIGGER t AFTER INSERT ON a BEGIN INSERT INTO b VALUES (CASE WHEN 1 THEN 2 END); DELETE FROM c; END; SELECT [a;b], `c;d`;",
     {"CREATE TRIGGER t AFTER INSERT ON a BEGIN INSERT INTO b VALUES (CASE WHEN 1 THEN 2 END); DELETE FROM c; END", "SELECT [a;b], `c;d`"}},
    {SqlDialect::Sqlite, "BEGIN; CREATE TABLE \"trigger\" (a); END;", {"BEGIN", "CREATE TABLE \"trigger\" (a)", "END"}},
    {SqlDialect::Oracle, "SELECT q'[it's; a]' , nq'!b;'!' FROM dual; SELECT 2 FROM dual\n/\nSELECT 4\n/ 2 FROM dual;", {"SELECT q'[it's; a]' , nq'!b;'!' FROM dual", "SELECT 2 FROM dual", "SELECT 4\n/ 2 FROM dual"}},
    {SqlDialect::Oracle, "SELECT 1 FROM dual;\n/\nBEGIN NULL; END;\n/\nDECLARE x NUMBER; BEGIN x := 1; END;\n / \nCOMMIT;", {"SELECT 1 FROM dual", "BEGIN NULL; END;", "DECLARE x NUMBER; BEGIN x := 1; END;", "COMMIT"}},
    {SqlDialect::Oracle, "CREATE OR REPLACE EDITIONABLE PACKAGE BODY p IS PROCEDURE a IS BEGIN NULL; END; END;\n/\nCREATE TABLE t (type NUMBER); CREATE TYPE o AS OBJECT (a NUMBER);\n/\nDROP TABLE t;",
     {"CREATE OR REPLACE EDITIONABLE PACKAGE BODY p IS PROCEDURE a IS BEGIN NULL; END; END;", "CREATE TABLE t (type NUMBER)", "CREATE TYPE o AS OBJECT (a NUMBER);", "DROP TABLE t"}},
    {SqlDialect::Oracle, "WITH FUNCTION f RETURN NUMBER IS BEGIN RETURN 1; END; SELECT f FROM dual\n/\nWITH a AS (SELECT 1 x FROM dual) SELECT x FROM a; SELECT 2 FROM dual",
     {"WITH FUNCTION f RETURN NUMBER IS BEGIN RETURN 1; END; SELECT f FROM dual", "WITH a AS (SELECT 1 x FROM dual) SELECT x FROM a", "SELECT 2 FROM dual"}},
    {SqlDialect::Db2, "CREATE PROCEDURE p() BEGIN DECLARE c CURSOR FOR SELECT 1 FROM t; FOR v AS SELECT a FROM t DO SET x = v.a; END FOR; IF x > 1 THEN SET x = 0; END IF; END; VALUES 1;",
     {"CREATE PROCEDURE p() BEGIN DECLARE c CURSOR FOR SELECT 1 FROM t; FOR v AS SELECT a FROM t DO SET x = v.a; END FOR; IF x > 1 THEN SET x = 0; END IF; END", "VALUES 1"}},
    {SqlDialect::Db2, "BEGIN ATOMIC DECLARE x INT; SET x = CASE WHEN 1 = 1 THEN 2 END; END; SELECT 1 FROM t FOR UPDATE; VALUES /* a /* b; */ ; */ 2", {"BEGIN ATOMIC DECLARE x INT; SET x = CASE WHEN 1 = 1 THEN 2 END; END", "SELECT 1 FROM t FOR UPDATE", "VALUES /* a /* b; */ ; */ 2"}},
    {SqlDialect::Db2, "VALUES 1;\n--#SET TERMINATOR @\nVALUES 2; x @\nVALUES 3@\n--#SET TERMINATOR ;\nVALUES 4;", {"VALUES 1", "VALUES 2; x", "VALUES 3", "VALUES 4"}},
    {SqlDialect::Redis, "SET a \"x;y\"\n# note\n\n  GET a  \r\n", {"SET a \"x;y\"", "GET a"}},
    {SqlDialect::Mongo, "db.a.find({\n  x: 'a\\';'\n})\n  .limit(5)\ndb.b.count(); // c;\ndb.c.drop()", {"db.a.find({\n  x: 'a\\';'\n})\n  .limit(5)", "db.b.count()", "db.c.drop()"}},
};

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  for (size_t i = 0; i < sizeof kCases / sizeof kCases[0]; ++i) {
    const V got = split(kCases[i].text, kCases[i].dialect);
    if (got != kCases[i].want) {
      printf("FAILED case %zu:\n", i);
      for (const std::string& s : got) printf("  [%s]\n", s.c_str());
      ++g_failed;
    }
    const std::string text = kCases[i].text;
    static const char kOdd[] = {'\'', '"', '`', '[', '$', '/', '*', ';', '\\', '\0', '\n', '\x80'};
    for (uint8_t d = 0; d <= static_cast<uint8_t>(SqlDialect::Mongo); ++d) {
      for (size_t cut = 0; cut <= text.size(); ++cut) {
        split(text.substr(0, cut), static_cast<SqlDialect>(d));
        if (cut == text.size()) continue;
        for (const char c : kOdd) {
          std::string bent = text;
          bent[cut] = c;
          split(bent, static_cast<SqlDialect>(d));
        }
      }
    }
  }
  {
    List<SqlSpan> spans(g_alloc);
    const char text[] = "  SELECT 1;  SELECT 2;";
    SqlSpan s;
    CHECK(!statement_at(spans, 0, &s));
    CHECK(split_script(text, SqlDialect::Standard, &spans) && spans.count() == 2);
    CHECK(statement_at(spans, 0, &s) && s.begin == 2);
    CHECK(statement_at(spans, 10, &s) && s.begin == 2 && s.end == 10);
    CHECK(statement_at(spans, 12, &s) && s.begin == 2);
    CHECK(statement_at(spans, 13, &s) && s.begin == 13 && statement_at(spans, 99, &s) && s.begin == 13);
  }
  {
    String out(g_alloc);
    CHECK(append_identifier(&out, SqlDialect::Postgres, "a\"b") && append_identifier(&out, SqlDialect::MySql, "a`b") && append_identifier(&out, SqlDialect::SqlServer, "a]b[") &&
          out.view().equals("\"a\"\"b\"`a``b`[a]]b[]"));
    out.clear();
    CHECK(append_literal(&out, SqlDialect::Postgres, "it's\\") && append_literal(&out, SqlDialect::MySql, "it's\\") && append_literal(&out, SqlDialect::SqlServer, "x") &&
          out.view().equals("'it''s\\''it''s\\\\'N'x'"));
  }
  CHECK(g_alloc.live == 0);
  if (g_failed) {
    printf("SqlScriptTest: %d failed\n", g_failed);
    return 1;
  }
  printf("SqlScriptTest: all passed\n");
  return 0;
}
