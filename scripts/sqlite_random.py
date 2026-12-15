#!/usr/bin/env python3
# Random databases and statements for sqlite_differential.py.
import random
import re

INTS = ["0", "1", "2", "3", "5", "-1", "-2", "7", "10", "42", "100", "255", "1000", "9223372036854775807", "-9223372036854775808", "4294967296", "2147483647", "-129", "32768"]
REALS = ["0.0", "1.0", "1.5", "-2.5", "0.1", "1e3", "3.14159", "1e-7", "1e18", "9.2e18", "1e300", "-0.5", "2.5", "100.25", "123456789.987654321"]
TEXTS = ["''", "'a'", "'b'", "'abc'", "'ABC'", "'Abc '", "'1'", "'12'", "'1.5'", "'-3'", "'1e2'", "'0x10'", "' 7 '", "'x''y'", "'12abc'", "'zzz'", "'éè'", "'a%b'", "'hello world'", "'%'", "'_b_'", "'\U0001F600'"]
BLOBS = ["x''", "x'00'", "x'61'", "x'616263'", "x'ff00ff'", "x'31'"]
TYPES = ["int", "integer", "text", "real", "blob", "numeric", "varchar(10)", "", "", "double", "bigint", "decimal(5,2)", "char(3)"]
COLLATE = ["", "", "", "", " collate nocase", " collate rtrim", " collate binary"]


class Random:
    def __init__(self, seed):
        self.r = random.Random(seed)

    def pick(self, items):
        return self.r.choice(items)

    def chance(self, p):
        return self.r.random() < p

    def literal(self):
        k = self.r.random()
        if k < 0.1:
            return "null"
        if k < 0.5:
            return self.pick(INTS[:10]) if self.chance(0.8) else self.pick(INTS)
        if k < 0.65:
            return self.pick(REALS)
        if k < 0.93:
            return self.pick(TEXTS)
        return self.pick(BLOBS)

    def small(self):
        return str(self.r.randint(-3, 12))


class Expressions(Random):
    """Expressions over the columns in `names`."""

    functions = [
        ("abs", 1), ("length", 1), ("lower", 1), ("upper", 1), ("typeof", 1), ("coalesce", 2), ("ifnull", 2), ("nullif", 2), ("substr", 2), ("substr", 3), ("instr", 2), ("replace", 3),
        ("trim", 1), ("trim", 2), ("ltrim", 2), ("rtrim", 1), ("round", 1), ("round", 2), ("hex", 1), ("quote", 1), ("max", 2), ("min", 3), ("sign", 1), ("unicode", 1), ("char", 1), ("like", 2),
        ("glob", 2), ("iif", 3), ("octet_length", 1), ("concat", 2), ("concat_ws", 3), ("zeroblob", 0), ("soundex", 1), ("ceil", 1), ("floor", 1), ("trunc", 1), ("mod", 2), ("unhex", 1),
        ("substring", 3), ("sqrt", 1), ("json_quote", 1), ("json_array", 2), ("json_valid", 1), ("likely", 1),
    ]

    def __init__(self, seed):
        super().__init__(seed)
        self.names = []
        self.subquery = None
        self.windows = False

    def atom(self):
        if self.names and self.chance(0.6):
            return self.pick(self.names)
        return self.literal()

    def expression(self, depth=3):
        if depth <= 0 or self.chance(0.15):
            return self.atom()
        k = self.r.random()
        e = lambda: self.expression(depth - 1)
        if k < 0.22:
            return "(%s %s %s)" % (e(), self.pick(["+", "-", "*", "/", "%", "||", "&", "|", "<<", ">>"]), e())
        if k < 0.48:
            return self.condition(depth)
        if k < 0.53:
            return "%s%s" % (self.pick(["-", "+", "~", "not "]), self.atom() if self.chance(0.5) else "(" + e() + ")")
        if k < 0.58:
            return "cast(%s as %s)" % (e(), self.pick(["int", "text", "real", "numeric", "blob"]))
        if k < 0.64:
            if self.chance(0.5):
                return "case when %s then %s else %s end" % (e(), e(), e())
            return "case %s when %s then %s when %s then %s end" % (e(), e(), e(), e(), e())
        if k < 0.67 and self.subquery:
            return self.subquery(self, depth - 1)
        if k < 0.69:
            return "(%s collate %s)" % (e(), self.pick(["nocase", "rtrim", "binary"]))
        if k < 0.9:
            name, count = self.pick(self.functions)
            if name == "zeroblob":
                return "zeroblob(%s)" % self.pick(["0", "1", "4"])
            if name == "char":
                return "char(%s)" % self.pick(["65", "233", "128512", "0x4e2d", "66,67"])
            if name == "round" and count == 2:
                return "round(%s,%s)" % (e(), self.pick(["0", "1", "2", "5", "-1"]))
            return "%s(%s)" % (name, ",".join(e() for _ in range(count)))
        return self.atom()

    def condition(self, depth=2):
        e = lambda: self.expression(depth - 1)
        k = self.r.random()
        if k < 0.45:
            return "(%s %s %s)" % (e(), self.pick(["=", "<", ">", "<=", ">=", "<>", "is", "is not", "==", "!="]), e())
        if k < 0.58:
            return "(%s %s %s)" % (e(), self.pick(["and", "or"]), e())
        if k < 0.66:
            return "(%s %s %s)" % (e(), self.pick(["isnull", "notnull", "is null", "is not null"]), "") if self.chance(0.0) else "(%s %s)" % (e(), self.pick(["isnull", "notnull", "is null", "is not null"]))
        if k < 0.75:
            return "(%s %s %s and %s)" % (e(), self.pick(["between", "not between"]), self.atom(), self.atom())
        if k < 0.87:
            return "(%s %s (%s))" % (e(), self.pick(["in", "not in"]), ",".join(self.atom() for _ in range(self.r.randint(0, 4))))
        if k < 0.95:
            return "(%s %s %s)" % (e(), self.pick(["like", "glob", "not like"]), self.pick(["'a%'", "'%b%'", "'A*'", "'_b_'", "'[a-c]*'", "'1%'", "'*'", "'%'"]))
        return "((%s,%s) %s (%s,%s))" % (self.atom(), self.atom(), self.pick(["=", "<", ">=", "is", "<>"]), self.atom(), self.atom())


