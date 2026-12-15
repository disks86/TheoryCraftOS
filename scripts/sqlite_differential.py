#!/usr/bin/env python3
# Compares the SQLite engine in src/Database/Sqlite with the real SQLite (python's sqlite3 module): both run the same statements, and their rows, column
# names and errors have to be the same. Every database file our engine wrote is then checked and read by the real one.
#
#   TMPDIR=$PWD/build/hosttmp/sqlite tests/run_host_tests.sh SqliteTest       builds the runner (the test program itself, started with --run)
#   scripts/sqlite_differential.py --runner <program> [--seed N] [--count N] [--only NAME] [file.sql ...]
#
# A .sql file holds statements separated by ";;"; a line "NEW" starts a new database.
import argparse
import os
import random
import re
import shutil
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sqlite_cases  # noqa: E402
import sqlite_random  # noqa: E402

os.environ["TZ"] = "UTC"
time.tzset()
SLOW = 0.5            # seconds
FOLDER = tempfile.TemporaryDirectory()   # (for the files of the real SQLite)


# In a script: what comes before it is done by the real SQLite, what follows by both, so that our engine goes on with a file that the real one made.
# (The text behind it is run again by our connection, since settings of a connection are not in the file.)
HAND_OVER = "-- hand over:"


def hand_over_at(script):
    return next((i for i, s in enumerate(script) if s.startswith(HAND_OVER)), -1)


def real(value):
    return struct.unpack(">d", bytes.fromhex(value))[0]