class Table:
    def __init__(self, name, columns, without_rowid=False):
        self.name = name
        self.columns = columns          # [(name, type, generated)]
        self.without_rowid = without_rowid

    def names(self, alias=None):
        prefix = alias + "." if alias else ""
        return [prefix + c[0] for c in self.columns]


FILLS = ['\u00e4\u20ac\U0001f600', 'lorem ipsum ', 'x', '0123456789abcdef']


class Session(Expressions):
    """A random schema and what is done with it."""

    def __init__(self, seed, big=False):
        super().__init__(seed)
        self.tables = []
        self.views = []
        self.out = []
        self.big = big
        self.number = 0
        self.subquery = Session.make_subquery

    def fresh(self, prefix):
        self.number += 1
        return "%s%d" % (prefix, self.number)

    # --- The schema
    def create_table(self):
        name = self.fresh("t")
        count = self.r.randint(1, 6)
        columns, parts, keys = [], [], []
        without = self.chance(0.2)
        rowid_key = self.chance(0.35) and not without
        self.names = []
        for i in range(count):
            column = "c%d" % i
            type_name = self.pick(TYPES)
            text = column + (" " + type_name if type_name else "")
            generated = False
            if i == 0 and rowid_key:
                text = column + " integer primary key" + self.pick(["", "", " autoincrement", " desc", " on conflict replace"])
                type_name = "integer"
            elif i > 0 and self.chance(0.08) and not without:
                self.names = [c[0] for c in columns]
                type_name = "" if type_name in ("real", "double") else type_name   # (SQLite forgets that a computed one is real when it sorts)
                text = column + " " + type_name + " as (%s)%s" % (self.deterministic(), self.pick(["", " stored", " virtual"]))
                generated = True
            else:
                if self.chance(0.15):
                    text += " not null" + self.pick(["", " on conflict ignore", " on conflict replace"])
                if self.chance(0.25):
                    text += " default " + self.pick(["5", "-1", "'dd'", "null", "(1+2)", "1.5", "x'01'", "true", "current"]).replace("current", "''")
                if self.chance(0.1):
                    text += " unique" + self.pick(["", "", " on conflict replace", " on conflict ignore"])
                if self.chance(0.08):
                    text += " check(%s %s %s)" % (column, self.pick(["<>", ">", "is not"]), self.pick(["5", "'b'", "0", "-1"]))
                text += self.pick(COLLATE)
            columns.append((column, type_name, generated))
            parts.append(text)
        plain = [c[0] for c in columns if not c[2]]
        if without or (not rowid_key and self.chance(0.2)):
            chosen = self.r.sample(plain, self.r.randint(1, min(2, len(plain))))
            keys.append("primary key(%s)" % ",".join(c + self.pick(["", "", " desc"]) + self.pick(["", "", "", " collate nocase"] if False else [""]) for c in chosen))
        if self.chance(0.15) and len(plain) > 1:
            keys.append("unique(%s)" % ",".join(self.r.sample(plain, 2)))
        if without and self.chance(0.2):
            pass
        if self.big and self.tables and self.chance(0.5) and plain:
            parent = self.pick(self.tables)
            key = re.search(r"primary key\(([^)]*)\)", self.out[parent.number]) if not parent.rowid_key else None
            target = "c0" if parent.rowid_key else key.group(1).replace(" desc", "") if key else None
            if target and target.count(",") < len(plain):
                keys.append("foreign key(%s) references %s%s%s%s%s" % (",".join(self.r.sample(plain, target.count(",") + 1)), parent.name, "(%s)" % target if self.chance(0.5) else "",
                                                                     self.pick(["", " on delete cascade", " on delete set null", " on delete set default", " on delete restrict", " on delete no action"]),
                                                                     self.pick(["", " on update cascade", " on update set null", " on update set default", " on update restrict"]),
                                                                     self.pick(["", "", " deferrable initially deferred"])))
        self.tables_number = len(self.out)
        self.out.append("create table %s(%s)%s" % (name, ", ".join(parts + keys), " without rowid" if without else ""))
        self.tables.append(Table(name, columns, without))
        self.tables[-1].number = self.tables_number
        self.tables[-1].rowid_key = rowid_key

    def deterministic(self):
        return self.pick(["{0}", "{0}+1", "{0}||'x'", "length({0})", "coalesce({0},0)", "{0}*2", "lower({0})"]).format(self.pick(self.names))

    def create_index(self):
        t = self.pick(self.tables)
        self.names = t.names()
        parts = []
        for _ in range(self.r.randint(1, 3)):
            part = self.pick(self.names) if self.chance(0.85) else "(" + self.deterministic() + ")"
            parts.append(part + self.pick(COLLATE) + self.pick(["", "", "", " desc", " asc"]))
        where = ""
        if self.chance(0.2):
            where = " where %s %s" % (self.pick(self.names), self.pick(["is not null", "> 2", "<> 'a'", "= 1", "< 5 and 1"]))
        self.out.append("create %sindex %s on %s(%s)%s" % (self.pick(["", "", "", "", "unique "]), self.fresh("i"), t.name, ",".join(parts), where))

    def create_view(self):
        name = self.fresh("v")
        select, count = self.select(simple=True)
        self.out.append("create view %s(%s) as %s" % (name, ",".join("c%d" % i for i in range(count)), select))
        self.views.append(Table(name, [("c%d" % i, "", False) for i in range(count)]))

    def create_trigger(self):
        t = self.pick(self.tables)
        into = self.pick(self.tables)
        event = self.pick(["insert", "delete", "update", "update of " + self.pick(t.names())])
        row = "old" if event == "delete" else "new"
        body = []
        for _ in range(self.r.randint(1, 2)):
            self.names = [row + "." + c for c in t.names()]
            k = self.r.random()
            if k < 0.5:
                plain = [c[0] for c in into.columns if not c[2]]
                columns = self.r.sample(plain, self.r.randint(1, len(plain)))
                body.append("insert or ignore into %s(%s) values(%s)" % (into.name, ",".join(columns), ",".join(self.expression(1) for _ in columns)))
            elif k < 0.7:
                body.append("delete from %s where %s = %s" % (into.name, self.pick(into.names()), self.pick(self.names)))
            elif k < 0.9:
                column = self.pick([c[0] for c in into.columns if not c[2]])
                body.append("update or ignore %s set %s = %s where %s = %s" % (into.name, column, self.expression(1), self.pick(into.names()), self.pick(self.names)))
            else:
                body.append("select raise(%s) where %s = 3" % (self.pick(["ignore", "abort, 'stop'", "fail, 'failed'"]), self.pick(self.names)))
        when = " when %s" % self.condition(1) if self.chance(0.3) and not self.names == [] else ""
        self.out.append("create trigger %s %s %s on %s%s begin %s; end" % (self.fresh("g"), self.pick(["before", "after"]), event, t.name, when, "; ".join(body)))

    # --- Queries
    def source(self):
        if self.views and self.chance(0.15):
            return self.pick(self.views)
        return self.pick(self.tables)

    @staticmethod
    def make_subquery(self, depth):
        t = self.source()
        alias = self.fresh("s")
        outer = self.names
        kind = self.r.random()
        self.names = t.names(alias)
        inner = self.pick(self.names)
        link = "%s = %s" % (self.pick(self.names), self.pick(outer)) if outer and self.chance(0.6) else self.condition(1)
        self.names = outer
        source = "%s %s" % (t.name, alias)
        if kind < 0.4:
            return "(select %s(%s) from %s where %s)" % (self.pick(["count", "max", "min", "sum"]), inner, source, link)
        if kind < 0.65:
            return "%sexists(select 1 from %s where %s)" % (self.pick(["", "not "]), source, link)
        if kind < 0.9:
            return "(%s %s (select %s from %s where %s))" % (self.atom(), self.pick(["in", "not in"]), inner, source, link)
        return "(select %s from %s where %s order by 1 limit 1)" % (inner, source, link)

    def select(self, simple=False, columns=None):
        """(text, number of columns)"""
        joins = 1 if self.chance(0.5) else self.r.randint(1, 3)
        sources, names, text = [], [], ""
        for i in range(joins):
            t = self.source()
            alias = self.fresh("a")
            mine = t.names(alias)
            if self.chance(0.1) and not simple:
                inner, count = self.select(simple=True)
                part = "(%s) %s" % (inner, alias)
                # (its columns have no names that could be used)
                part = "(select * from %s) %s" % (t.name, alias)
            else:
                part = "%s %s" % (t.name, alias)
            if i == 0:
                text = part
            else:
                kind = self.pick([",", " join ", " left join ", " left join ", " cross join ", " right join ", " full join ", " inner join "])
                text += kind + part
                if kind != ",":
                    if self.chance(0.8):
                        self.names = names + mine
                        text += " on %s = %s" % (self.pick(mine), self.pick(names)) if self.chance(0.75) else " on " + self.condition(2)
                    elif kind in (" right join ", " full join "):
                        text += " on 1"
            names += mine
        self.names = names
        depth = 1 if simple else 2
        count = columns or self.r.randint(1, 4)
        grouped = not simple and self.chance(0.25)
        where = " where " + self.condition(depth) if self.chance(0.6) else ""
        if self.chance(0.2):
            where += (" and " if where else " where ") + "%s %s %s" % (self.pick(names), self.pick(["=", ">", "<", ">=", "<="]), self.literal())
        if grouped:
            keys = [self.pick(names) if self.chance(0.8) else self.expression(1) + " || ''" for _ in range(self.r.randint(0, 2))]
            result = []
            for _ in range(count):
                if keys and self.chance(0.4):
                    result.append(self.pick(keys))
                else:
                    f = self.pick(["count", "sum", "min", "max", "avg", "total", "count(*)", "count(distinct", "group_concat"])
                    a = self.pick(names)
                    result.append("count(*)" if f == "count(*)" else "count(distinct %s)" % a if f == "count(distinct" else "sum(length(%s))" % a if f == "group_concat" else "%s(%s)" % (f, a))
            text = "select %s from %s%s" % (", ".join(result), text, where)
            if keys:
                text += " group by " + ", ".join(keys)
                if self.chance(0.3):
                    text += " having %s %s %s" % (self.pick(["count(*)", "max(%s)" % self.pick(names), "sum(%s)" % self.pick(names)]), self.pick([">", "<", "<>"]), self.literal())
        else:
            result = [self.pick(names) if self.chance(0.6) else self.expression(depth) for _ in range(count)]
            text = "select %s%s from %s%s" % ("distinct " if self.chance(0.12) else "", ", ".join(result), text, where)
        return text, count

    def query(self):
        text, count = self.select()
        if self.chance(0.12):
            other, _ = self.select(columns=count)
            text += self.pick([" union ", " union all ", " intersect ", " except "]) + other
        if self.chance(0.6):
            terms = self.r.sample(range(1, count + 1), self.r.randint(1, count))
            text += " order by " + ", ".join("%d%s%s" % (t, self.pick(["", " desc", " asc"]), self.pick(["", "", "", " nulls first", " nulls last"])) for t in terms)
            if self.chance(0.3) and len(terms) == count:
                text += " limit %d" % self.r.randint(0, 6) + (" offset %d" % self.r.randint(0, 3) if self.chance(0.4) else "")
        self.out.append(text)

    def window_query(self):
        t = self.source()
        names = t.names()
        order = ",".join(names)
        frame = self.pick(["", "", " rows between %s preceding and %s following" % (self.r.randint(0, 2), self.r.randint(0, 2)), " rows unbounded preceding", " groups between 1 preceding and current row",
                           " rows between unbounded preceding and unbounded following exclude " + self.pick(["ties", "group", "current row", "no others"]), " range between unbounded preceding and current row"])
        function = self.pick(["sum({0})", "count({0})", "min({0})", "max({0})", "avg({0})", "row_number()", "rank()", "dense_rank()", "ntile(3)", "lag({0})", "lead({0},1,'d')", "first_value({0})",
                              "last_value({0})", "nth_value({0},2)", "count(*)", "group_concat(quote({0}))", "percent_rank()", "cume_dist()"]).format(self.pick(names))
        partition = "partition by %s " % self.pick(names) if self.chance(0.5) else ""
        self.out.append("select %s, %s over (%sorder by %s%s) from %s order by %s" % (order, function, partition, order, frame, t.name, ",".join(str(i + 1) for i in range(len(names) + 1))))

    # --- Changes
    def insert(self, rows=None):
        t = self.pick(self.tables)
        plain = [c[0] for c in t.columns if not c[2]]
        columns = plain if self.chance(0.7) else self.r.sample(plain, self.r.randint(1, len(plain)))
        how = self.pick(["", "", "", " or ignore", " or replace", " or fail", " or abort", " or rollback"])
        self.names = []
        value = lambda: self.small() if self.chance(0.5) else self.literal().replace("9223372036854775807", "77")   # (what comes after the last rowid is random)
        rows = rows or self.r.randint(1, 6)
        if self.chance(0.12):
            select, _ = self.select(simple=True, columns=len(columns))
            values = select + " order by %s limit 20" % ",".join(str(i + 1) for i in range(len(columns)))
        else:
            values = "values" + ",".join("(%s)" % ",".join(value() for _ in columns) for _ in range(rows))
        text = "insert%s into %s(%s) %s" % (how, t.name, ",".join(columns), values)
        if how == "" and self.chance(0.15) and not values.startswith("select"):
            target = self.pick(columns)
            text += " on conflict" + (self.pick([" do nothing", "(%s) do update set %s = excluded.%s" % (target, self.pick(plain), target), "(%s) do nothing" % target]))
        if self.chance(0.15):
            self.names = t.names()
            text += " returning " + ", ".join(self.names[:3])
        self.out.append(text)

    def update(self):
        t = self.pick(self.tables)
        plain = [c[0] for c in t.columns if not c[2]]
        self.names = t.names()
        sets = ", ".join("%s = %s" % (c, self.expression(1)) for c in self.r.sample(plain, self.r.randint(1, min(3, len(plain)))))
        text = "update%s %s set %s" % (self.pick(["", "", "", " or ignore", " or replace"]), t.name, sets)
        if self.chance(0.1):
            other = self.pick(self.tables)
            if other is not t:
                text += " from (select max(%s) m from %s) q where q.m = %s" % (self.pick(other.names()), other.name, self.pick(self.names))
                self.out.append(text)
                return
        if self.chance(0.85):
            text += " where " + self.condition(2)
        if self.chance(0.15):
            text += " returning " + ", ".join(self.names[:2])
        self.out.append(text)

    def delete(self):
        t = self.pick(self.tables)
        self.names = t.names()
        text = "delete from %s" % t.name
        if self.chance(0.95):
            text += " where " + self.condition(2)
        if self.chance(0.1):
            text += " returning " + self.names[0]
        self.out.append(text)

    def transaction(self):
        self.out.append(self.pick(["begin", "commit", "rollback", "savepoint a", "savepoint b", "release a", "rollback to a", "rollback to b", "release b", "begin immediate", "commit"]))

    def big_step(self):
        """Changes of many rows and long values, and what is done with whole tables."""
        t = self.pick(self.tables)
        plain = [c[0] for c in t.columns if not c[2]]
        k = self.r.random()
        first, count = self.r.randint(-50, 2000), self.pick([5, 40, 300])
        numbers = "with recursive n(i) as (select %d union all select i + %d from n limit %d) " % (first, self.pick([1, 1, 3, 17]), count)
        if k < 0.45:
            fill = lambda: self.pick(["i", "i", "i * 1.5", "-i", "i % 7", "'k' || i", "printf('%%.*c', i %% %d, 'x')" % self.pick([50, 300, 2000]), "zeroblob(i * 13 % 450 * 2)",
                                      "replace(printf('%%.*c', %d, 'a'), 'a', '%s') || i" % (self.pick([1, 30, 400]), self.pick(FILLS)), "null", "x'00ff' || i"])
            self.out.append(numbers + "insert or %s into %s(%s) select %s from n" % (self.pick(["ignore", "ignore", "replace"]), t.name, ",".join(plain), ",".join(fill() for _ in plain)))
        elif k < 0.6:
            self.out.append("delete from %s where %s" % (t.name, self.pick(["{0} % 3 = 1", "{0} > 100", "length({0}) > 60", "{0} < 60", "{0} is null", "1", "typeof({0}) = 'text'", "{0} between 20 and 900"]).format(self.pick(plain))))
        elif k < 0.7:
            c = self.pick(plain)
            self.out.append("update or %s %s set %s = %s" % (self.pick(["ignore", "replace"]), t.name, c, self.pick(["{0} || 'abcdefghijklmnopqrstuvwxyz'", "substr({0}, 1, 5)", "{0} + 1000", "-{0}", "printf('%.500c', 'z')", "null"]).format(c)) +
                            self.pick(["", " where %s %% 5 = 2" % c, " where length(%s) < 9" % c]))
        elif k < 0.76:
            name = self.fresh("t")
            self.out.append("create table %s as select * from %s order by %s" % (name, t.name, ",".join(str(i + 1) for i in range(len(t.columns)))))
            self.tables.append(Table(name, [(c[0], "", False) for c in t.columns]))
            self.tables[-1].number, self.tables[-1].rowid_key = len(self.out) - 1, False
        elif k < 0.79 and len(self.tables) > 1:
            self.out.append("drop table " + t.name)
            # (there may be views and triggers that use it: nothing is done with those from here on)
            self.tables.remove(t)
            self.views = []
        elif k < 0.83:
            self.out.append(self.pick(["vacuum", "pragma incremental_vacuum", "pragma incremental_vacuum(3)", "pragma wal_checkpoint", "pragma wal_checkpoint(truncate)", "pragma wal_checkpoint(restart)", "reindex",
                                       "pragma journal_mode", "pragma auto_vacuum"]))
        elif k < 0.86:
            column = self.fresh("n")
            self.out.append("alter table %s add column %s %s" % (t.name, column, self.pick(["", "int default 7", "text default 'new'", "real", "not null default x'00'", "int check(%s is not 5)" % column])))
            t.columns.append((column, "", False))
        elif k < 0.88:
            column = self.pick(t.columns)
            name = self.fresh("r")
            self.out.append("alter table %s rename column %s to %s" % (t.name, column[0], name))
            t.columns[t.columns.index(column)] = (name,) + tuple(column[1:])
        elif k < 0.9:
            name = self.fresh("t")
            self.out.append("alter table %s rename to %s" % (t.name, name))
            t.name = name
            self.views = []
        elif k < 0.92 and len(t.columns) > 1:
            column = self.pick(t.columns)
            # (it fails when something uses it, so what it left is asked for)
            self.out.append("alter table %s drop column %s" % (t.name, column[0]))
        elif k < 0.94:
            self.out.append("analyze")
        else:
            self.out.append(self.pick(["pragma table_xinfo(%s)", "pragma table_info(%s)", "pragma index_list(%s)", "pragma foreign_key_list(%s)", "pragma foreign_key_check", "select name, type, tbl_name, sql from sqlite_schema order by 1, 2 -- %s",
                                       "select i.name, x.* from pragma_index_list('%s') i, pragma_index_xinfo(i.name) x order by 1, 2"]).replace("%s", t.name))

    def step(self):
        if self.big and self.chance(0.4):
            return self.big_step()
        k = self.r.random()
        if k < 0.25:
            self.insert()
        elif k < 0.33:
            self.update()
        elif k < 0.38:
            self.delete()
        elif k < 0.42:
            self.transaction()
        elif k < 0.45:
            self.create_index()
        elif k < 0.46:
            self.out.append(self.pick(["reindex", "analyze", "vacuum", "pragma integrity_check", "pragma foreign_key_check"]))
        elif k < 0.47:
            self.create_view()
        elif k < 0.485 and len(self.tables) < 6:
            self.create_table()
        elif k < 0.5:
            self.create_trigger()
        elif k < 0.54:
            self.window_query()
        else:
            self.query()

    def script(self, steps):
        for _ in range(self.r.randint(1, 4)):
            self.create_table()
        for _ in range(self.r.randint(0, 3)):
            self.create_index()
        for _ in range(self.r.randint(2, 6)):
            self.insert(self.r.randint(1, 12))
        for _ in range(steps):
            before = len(self.out)
            self.step()
            # What a change left is looked at right away, so that a difference is found where it begins.
            if not re.match(r"select|with|create (view|trigger)", self.out[before]):
                for t in self.tables:
                    self.out.append("select %s* from %s order by %s" % ("" if t.without_rowid else "rowid, ", t.name, ",".join(str(i + 1) for i in range(len(t.columns)))))
        return self.out


def expression_script(seed, count):
    g = Expressions(seed)
    out = []
    for _ in range(count):
        out.append("select " + ", ".join(g.expression(g.r.randint(1, 4)) for _ in range(g.r.randint(1, 3))))
    return out


def format_script(seed, count):
    """printf(), dates and JSON with random arguments."""
    g = Expressions(seed)
    out = []
    dates = ["'now'", "'2024-02-29'", "'2023-12-31 23:59:59.999'", "'1999-01-01T00:00'", "2460000.5", "0", "1e9", "'12:34'", "'2024-13-01'", "'0000-01-01'", "'9999-12-31'", "'2024-03-10 02:30:00+05:30'", "-5000",
             "'2021-02-29'", "'1969-07-20 20:17:40Z'", "null", "'x'", "1700000000"]
    modifiers = ["'+1 day'", "'-1 month'", "'+3 years'", "'start of month'", "'start of year'", "'start of day'", "'weekday 0'", "'weekday 3'", "'unixepoch'", "'auto'", "'julianday'", "'+1.5 hours'", "'-90 minutes'",
                 "'+0012-01-03'", "'+10:30'", "'-00:00:30.5'", "'subsec'", "'utc'", "'ceiling'", "'floor'", "'+400 days'", "'junk'", "'+1 months'"]
    json = ['{"a":1,"b":[1,2,{"c":null}],"d":"x\\"y"}', "[1,2.5,\"a\",null,true,false]", "{}", "[]", '"s"', "12", '{"a":{"b":{"c":[10,20,30]}}}', "{a:1,'b':+2,c:.5,}", "[1,2", "nope", '{"x":1,"x":2}', "[[1],[2,[3]]]", "1e5", '{"a b":7}', "[-0,0x1f]"]
    paths = ["'$'", "'$.a'", "'$.b[1]'", "'$[0]'", "'$[#-1]'", "'$.a.b.c[2]'", "'$.b[2].c'", "'$[#]'", "'$.\"a b\"'", "'a'", "'$.'", "'$[x]'", "'$.zz'", "'$[1][1][0]'"]
    for _ in range(count):
        k = g.r.random()
        if k < 0.4:
            spec = "%" + g.pick(["", "", "-", "+", " ", "0", "#", "!", ",", "-+", "0!", "+,"]) + g.pick(["", "", "5", "10", "1", "20", "*"]) + g.pick(["", "", ".0", ".2", ".5", ".10", ".17", ".*"])
            spec += g.pick(list("ddfgeGxXoscqQwiu%pE") + ["lld", "ls"])
            args = [g.literal() for _ in range(3)]
            if "*" in spec:
                args = [g.small() for _ in range(spec.count("*"))] + args
            out.append("select printf('<%s>', %s), format('%s|%%s', %s)" % (spec, ", ".join(args), spec, ", ".join(args)))
        elif k < 0.65:
            f = g.pick(["date", "time", "datetime", "julianday", "unixepoch", "strftime('%Y-%m-%d %H:%M:%f %j %w %W %s %J %%',", "strftime('%d|%e|%F|%G-%V|%g|%I|%k|%l|%M|%p|%P|%R|%S|%T|%u|%U',", "timediff"])
            args = [g.pick(dates[1:])]
            if f == "timediff":
                args.append(g.pick(dates[1:]))
            else:
                args += [g.pick(modifiers) for _ in range(g.r.randint(0, 3))]
                if args[0] in ("1e9", "-5000", "1700000000", "'9999-12-31'", "'0000-01-01'"):   # (what 'utc' makes of a time that is none is chance)
                    args = [a for a in args if a != "'utc'"]
            out.append("select %s%s%s)" % (f, "" if "(" in f else "(", ", ".join(args)))
        else:
            j = "'" + g.pick(json).replace("'", "''") + "'"
            if g.chance(0.2):
                j = "jsonb(" + j + ")"
            p, q = g.pick(paths), g.pick(paths)
            v = g.literal() if g.chance(0.6) else "json('[7]')"
            out.append("select " + g.pick([
                "json({j})", "json_extract({j},{p})", "json_extract({j},{p},{q})", "{j} -> {p}", "{j} ->> {p}", "json_set({j},{p},{v})", "json_insert({j},{p},{v})", "json_replace({j},{p},{v},{q},2)",
                "json_remove({j},{p})", "json_remove({j},{p},{q})", "json_type({j},{p})", "json_array_length({j},{p})", "json_array_length({j})", "json_valid({j})", "json_valid({j},6)", "json_error_position({j})",
                "json_patch({j},{v})", "json_pretty({j})", "hex(jsonb({j}))", "hex(jsonb_set({j},{p},{v}))", "json_array({v},{j},json({j}))", "json_object('k',{v},'j',json({j}))",
                "group_concat(quote(key)||quote(value)||type||quote(atom)||id||quote(parent)||fullkey||path,';') from json_tree({j})",
                "group_concat(quote(key)||quote(value)||type||fullkey,';') from json_each({j},{p})", "json_patch({j},'{{\"a\":null,\"n\":[1]}}')",
            ]).format(j=j, p=p, q=q, v=v))
    return out