class Ours:
    """The answers of our engine to whole scripts, run in one process."""

    def __init__(self, runner, folder):
        self.command = runner.split()
        self.folder = folder
        self.runs = 0

    def run(self, scripts, setup=(), get=True):
        # -> for each script: ([answer of each statement], path of the file it left)
        self.runs += 1
        parts = []
        paths = []
        puts = {}
        for number, script in enumerate(scripts):
            parts.append(b"new\n")
            for command in setup:
                parts.append(command.encode() + b"\n")
            first = hand_over_at(script) + 1
            if first:
                made = os.path.join(self.folder, "made.db")
                db = reference(script[:first], made)[1]
                for suffix in ("", "-wal"):
                    if os.path.exists(made + suffix):
                        puts[id(script)] = puts.get(id(script), 0) + 1
                        shutil.copy(made + suffix, os.path.join(self.folder, "%d.made%s" % (number, suffix)))
                        parts.append(b"put %s /t.db%s\n" % (os.path.join(self.folder, "%d.made%s" % (number, suffix)).encode(), suffix.encode()))
                db.close()
                remove_database(made)
            parts.append(b"open 0 /t.db\n")
            for statement in script[first:]:
                data = statement.encode("utf-8", "surrogateescape")
                parts.append(b"sql 0 %d\n" % len(data) + data + b"\n")
            path = os.path.join(self.folder, "%d-%d.db" % (self.runs, number))
            paths.append(path)
            files = b"".join(b"get /t.db%s %s%s\n" % (suffix, path.encode(), suffix) for suffix in (b"", b"-wal", b"-journal")) if get else b""
            # (every second one is looked at as it is while it is still open, with its log or journal)
            parts.append(files + b"close 0\n" if len(script) % 2 else b"close 0\n" + files)
        run = subprocess.run(self.command, input=b"".join(parts), stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        answers = []
        lines = run.stdout.split(b"\n")
        at = 0

        def block():
            nonlocal at
            out = []
            while at < len(lines):
                line = lines[at]
                at += 1
                if line == b".":
                    return out
                out.append(line)
            return None

        for script in scripts:
            for _ in range(len(setup) + 1):
                block()
            first = hand_over_at(script) + 1
            for _ in range(puts.get(id(script), 0)):
                block()
            opened = block()
            here = [("same",)] * first
            for statement in script[first:]:
                got = block()
                if got is None:
                    here.append(("crash", run.stderr.decode("utf-8", "replace")[-6000:]))
                    break
                here.append(parse_answer(got if not opened else opened))
            answers.append(here)
            if here and here[-1][0] == "crash":
                break
            for _ in range(4 if get else 1):
                block()
        return answers, paths


def parse_answer(lines):
    names, rows = [], []
    for line in lines:
        kind, _, rest = line.partition(b" ")
        if kind == b"c":
            names = [bytes.fromhex(c.split(b"|")[0].decode()) for c in rest.split(b" ")] if rest else []
            rows = []
        elif kind == b"r":
            row = []
            for v in rest.decode().split(" "):
                row.append(None if v == "n" else int(v[1:]) if v[0] == "i" else real(v[1:]) if v[0] == "f" else ("t", bytes.fromhex(v[1:])) if v[0] == "t" else ("b", bytes.fromhex(v[1:])))
            rows.append(tuple(row))
        elif kind == b"e":
            code, _, text = rest.partition(b" ")
            return ("error", code.decode(), text.decode("utf-8", "replace"))
    return ("rows", names, rows)


class TextBytes(bytes):
    pass


NUMBER = [0]


def remove_database(path):
    for suffix in ("", "-wal", "-shm", "-journal"):
        if os.path.exists(path + suffix):
            os.remove(path + suffix)


def reference(script, path=None):
    """The answers of the real SQLite, and its connection, still open."""
    if path is None:
        path = ":memory:"
        if any(re.match(r"\s*(pragma journal_mode|attach|vacuum into|-- hand over)", s, re.I) for s in script):   # (for what needs a file)
            NUMBER[0] += 1
            path = os.path.join(FOLDER.name, "reference%d.db" % (NUMBER[0] % 100))
            remove_database(path)
    db = sqlite3.connect(path, isolation_level=None)
    if path != ":memory:":
        db.execute("pragma synchronous = off")
    db.text_factory = TextBytes
    out = []
    for statement in script:
        if statement.startswith(HAND_OVER):
            if db.in_transaction:
                db.execute("rollback")
            out.append(("same",))
            continue
        end = time.time() + SLOW
        db.set_progress_handler(lambda: time.time() > end, 20000)
        try:
            cursor = db.execute(statement)
            rows = []
            for row in cursor:
                rows.append(tuple(("t", bytes(v)) if isinstance(v, TextBytes) else ("b", bytes(v)) if isinstance(v, bytes) else v for v in row))
                if len(rows) >= 100000:
                    break
            rows = [row for row in rows if row]   # (PRAGMA incremental_vacuum gives rows without columns)
            names = [d[0].encode("utf-8", "surrogateescape") for d in cursor.description] if cursor.description else []
            cursor.close()
            out.append(("rows", names, rows))
        except sqlite3.Warning as e:
            out.append(("skip", str(e)))
        except sqlite3.Error as e:
            out.append(("error", getattr(e, "sqlite_errorname", ""), str(e)))
        except (UnicodeError, ValueError) as e:
            out.append(("skip", str(e)))
    return out, db


def same_value(a, b):
    if type(a) is float and type(b) is float:
        return a == b or (a != a and b != b)
    return type(a) is type(b) and a == b


def nearly_same(statement, a, b):
    """1 and 1.0 are one group: which of them stands for it depends on the order."""
    return re.search("group by|distinct|union|intersect|except|over \\(", statement) is not None and sorted(a, key=repr_key) == sorted(b, key=repr_key)


def repr_key(row):
    return repr(tuple(float(v) if type(v) is int and abs(v) < 1 << 53 else v for v in row))


def same_rows(a, b):
    return len(a) == len(b) and all(len(x) == len(y) and all(same_value(p, q) for p, q in zip(x, y)) for x, y in zip(a, b))


def compare(statement, ours, theirs, orders):
    """What is different, or None."""
    if theirs[0] == "skip" or ours[0] == "same":
        return None
    if "wal_checkpoint" in statement and ours[0] == theirs[0] == "rows":   # (the log may be shorter or longer)
        ours, theirs = [("rows", a[1], [r[:1] for r in a[2]]) for a in (ours, theirs)]
    if ours[0] != theirs[0]:
        # (SQLite computes constant functions before it knows whether they are needed, and so finds errors that nobody would have met)
        if (theirs if theirs[0] == "error" else ours)[2] in ("integer overflow", "string or blob too big", "JSON cannot hold BLOB values"):
            return None
        return "kind"
    if ours[0] == "error":
        if ours[2] != theirs[2].replace("\n", " "):
            # (which of two names that are not there is told first)
            return None if ours[2].startswith("no such ") and theirs[2].startswith("no such ") else "message"
        return None if theirs[1] in (ours[1], "unknown") else "code"
    if len(ours[2]) == len(theirs[2]) == 100000:   # (there are more, and in what order they come is not fixed)
        return None
    if not same_rows(ours[2], theirs[2]):
        if sorted(map(repr, ours[2])) != sorted(map(repr, theirs[2])):
            return None if nearly_same(statement, ours[2], theirs[2]) else "rows"
        # (rows that are equal in what they are sorted by can come in any order)
        terms = re.search(r"order by ((\d+( asc| desc)?( nulls (first|last))?,? ?)+)$", statement)
        if terms:
            columns = [int(t.split()[0]) - 1 for t in terms.group(1).split(",")]
            if len(ours[2]) == len(theirs[2]) and all(p[c] == q[c] for p, q in zip(ours[2], theirs[2]) for c in columns):
                return None
        if orders:
            return "order"
    if ours[1] != theirs[1] and not re.match(r"\s*alter", statement, re.I):
        return "names"
    return None


def show(answer, limit=700):
    if answer[0] == "rows":
        text = "%d rows %s %s" % (len(answer[2]), [n.decode("utf-8", "replace") for n in answer[1]], [tuple(v[1] if isinstance(v, tuple) and v[0] == "t" else v for v in r) for r in answer[2]])
    else:
        text = " ".join(map(str, answer))
    return text if len(text) <= limit or answer[0] == "crash" else text[:limit] + "..."


def both(ours, theirs):
    """The two answers for the report; of many rows those that are different."""
    if ours[0] == theirs[0] == "rows" and len(ours[2]) + len(theirs[2]) > 8:
        a = [r for r, q in zip(ours[2], theirs[2]) if not same_rows([r], [q])] + ours[2][len(theirs[2]):]
        b = [q for r, q in zip(ours[2], theirs[2]) if not same_rows([r], [q])] + theirs[2][len(ours[2]):]
        return ["ours:   %d of %d rows: %s" % (len(a), len(ours[2]), str(a)[:400]), "SQLite: %d of %d rows: %s" % (len(b), len(theirs[2]), str(b)[:400])]
    return ["ours:   " + show(ours), "SQLite: " + show(theirs)]


def content(db):
    """Everything in a database: its schema and the rows of its tables."""
    out = {}
    db.text_factory = TextBytes
    for kind, name, sql in db.execute("SELECT type, name, sql FROM sqlite_schema ORDER BY 1, 2").fetchall():
        name = bytes(name).decode()
        out[bytes(kind).decode() + " " + name] = sql
        if bytes(kind) == b"table":
            try:
                out["rows " + name] = sorted(map(repr, db.execute('SELECT * FROM "%s"' % name.replace('"', '""')).fetchall()))
            except sqlite3.Error as e:
                out["rows " + name] = str(e)
    return out


class Report:
    def __init__(self, most):
        self.most = most
        self.statements = self.different = self.files = 0
        self.kinds = {}

    def problem(self, kind, *text):
        self.different += 1
        self.kinds[kind] = self.kinds.get(kind, 0) + 1
        if self.different <= self.most:
            print("--- " + kind, flush=True)
            for line in text:
                print("   ", line)


def has_order(statement):
    while "(" in statement:   # (not the one of a subquery)
        less = re.sub(r"\([^()]*\)", "", statement)
        if less == statement:
            break
        statement = less
    return re.search(r"order\s+by", statement, re.I) is not None


def differs(ours, scripts):
    """For each script whether the last statement's answer is different."""
    out = []
    at = 0
    while at < len(scripts):
        part = scripts[at:]
        answers, _ = ours.run(part, get=False)
        for script, got in zip(part, answers):
            expected, db = reference(script)
            db.close()
            crash = bool(got) and got[-1][0] == "crash"
            out.append(crash or (len(got) == len(script) and compare(script[-1], got[-1], expected[-1], has_order(script[-1])) is not None))
        at += max(len(answers), 1)
    return out


def prepare(script):
    """(script, answers, connection) without the statements that take SQLite itself too long."""
    while True:
        answers, db = reference(script)
        slow = {i for i, a in enumerate(answers) if a[0] == "error" and a[1] == "SQLITE_INTERRUPT"}
        if not slow:
            return script, answers, db
        db.close()
        script = [s for i, s in enumerate(script) if i not in slow]


def bad_files(ours, scripts):
    """For each script whether the file it leaves is not as it should be."""
    out = []
    at = 0
    while at < len(scripts):
        part = scripts[at:]
        answers, paths = ours.run(part)
        for script, path in zip(part, paths[:len(answers)]):
            _, db = reference(script)
            quiet = Report(0)
            check_file(path, script, db, quiet)
            db.close()
            out.append(quiet.different > 0)
        at += max(len(answers), 1)
    return out


def reduce(ours, script, differs=differs):
    """Leaves out statements for as long as the last one still gives different answers."""
    size = max(len(script) // 2, 1)
    end = time.time() + 60
    while len(script) > 1 and time.time() < end:
        starts = list(range(0, len(script) - 1, size))
        tries = [script[:i] + script[min(i + size, len(script) - 1):] for i in starts]
        good = [i for i, bad in zip(starts, differs(ours, tries)) if bad]
        # As many of the pieces that are not needed as can go at once.
        while len(good) > 1:
            less = [s for k, s in enumerate(script) if k == len(script) - 1 or not any(i <= k < i + size for i in good)]
            if differs(ours, [less])[0]:
                break
            good = good[:len(good) // 2]
        if good:
            script = [s for k, s in enumerate(script) if k == len(script) - 1 or not any(i <= k < i + size for i in good)]
        if good and size > 1:
            size = min(size, max(len(script) // 2, 1))
        elif size > 1:
            size //= 2
        elif not good:
            break
    return script


def run_scripts(ours, scripts, report, batch=40, order=has_order, context=True, check_files=True, first_only=False):
    at = 0
    while at < len(scripts):
        ready = [prepare(s) for s in scripts[at:at + batch]]
        part = [r[0] for r in ready]
        answers, paths = ours.run(part, get=check_files)
        for (script, expected, db), got, path in zip(ready, answers, paths):
            last_ok = None
            for number, (statement, a, b) in enumerate(zip(script, got, expected)):
                report.statements += 1
                if a[0] == "crash":
                    small = reduce(ours, script[:number + 1]) if first_only and report.different < report.most else [statement]
                    report.problem("crash", *small, *a[1].split("\n"))
                    last_ok = number
                    break
                what = compare(statement, a, b, order(statement))
                if what == "message" and a[1].startswith("SQLITE_CONSTRAINT") and b[1].startswith("SQLITE_CONSTRAINT"):
                    continue               # (two rows break a rule: which is seen first depends on the plan)
                if first_only and b[0] == "error" and (b[2] == "datatype mismatch" or b[1].startswith("SQLITE_CORRUPT")):
                    last_ok = number       # (SQLite keeps the rows before it in a transaction, we do not; and it has errors of its own with blobs as UTF-16 text)
                    break
                if what and first_only:
                    last_ok = number       # (what follows is different too)
                    if report.different < report.most:
                        small = reduce(ours, script[:number + 1])
                        a, b = ours.run([small], get=False)[0][0][-1], reference(small)[0][-1]
                        report.problem(what, *small, *both(a, b))
                    else:
                        report.problem(what)
                    break
                if what:
                    before = [s for s in script[:number] if not re.match(r"\s*(select|with|values|pragma)", s, re.I)] if context else []
                    report.problem(what, *(["after: " + "; ".join(before)[-900:]] if before else []), statement, *both(a, b))
            if last_ok is None and check_files:
                before = report.different
                check_file(path, script, db, report if not first_only else Report(0))
                if first_only and bad_files(ours, [script])[0]:
                    small = reduce(ours, script + ["select 1"], bad_files) if before < report.most else script
                    path = ours.run([small])[1][0]
                    again = reference(small)[1]
                    check_file(path, small, again, report, whole=True)
                    again.close()
                elif first_only:
                    report.files += 1
            db.close()
        for _, _, db in ready:
            db.close()
        for path in paths:
            remove_database(path)
        done = len(answers)
        at += max(done, 1)
    return report


def check_file(path, script, db, report, expected=None, whole=False):
    said = ";;\n    ".join(script) if whole else "; ".join(script)[-1500:]
    report.files += 1
    if db is not None and db.in_transaction:
        db.rollback()
    try:
        theirs = expected if expected is not None else content(db)
        if not os.path.exists(path):
            report.problem("no file", "; ".join(script)[-600:])
            return
        other = sqlite3.connect(path, isolation_level=None)
        result = other.execute("PRAGMA integrity_check").fetchall()
        if result != [("ok",)] and not (result and "unknown" in result[0][0]):
            report.problem("integrity", said, result[:5])
        ours = content(other)
        if ours != theirs:
            names = [n for n in sorted(set(ours) | set(theirs)) if ours.get(n) != theirs.get(n)]
            report.problem("content", said, *["%s: ours %s, SQLite %s" % (n, str(ours.get(n))[:300], str(theirs.get(n))[:300]) for n in names[:3]])
        other.close()
    except sqlite3.Error as e:
        report.problem("file", "; ".join(script)[-1500:], str(e))
    remove_database(path)


def read_sql(path):
    scripts = [[]]
    for statement in open(path, encoding="utf-8", errors="surrogateescape").read().split(";;"):
        statement = statement.strip()
        if statement == "NEW":
            scripts.append([])
        elif statement:
            scripts[-1].append(statement)
    return [s for s in scripts if s]


def crash_units(script, most):
    """(setup, transactions) of a script: the statements that work and change something."""
    keep = [s for s in script if not re.match(r"\s*(--|begin|commit|end|rollback|savepoint|release|attach|detach|pragma (integrity|wal_ch|journal_mode$)|select|values|explain)", s, re.I)]
    while True:   # (a statement that fails can have done something all the same)
        answers, db = reference(keep)
        good = [s for s, a in zip(keep, answers) if a[0] == "rows"]
        if good == keep:
            break
        db.close()
        keep = good
    size = db.execute("select (select page_count from pragma_page_count) * (select page_size from pragma_page_size)").fetchone()[0]
    db.close()
    if size > 200000:   # (every state is a copy of it)
        return None
    writes = [i for i, s in enumerate(keep) if not re.match("\\s*pragma", s, re.I)]
    if len(writes) < 2:
        return None
    first = writes[max(len(writes) - most, 1)]
    return keep[:first], keep[first:]


def dump(path):
    """What the real SQLite finds in a file, or what is wrong with it."""
    db = sqlite3.connect(path)
    db.text_factory = bytes
    try:
        result = db.execute("pragma integrity_check").fetchall()
        return "integrity: %s" % result[:3] if result != [(b"ok",)] else repr(sorted(content(db).items()))
    except sqlite3.Error as e:
        return "error: " + str(e)
    finally:
        db.close()


def run_crashes(ours, scripts, report, seeds=4):
    """The machine stops, or the disk fails, at every step of every transaction: the real SQLite has to find the content from before it or from after it."""
    states = failures = 0
    folder = os.path.join(ours.folder, "crash")
    os.makedirs(folder, exist_ok=True)
    for setup, units in scripts:
        text = ";;".join(["; ".join(setup)] + units).encode("utf-8", "surrogateescape")
        run = subprocess.run(ours.command, input=b"crash %s %d %d\n" % (folder.encode(), seeds, len(text)) + text + b"\n", stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        report.statements += len(units)
        said = ["; ".join(setup)] + units
        if run.returncode:
            report.problem("crash", *said, run.stderr.decode("utf-8", "replace")[-6000:])
            continue
        files, wrong = [], []
        for line in run.stdout.decode("utf-8", "replace").split("\n"):
            if line.startswith("f "):
                files.append(line[2:].rsplit(" ", 1))
            elif line.startswith("x "):
                wrong.append(line[2:])
            elif line.startswith("n "):
                states += int(line.split()[1])
                failures += int(line.split()[2])
        expected = [dump(path) for path, _ in files[:len(units) + 1]]
        wrong += ["file %d: %s" % (i, e) for i, e in enumerate(expected) if not e.startswith("[")]
        for path, unit in files[len(units) + 1:]:
            found = dump(path)
            if found not in expected[int(unit):int(unit) + 2]:
                wrong.append("unit %s, %s: the real SQLite finds %s" % (unit, os.path.basename(path), found[:300]))
        report.files += len(files)
        if wrong:
            report.problem("after a crash", *said, *wrong[:6])
        shutil.rmtree(folder)
        os.makedirs(folder)
    print("%d states after a crash, %d failures of the disk" % (states, failures))


def ask(db, statement):
    try:
        return ("rows", [], [tuple(("t", bytes(v)) if isinstance(v, TextBytes) else v for v in row) for row in db.execute(statement).fetchall() if row])
    except sqlite3.Error as e:
        return ("error", getattr(e, "sqlite_errorname", ""), str(e))


def run_connections(ours, scripts, report):
    """Several connections to one file take turns: who sees what, and who is told to wait."""
    waited = 0
    for script in scripts:
        path = os.path.join(ours.folder, "shared.db")
        remove_database(path)
        people = [sqlite3.connect(path, isolation_level=None, timeout=0, cached_statements=0) for _ in range(3)]
        expected = []
        for db in people:
            db.text_factory = TextBytes
        for who, statement in script:
            expected.append(ask(people[who], statement))
        parts = [b"new\n"] + [b"open %d /t.db\nsql %d 21\npragma busy_timeout=0\n" % (i, i) for i in range(3)]
        parts += [b"sql %d %d\n" % (who, len(s.encode())) + s.encode() + b"\n" for who, s in script]
        mine = os.path.join(ours.folder, "ours.db")
        parts += [b"close %d\n" % i for i in range(3)] + [b"get /t.db%s %s%s\n" % (x, mine.encode(), x) for x in (b"", b"-wal")]
        run = subprocess.run(ours.command, input=b"".join(parts), stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        blocks = run.stdout.split(b".\n")[7:]
        report.statements += len(script)
        if run.returncode:
            report.problem("crash", *["%d: %s" % s for s in script], run.stderr.decode("utf-8", "replace")[-6000:])
            continue
        for number, ((who, statement), block, theirs) in enumerate(zip(script, blocks, expected)):
            got = parse_answer([b for b in block.split(b"\n") if b])
            if "wal_checkpoint" in statement and got[0] == theirs[0] == "rows":   # (how far it gets is no promise)
                continue
            waits = [a[0] == "error" and a[1].startswith(("SQLITE_BUSY", "SQLITE_LOCKED")) for a in (got, theirs)]
            if waits[0] != waits[1]:   # (who waits for whom depends on when a statement looks at the file: SQLite prepares it before it takes the locks)
                waited += 1
                break
            what = compare(statement, (got[0], [], got[2]) if got[0] == "rows" else got, theirs, has_order(statement))
            if what:
                report.problem(what, *["%d: %s" % s for s in script[max(number - 25, 0):number + 1]], "ours:   %s" % str(got)[:500], "SQLite: %s" % str(theirs)[:500])
                break
        else:
            for db in people[1:]:
                db.close()
            if people[0].in_transaction:
                people[0].rollback()
            check_file(mine, ["%d: %s" % s for s in script], people[0], report)
        for db in people:
            db.close()
        remove_database(mine)
    print("%d scripts ended early because only one of the two had to wait" % waited)
    return report


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--runner", required=True)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--count", type=int, default=200)
    parser.add_argument("--only", default="", help="cases, expressions, formats, sessions, files, connections or crashes")
    parser.add_argument("--show", type=int, default=20)
    parser.add_argument("files", nargs="*")
    options = parser.parse_args()
    if not options.runner.startswith("/"):
        options.runner = os.path.abspath(options.runner)
    report = Report(options.show)
    with tempfile.TemporaryDirectory() as folder:
        ours = Ours(options.runner, folder)
        for path in options.files:
            run_scripts(ours, read_sql(path), report)
        first, count = options.seed * 1000000, options.count
        wanted = lambda name: (not options.only and not options.files) or options.only == name
        if wanted("cases"):
            run_scripts(ours, sqlite_cases.SCRIPTS, report)
            run_crashes(ours, [([c[0]], c[1:]) for c in sqlite_cases.CRASHES], report)
        if wanted("expressions"):
            run_scripts(ours, [sqlite_random.expression_script(first + i, 50) for i in range(count)], report, context=False)
        if wanted("formats"):
            run_scripts(ours, [sqlite_random.format_script(first + i, 50) for i in range(count)], report, context=False)
        if wanted("sessions"):
            run_scripts(ours, [sqlite_random.session_script(first + i) for i in range(count)], report, first_only=True)
        if wanted("files"):
            run_scripts(ours, [sqlite_random.file_script(first + i, HAND_OVER) for i in range(count)], report, first_only=True)
        if wanted("connections"):
            run_connections(ours, [sqlite_random.connection_script(first + i) for i in range(count)], report)
        if wanted("crashes"):
            run_crashes(ours, [c for c in (crash_units(sqlite_random.file_script(first + i, HAND_OVER), 4) for i in range(count)) if c], report)
    print("%d statements, %d files checked, %d differences %s" % (report.statements, report.files, report.different, report.kinds or ""))
    return 1 if report.different else 0


if __name__ == "__main__":
    sys.exit(main())