def file_script(seed, hand_over):
    """Databases of every kind, with many rows and long values; half of them begin as a file of the real SQLite."""
    s = Session(seed, True)
    settings = ["pragma foreign_keys = %s" % s.pick(["on", "off"])]
    start = []
    if s.chance(0.8):
        start.append("pragma page_size = %d" % s.pick([512, 512, 512, 1024, 4096, 8192, 65536]))
    if s.chance(0.5):
        start.append("pragma encoding = '%s'" % s.pick(["UTF-16le", "UTF-16be", "UTF-8"]))
    if s.chance(0.5):
        start.append("pragma auto_vacuum = %d" % s.pick([1, 1, 2]))
    if s.chance(0.4):
        start.append("pragma journal_mode = %s" % s.pick(["wal", "wal", "wal", "delete", "truncate", "persist"]))
    s.r.shuffle(start)
    # (the encoding is fixed by the first thing that is written, which can be the change to WAL)
    start.sort(key=lambda p: "journal" in p)
    if s.chance(0.5):   # (changed pages have to leave the memory before the end of the transaction)
        settings.append("pragma cache_size = %d" % s.pick([1, 10, 30, -20]))
    s.out = start + settings
    out = s.script(30)
    if any("UTF-16" in p for p in start):   # (what becomes of half a character is chance)
        out = [re.sub(r"x'((?:[0-9a-f][0-9a-f])*)'", lambda m: m.group(0) if len(m.group(1)) % 4 == 0 else "x'%s00'" % m.group(1), p).replace("zeroblob(i * 13 % 450 * 2)", "cast(printf('%.*c', i * 13 % 450, 'z') as blob)") for p in out]
    if s.chance(0.5):
        at = s.r.randint(min(len(start) + len(settings) + 1, len(out)), len(out))   # (after the first table: an empty file does not know its encoding)
        out = out[:at] + [hand_over + " " + settings[0]] + settings + [p for p in start if "journal" in p and "wal" not in p] + out[at:]
    return out


def connection_script(seed, steps=60):
    """[(connection, statement)]: three connections that get in each other's way."""
    r = random.Random(seed)
    out = [(0, "pragma page_size = %d" % r.choice([512, 4096])), (0, "pragma journal_mode = %s" % r.choice(["wal", "delete", "persist", "truncate"])),
           (0, "create table t(a integer primary key, b)"), (0, "insert into t values(1, 'one'), (2, 'two')")]
    for _ in range(steps):
        who = r.randrange(3)
        out.append((who, r.choices([
            "select * from t order by a", "select count(*), max(a) from t", "insert into t(b) values(%d)" % r.randrange(100), "insert into t(b) values(printf('%%.*c', %d, 'x'))" % r.randrange(3000),
            "update t set b = b || 'y' where a %% 3 = %d" % r.randrange(3), "delete from t where a = (select %s(a) from t)" % r.choice(["min", "max"]), "begin", "begin immediate", "begin exclusive", "commit",
            "rollback", "savepoint s", "release s", "rollback to s", "create table if not exists u%d(x)" % r.randrange(2), "drop table if exists u%d" % r.randrange(2), "insert into u0 values(1)", "select * from u0",
            "alter table t add column c%d" % r.randrange(3), "pragma wal_checkpoint(%s)" % r.choice(["passive", "truncate"]), "vacuum", "pragma user_version = %d" % r.randrange(9), "pragma user_version",
            "select name from sqlite_schema order by 1", "pragma journal_mode"],
            [12, 6, 8, 6, 5, 4, 9, 4, 2, 14, 5, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 2, 2, 1])[0]))
    return out


def session_script(seed, steps=40):
    return Session(seed).script(steps)
