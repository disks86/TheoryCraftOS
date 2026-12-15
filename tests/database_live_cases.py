"""What database_live.py asks each server, and what must come back (regular expressions, in order)."""
import re
import socket
import threading


def tls_cases(r, kind, user, db):
    r.case(f'{kind}: TLS with a certificate that is checked', r.url(kind, user, db, 'sslmode=require'), ['.ping'], ['encrypted=1', '# ok'])
    r.case(f'{kind}: TLS for an address', r.url(kind, user, db, 'sslmode=require', host='127.0.0.1'), [], ['encrypted=1'])
    r.case(f'{kind}: TLS refuses a certificate of somebody else', r.url(kind, user, db, 'sslmode=require'), [], ['^! connect TLS failed .*not signed by anyone'], ca='other.pem')
    r.case(f'{kind}: TLS with any certificate', r.url(kind, user, db, 'sslmode=no-verify'), [], ['encrypted=1'], ca='other.pem')


def postgres(r, pw):
    u = lambda user='postgres', db='postgres', options='', **k: r.url('postgres', user, db, options, **k)
    r.case('postgres: users for the other ways to sign in', u(), [
        f"SET password_encryption='md5'", f"CREATE USER md5user PASSWORD '{pw}'", "SET password_encryption='scram-sha-256'", f"CREATE USER plainuser PASSWORD '{pw}'", f"CREATE USER tlsonly PASSWORD '{pw}'",
        'CREATE DATABASE shop'], ['connected postgres version=1[0-9]', 'CREATE DATABASE'])
    r.case('postgres: prefers TLS', u(), [], ['encrypted=1'])
    r.case('postgres: plain, SCRAM', u(options='sslmode=disable'), ['SELECT 1 AS one'], ['encrypted=0', r'^: one$', r'^= 1$', '# SELECT'])
    r.case('postgres: MD5 password', u('md5user', options='sslmode=disable'), ['SELECT current_user'], ['^= md5user'])
    r.case('postgres: clear password', u('plainuser'), ['SELECT current_user'], ['^= plainuser'])
    r.case('postgres: a user who must use TLS', u('tlsonly'), ['SELECT current_user'], ['encrypted=1', '^= tlsonly'])
    r.case('postgres: wrong password', u(password='wrong'), [], [r'^! connect authentication failed \[28P01\]'])
    r.case('postgres: no such database', u(db='nope'), [], [r'^! connect .* \[3D000\]'])
    tls_cases(r, 'postgres', 'postgres', 'shop')
    r.case('postgres: types', u(db='shop'), [
        "SELECT true, 1::smallint, 9223372036854775807::bigint, 1.5::real, 0.1::float8, 12345678901234567890.123456789::numeric, 'NaN'::numeric, NULL, 'Grüße 你好 🙂'",
        "SELECT '2024-02-29'::date, '24:00'::time, '2024-01-02 03:04:05.678+02'::timestamptz AT TIME ZONE 'UTC', '1 year 2 days'::interval, ARRAY[1,2,NULL], '{\"a\":[1]}'::jsonb, '10.0.0.0/8'::cidr, 'a1b2c3d4-0000-0000-0000-000000000000'::uuid, int4range(1,5), B'101', '<a/>'::xml",
        ".hex SELECT '\\x00ff10'::bytea", "SELECT repeat('x', 100000) AS big, length(repeat('x', 100000))"],
        [r'^= (t|true)\|1\|9223372036854775807\|1\.5\|0\.1\|12345678901234567890\.123456789\|NaN\|\\N\|Grüße 你好 🙂$', r'^= 2024-02-29\|24:00:00\|2024-01-02 01:04:05\.678\|1 year 2 days\|\{1,2,NULL\}\|\{"a": \[1\]\}\|10\.0\.0\.0/8\|a1b2c3d4-.*\|\[1,5\)\|101\|<a/>$', '^= 00ff10$', r'x{1000}\|100000$'])
    r.case('postgres: parameters', u(db='shop'), [
        ".params i:42 r:2.5 t:it's b:00ff n y ;; SELECT ?::int, ?::float8, ?::text, ?::bytea, ?::text, ?::bool, '?' AS q", ".params i:7 ;; SELECT ? + 1", ".params t:abc ;; SELECT ?::int", ".params i:1 ;; SELECT '{\"a\":1}'::jsonb ?? 'a', ?::int"],
        [r"^= 42\|2\.5\|it's\|.*\|\\N\|(t|true)\|\?$", '^= 8$', r'^! server error \[22P02\]', r'^= (t|true)\|1$'])
    r.case('postgres: transactions, errors, notices', u(db='shop'), [
        'CREATE TABLE t (id serial PRIMARY KEY, name text UNIQUE)', '.begin', "INSERT INTO t(name) VALUES ('a'),('b')", '.rollback', 'SELECT count(*) FROM t', '.begin', "INSERT INTO t(name) VALUES ('a')", '.scope', '.commit', 'SELECT count(*) FROM t',
        "INSERT INTO t(name) VALUES ('a')", 'SELECT 1; SELECT 2; SELECT nope', 'SELECT 3', "DO $$ BEGIN RAISE NOTICE 'hello; there'; END $$", 'DROP TABLE IF EXISTS never', 'SELEC'],
        ['INSERT.*changed=2', '^= 0$', r'^= shop\|public\|1$', '^= 1$', r'^! server error \[23505\]', '^= 1$', '^= 2$', r'^! server error \[42703\]', '^= 3$', '^~ .*hello; there', '^~ .*does not exist', r'^! server error \[42601\]'])
    r.case('postgres: cancelling, then going on', u(db='shop'), ['.cancel 500 SELECT pg_sleep(20)', 'SELECT 5', '.cancel 300 SELECT count(*) FROM generate_series(1,100000000000)', '.ping'], ['^! cancelled', '^= 5$', '^! cancelled', '# ok'])
    r.case('postgres: an answer over the limit', u(db='shop', options='max_result_bytes=100000'), ['SELECT generate_series(1,1000000)', 'SELECT 6'], ['^! answer too large', '^= 6$'])
    r.case('postgres: COPY does not hang', u(db='shop'), ['COPY t TO STDOUT', 'COPY t FROM STDIN', 'SELECT 7; COPY t TO STDOUT', 'SELECT 8'], ['^! not supported', '^! not supported', '^= 7$', '^! not supported', '^= 8$'])
    r.case('postgres: a hundred thousand rows', u(db='shop'), ["SELECT g, 'row ' || g FROM generate_series(1,100000) g"], [r'^= 1\|row 1$', 'rows=100000'])
    r.case('postgres: objects', u(db='shop'), [
        'CREATE SCHEMA "Sales Dept"', 'CREATE TYPE mood AS ENUM (\'sad\', \'ok\')', 'CREATE TABLE "Sales Dept"."Order ""x""" (a int NOT NULL, b numeric(10,2) DEFAULT 1.5, c varchar(40)[], m mood, g int GENERATED ALWAYS AS (a * 2) STORED, PRIMARY KEY (a, b), CHECK (a > 0))',
        'CREATE TABLE child (id int GENERATED ALWAYS AS IDENTITY, a int, b numeric, FOREIGN KEY (a, b) REFERENCES "Sales Dept"."Order ""x""" ON DELETE CASCADE)', 'CREATE INDEX part ON child (lower(a::text)) WHERE a > 5',
        'CREATE VIEW v AS SELECT a, count(*) FROM child GROUP BY a', 'CREATE MATERIALIZED VIEW mv AS SELECT 1 AS x', 'CREATE SEQUENCE seq START 5', "COMMENT ON TABLE child IS 'a child'",
        "CREATE FUNCTION add(a int, b int DEFAULT 1) RETURNS int LANGUAGE sql AS 'SELECT a+b'", "CREATE PROCEDURE p() LANGUAGE plpgsql AS 'BEGIN END'", "CREATE FUNCTION tf() RETURNS trigger LANGUAGE plpgsql AS 'BEGIN RETURN NEW; END'",
        'CREATE TRIGGER trg BEFORE INSERT ON child FOR EACH ROW EXECUTE FUNCTION tf()', 'CREATE TABLE parts (k int) PARTITION BY RANGE (k)', 'CREATE TABLE parts1 PARTITION OF parts FOR VALUES FROM (0) TO (10)', "CREATE DOMAIN dom AS int CHECK (VALUE > 0)", '.tree'],
        ['^- .*Sales Dept/Table Order "x"', r'Column a \|.* PK NN', r'Column c \| character varying\(40\)\[\]', r'public/Table child \|.*\| a child', r'child/Foreign Key child_a_b_fkey \| FOREIGN KEY', r'Sequence child_id_seq', 'definition of child_id_seq: CREATE SEQUENCE'])
    r.case('postgres: goes to another database only anew', u(), ['.use shop'], ['^! not supported'])


def mysql(r, pw):
    u = lambda user='native', db='', options='', **k: r.url('mysql', user, db, options, **k)
    r.case('mysql: native password, plain', u(options='sslmode=disable'), ['SELECT 1 AS one', 'CREATE DATABASE shop'], [r'connected mysql version=.*11\.8.* encrypted=0', '^: one$', '^= 1$'])
    r.case('mysql: prefers TLS', u(), [], ['encrypted=1'])
    r.case('mysql: ed25519', u('ed'), ['SELECT current_user()'], ['^= ed@%$'])
    r.case('mysql: ed25519 without TLS', u('ed', options='sslmode=disable'), ['SELECT current_user()'], ['^= ed@%$'])
    r.case('mysql: no password', u('nopw', password=''), ['SELECT current_user()'], ['^= nopw@%$'])
    r.case('mysql: a user who must use TLS', u('tlsonly'), [], ['encrypted=1'])
    r.case('mysql: the same without TLS', u('tlsonly', options='sslmode=disable'), [], [r'^! connect authentication failed \[28000\]'])
    r.case('mysql: wrong password', u(password='wrong'), [], [r'^! connect authentication failed \[28000\]'])
    r.case('mysql: no such database', u(db='nope'), [], [r'^! connect .*\[42000\]'])
    tls_cases(r, 'mysql', 'native', 'shop')
    r.case('mysql: types', u(db='shop'), [
        "SELECT true, -9223372036854775808, 18446744073709551615, 1.5e0, 0.1e0, CAST('12345678901234567890.123456789' AS DECIMAL(40,9)), NULL, 'Grüße 你好 🙂'",
        "CREATE TABLE ty (d date, t time(3), dt datetime(6), y year, b bit(9), e enum('x','y'), s set('p','q'), j json, bl blob, u uuid, i6 inet6, f float, zd date)",
        "INSERT INTO ty VALUES ('2024-02-29','-123:45:06.789','2024-01-02 03:04:05.678901',2024,b'100000001','y','p,q','{\"a\":[1]}',x'00ff10','a1b2c3d4-0000-0000-0000-000000000000','::1',1.1,NULL)",
        'SELECT d,t,dt,y,e,s,j,u,i6,f,zd FROM ty', '.hex SELECT bl FROM ty', "SELECT repeat('x', 100000) AS big, 100000"],
        [r'^= 1\|-9223372036854775808\|18446744073709551615\|1\.5\|0\.1\|12345678901234567890\.123456789\|\\N\|Grüße 你好 🙂$', r'^= 2024-02-29\|-123:45:06\.789\|2024-01-02 03:04:05\.678901\|2024\|y\|p,q\|\{"a":\[1\]\}\|a1b2c3d4-.*\|::1\|1\.1\|\\N$', '^= 00ff10$', r'x{1000}\|100000$'])
    r.case('mysql: parameters', u(db='shop'), [".params i:42 r:2.5 t:it's n y ;; SELECT ?, ?, ?, ?, ?, '?' AS q", '.params b:00ff ;; SELECT hex(?)', '.params ;; SELECT d,t,dt,y,e,s,f,bl IS NULL FROM ty',
        '.params i:2024 ;; SELECT d,t,dt,y,e,s,j,u,f FROM ty WHERE y = ?', '.params i:1 ;; SELECT nope FROM ty WHERE y = ?'],
        [r"^= 42\|2\.5\|it's\|\\N\|1\|\?$", '^= 00FF$', r'^= 2024-02-29\|-123:45:06\.789', r'^= 2024-02-29\|-123:45:06\.789\|2024-01-02 03:04:05\.678901\|2024\|y\|p,q\|\{"a":\[1\]\}\|a1b2.*\|1\.1$', r'^! server error \[42S22\]'])
    r.case('mysql: transactions, errors, warnings', u(db='shop'), [
        'CREATE TABLE t (id int AUTO_INCREMENT PRIMARY KEY, name varchar(5) UNIQUE)', '.begin', "INSERT INTO t(name) VALUES ('a'),('b')", '.rollback', 'SELECT count(*) FROM t', '.begin', "INSERT INTO t(name) VALUES ('a')", '.scope', '.commit', 'SELECT count(*) FROM t',
        "INSERT INTO t(name) VALUES ('a')", 'SELECT 1; SELECT 2; SELECT nope', 'SELECT 3', 'DROP TABLE IF EXISTS never', 'SELEC', 'CREATE PROCEDURE two() BEGIN SELECT 10; SELECT 20; END', 'CALL two()', "SELECT CAST('12x' AS int)"],
        ['changed=2', '^= 0$', r'^= shop\|\|1$', '^= 1$', r'^! server error \[23000\]', '^= 1$', '^= 2$', r'^! server error \[42S22\]', '^= 3$', "^~ .*never", r'^! server error \[42000\]', '^= 10$', '^= 20$', '^= 12$', '^~ .*12x'])
    r.case('mysql: cancelling, then going on', u(db='shop'), ['.cancel 500 SELECT count(*) FROM information_schema.columns a, information_schema.columns b, information_schema.columns c', 'SELECT 5', '.ping'], ['^! cancelled', '^= 5$', '# ok'])
    r.case('mysql: an answer over the limit', u(db='shop', options='max_result_bytes=100000'), ['SELECT seq FROM seq_1_to_1000000', 'SELECT 6'], ['^! answer too large'], never=('AddressSanitizer', 'runtime error'))
    r.case('mysql: a hundred thousand rows, and packets over 16 MB', u(db='shop', options='max_result_bytes=100000000'), ["SELECT seq, concat('row ', seq) FROM seq_1_to_100000", "SET GLOBAL max_allowed_packet=67108864"], [r'^= 1\|row 1$', 'rows=100000'])
    r.case('mysql: one value of 17 MB', u(db='shop', options='max_result_bytes=100000000'), ["SELECT repeat('y', 17000000)", 'SELECT 8'], ['y{1000}', '^= 8$'])
    r.case('mysql: LOAD DATA LOCAL is refused', u(db='shop'), ["LOAD DATA LOCAL INFILE '/etc/hostname' INTO TABLE t", 'SELECT 9'], ['^!', '^= 9$'])
    r.case('mysql: objects', u(db='shop'), [
        'CREATE TABLE `Order ``x``` (a int NOT NULL, b decimal(10,2) DEFAULT 1.5, c varchar(40) COMMENT \'the c\', g int AS (a * 2) STORED, PRIMARY KEY (a, b), CHECK (a > 0)) COMMENT \'orders\'',
        'CREATE TABLE child (id int PRIMARY KEY, a int, b decimal(10,2), FULLTEXT KEY ft (txt), txt text, CONSTRAINT fk FOREIGN KEY (a, b) REFERENCES `Order ``x``` (a, b) ON DELETE CASCADE)', 'CREATE VIEW v AS SELECT a, count(*) AS n FROM child GROUP BY a',
        'CREATE FUNCTION addy(a int, b int) RETURNS int DETERMINISTIC RETURN a+b', 'CREATE TRIGGER trg BEFORE INSERT ON child FOR EACH ROW SET NEW.a = NEW.a', 'CREATE EVENT ev ON SCHEDULE EVERY 1 DAY DO SELECT 1', 'CREATE SEQUENCE sq', '.use shop', '.tree'],
        ['^- Database shop', 'shop/Table child', r'shop/child/Foreign Key fk', r'shop/Table Order `x` .*\| orders', r'Column a \| int.* PK NN', r'Column c \| varchar\(40\).*the c'])
    r.case('mysql: USE', u(), ['.use shop', '.scope', '.use nope'], [r'^= shop\|\|0', r'^! server error \[42000\]'])


def redis(r, pw):
    u = lambda user='', db='', options='', kind='redis', **k: r.url(kind, user, db, options, password=k.pop('password', pw), **k)
    r.case('redis: plain', u(), ['PING', '.ping', 'SET a 1', 'INCR a', 'GET a', 'GET none'], [r'connected redis version=8\.8\.6 encrypted=0', '^= PONG', '# ok', 'OK', '^= 2', '^= 2', r'\\N'])
    r.case('redis: a user with a name', u('reader'), ['GET a', 'SET a 5', 'GET a'], ['^= 2', '^! server error .*(NOPERM|permission)', '^= 2'])
    r.case('redis: wrong password', u(password='wrong'), [], ['^! connect authentication failed'])
    r.case('redis: no password', r.url('redis'), ['GET a'], ['^!'])
    r.case('redis: TLS', u(kind='rediss'), ['GET a'], ['encrypted=1', '^= 2'])
    r.case('redis: TLS refuses a certificate of somebody else', u(kind='rediss'), [], ['^! connect TLS failed'], ca='other.pem')
    r.case('redis: TLS wanted from a port without it', u(options='sslmode=require'), [], ['^! connect'])
    r.case('redis: no such database', u(db='99'), [], ['^! connect'])
    r.case('redis: kinds of values', u(), [
        'HSET h f1 v1 f2 "two words"', 'RPUSH l a b c', 'SADD s x', 'ZADD z 1.5 m 2 n', 'XADD st 1-1 k v', 'SET "odd key \\xff" "\\x00\\x01"', 'SET lone 1 EX 1000', 'HGETALL h', 'LRANGE l 0 -1', 'SMEMBERS s', 'ZRANGE z 0 -1 WITHSCORES', 'XRANGE st - +',
        'JSON.SET j $ \'{"a":[1,2]}\'', 'CONFIG GET maxmemory*', 'COMMAND COUNT', 'EVAL "return {1,{2,3},false,redis.status_reply(\'X\')}" 0', 'INCR l', 'NOSUCH', 'INFO server', 'CLIENT LIST', 'MEMORY STATS', 'COMMAND DOCS GET', 'SELECT 3', 'SET in3 yes', '.scope'],
        [r'^= f1\|v1$', r'^= f2\|two words$', '^= .*a$', '^= .*c$', r'^= m\|1\.5', '1-1', 'maxmemory', '^! server error .*WRONGTYPE', '^! server error .*unknown command', 'redis_version', r'^= 3\|'])
    r.case('redis: MULTI', u(), ['.begin', 'SET m 1', 'INCR m', '.commit', 'GET m', '.begin', 'SET m 9', '.rollback', 'GET m'], ['^= 2', '^= 2'])
    r.case('redis: keys', u(), ['.tree'], ['/Key a ', '/Key h ', '/Key l ', '/Key z '])
    r.case('redis: many keys', u(), ['EVAL "for i=1,30000 do redis.call(\'SET\',\'many:\'..i,i) end return 1" 0', 'KEYS many:*', 'FLUSHALL'], ['rows=30000'])
    r.case('redis: cancelling', u(), ['.cancel 400 BLPOP never 20', 'PING'], ['^! cancelled'], never=('AddressSanitizer', 'runtime error'))
    r.case('redis: subscribing does not hang', u(), ['SUBSCRIBE news', 'PING'], ['^>'], never=('AddressSanitizer', 'runtime error'))


def mongodb(r, pw):
    u = lambda user='root', db='', options='', **k: r.url('mongodb', user, db, options, **k)
    r.case('mongodb: the first user', r.url('mongodb', '', 'admin'), ['db.runCommand({createUser: "root", pwd: "%s", roles: ["root"]})' % pw], ['connected mongodb version=9'])
    r.case('mongodb: users', u(), ['db.adminCommand({createUser: "sha1", pwd: "%s", roles: ["root"], mechanisms: ["SCRAM-SHA-1"]})' % pw, 'db.getSiblingDB("shop").runCommand({createUser: "local", pwd: "%s", roles: ["readWrite"]})' % pw], ['connected'])
    r.case('mongodb: SCRAM-SHA-1', u('sha1'), ['.ping'], ['# ok'])
    r.case('mongodb: a user of the database', u('local', 'shop'), ['db.a.insertOne({x: 1})', 'db.a.find()', 'show dbs'], ['x'], never=('AddressSanitizer', 'runtime error'))
    r.case('mongodb: wrong password', u(password='wrong'), [], ['^! connect authentication failed'])
    r.case('mongodb: not signed in', r.url('mongodb', '', 'shop'), ['db.a.find()'], ['^! (server error|authentication failed)'])
    tls_cases(r, 'mongodb', 'root', '')
    r.case('mongodb: documents', u(db='shop'), [
        'db.o.insertMany([{_id: 1, name: "Grüße 你好", n: NumberLong("9223372036854775807"), d: ISODate("2024-02-29T01:02:03.004Z"), dec: NumberDecimal("12.50"), a: [1, {b: 2}], nil: null, re: /x/i}, {_id: 2, name: "b", f: 1.5, bin: BinData(0, "AP8Q"), t: true}])',
        'db.o.find().sort({_id: 1})', 'db.o.find({_id: {$gt: 1}}, {name: 1})', 'db.o.countDocuments({})', 'db.o.updateMany({}, {$set: {z: 1}})', 'db.o.distinct("name")', 'db.o.aggregate([{$group: {_id: null, s: {$sum: "$z"}}}])', 'db.o.findOneAndUpdate({_id: 2}, {$inc: {z: 5}})',
        'db.o.createIndex({name: 1}, {unique: true})', 'db.o.insertOne({_id: 1})', 'db.o.deleteOne({_id: 2})', 'db.o.estimatedDocumentCount()', 'db.o.find({$nope: 1})', 'db.version()', 'db.stats()', 'show collections', 'show dbs', 'db.o.drop()'],
        ['9223372036854775807', '2024-02-29', r'12\.50', '^= .*2.*b', '^= 2', 'changed=2', '^= .*2', r'^! server error \[?.*(11000|duplicate)', 'changed=1', '^! server error', r'^= .*9\.'])
    r.case('mongodb: more than one batch', u(db='shop', options='max_result_bytes=100000000'), ['db.adminCommand({ping: 1})', 'db.aggregate([{$documents: {$map: {input: {$range: [0, 20000]}, in: {i: "$$this"}}}}, {$out: "big"}])', 'db.big.countDocuments({})', 'db.big.find().batchSize(500)', 'db.big.find().limit(3)'], ['^= 20000', 'rows=20000', 'rows=3'])
    r.case('mongodb: cancelling, then going on', u(db='shop'), ['.cancel 500 db.big.find({$where: "sleep(50) || true"})', 'db.big.countDocuments({})'], ['^! cancelled .*closed'])   # (by the protocol, only the end of the connection stops it for sure)
    r.case('mongodb: objects', u(db='shop'), ['db.createView("bigview", "big", [{$match: {i: 5}}])', 'db.createCollection("ts", {timeseries: {timeField: "t"}})', 'db.getCollection("odd name").insertOne({a: 1})', 'db.big.createIndex({i: -1}, {name: "byi"})', '.tree'],
        ['^- Database shop', 'Collection big', 'Index byi', 'Collection odd name'], never=('AddressSanitizer', 'runtime error', '^! (?!.*not authorized on)'))   # (system.views is for nobody)
    r.case('mongodb: use', u(), ['use shop', '.scope', 'db.big.findOne()'], [r'^= shop\|', 'rows=1'])


def sqlserver(r, pw):
    u = lambda user='sa', db='', options='', **k: r.url('sqlserver', user, db, options, **k)
    r.case('sqlserver: prefers TLS', u(), ['SELECT 1 AS one', 'CREATE DATABASE shop', f"CREATE LOGIN app WITH PASSWORD = '{pw}'", '.ping'], [r'connected sqlserver version=16\..* encrypted=1', '^: one$', '^= 1$', '# ok'])
    r.case('sqlserver: plain', u(options='sslmode=disable'), ['SELECT 1'], ['encrypted=0', '^= 1$'])
    r.case('sqlserver: another user', u('app'), ['SELECT SUSER_SNAME()', 'USE shop'], ['^= app$', r'^! server error \[.*916|^! server error'])
    r.case('sqlserver: wrong password', u(password='wrong'), [], ['^! connect authentication failed .*Login failed'])
    r.case('sqlserver: no such database', u(db='nope'), [], ['^! connect .*nope'])
    tls_cases(r, 'sqlserver', 'sa', 'shop')
    # TDS 8: TLS before anything else, and always a certificate that is checked.
    which = "SELECT CASE WHEN protocol_version = 0x08000000 THEN 'tds 8' ELSE 'older' END, encrypt_option FROM sys.dm_exec_connections WHERE session_id = @@SPID"
    # SQL Server 2022 for Linux refuses every strict connection, whoever asks and whatever its certificate (its error 17821); 2025 takes them.
    found = re.search(r'version=(\d+)', r.case('sqlserver: its version', u(), [], ['connected']))
    if found and int(found.group(1)) >= 17:
        r.case('sqlserver: strict encryption', u(options='sslmode=strict'), [which, "SELECT REPLICATE(CAST(N'x' AS nvarchar(max)), 50000) AS big", ".cancel 500 WAITFOR DELAY '00:01:00'", 'SELECT 2'],
               ['encrypted=1', r'^= tds 8\|TRUE$', 'x{1000}', '^! cancelled', '^= 2$'], never=('AddressSanitizer', 'runtime error'))
        r.case('sqlserver: strict, wrong password', u(options='sslmode=strict', password='wrong'), [], ['^! connect authentication failed .*Login failed'])
    else:
        print('skip sqlserver: strict encryption (this server does not take it)')
        r.case('sqlserver: strict encryption refused', u(options='sslmode=strict'), [], ['^! connect TLS failed'])
    r.case('sqlserver: encrypted, not strict', u(options='sslmode=verify-full'), [which], ['encrypted=1', r'^= older\|TRUE$'])
    r.case('sqlserver: strict, certificate of somebody else', u(options='sslmode=strict'), [], ['^! connect TLS failed'], ca='other.pem')
    # A Windows login: this server is in no domain, and says so after it has read the token.
    r.case('sqlserver: Windows login without a domain', u('CORP%5Calice', options='sslmode=no-verify'), [], ['^! connect (authentication|connection) failed'])
    # Named instances: SQL Server for Linux has no Browser service, so a stand-in answers for it.
    port = int(u().rsplit(':', 1)[1].split('/')[0])
    browser = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    browser.bind(('127.0.0.1', 1434))
    asked = []

    def answer():
        while True:
            request, peer = browser.recvfrom(512)
            if request == b'stop': return
            asked.append(request)
            text = f'ServerName;HOST;InstanceName;MSSQLSERVER;IsClustered;No;Version;16.0.1000.6;tcp;{port};;'.encode() if request == b'\x04mssqlserver2\0' else b''
            text = text.replace(b'InstanceName;MSSQLSERVER;', b'InstanceName;MSSQLSERVER2;')
            if text: browser.sendto(b'\x05' + len(text).to_bytes(2, 'little') + text, peer)

    thread = threading.Thread(target=answer)
    thread.start()
    try:
        # The real server knows itself by another name: the port is found and the server reached, and its own word about the instance is heeded.
        r.case('sqlserver: an instance that moved', f'sqlserver://sa:{pw}@localhost%5Cmssqlserver2/?sslmode=no-verify', [], ['^! connect connection failed .*another instance'])
        r.case('sqlserver: an instance that nobody knows', f'sqlserver://sa:{pw}@localhost%5Cnobody/?sslmode=no-verify', [], ['^! connect connection failed .*SQL Server Browser'])
    finally:
        browser.sendto(b'stop', ('127.0.0.1', 1434))
        thread.join()
        browser.close()
    if len(asked) < 2: raise SystemExit('the stand-in for SQL Server Browser was not asked')
    r.case('sqlserver: numbers and text', u(db='shop'), [
        "SELECT CAST(1 AS bit), CAST(255 AS tinyint), CAST(-32768 AS smallint), -2147483648, CAST(-9223372036854775808 AS bigint), CAST(1.5 AS real), CAST(0.1 AS float), CAST('12345678901234567890.123456789' AS decimal(38,9)), CAST(-1.5 AS numeric(5,2)), CAST(-922337203685477.5808 AS money), CAST(1.23 AS smallmoney)",
        "SELECT N'Grüße 你好 🙂', CAST('abc' AS char(5)), CAST(N'é' COLLATE Latin1_General_CI_AS AS varchar(5)), N'', NULL, CAST(N'x' AS ntext), CAST('y' AS text), CAST('<a b=\"1\"/>' AS xml), CAST(N'ü' COLLATE Latin1_General_100_CI_AS_SC_UTF8 AS varchar(9))",
        "SELECT REPLICATE(CAST(N'x' AS nvarchar(max)), 100000) AS big, LEN(REPLICATE(CAST(N'x' AS nvarchar(max)), 100000))", ".hex SELECT CAST(0x00ff10 AS varbinary(max))", '.hex SELECT CAST(0x01 AS binary(3))'],
        [r'^= (1|true)\|255\|-32768\|-2147483648\|-9223372036854775808\|1\.5\|0\.1\|12345678901234567890\.123456789\|-1\.50\|-922337203685477\.5808\|1\.2300$', r'^= Grüße 你好 🙂\|abc  \|é\|\|\\N\|x\|y\|<a b="1"/>\|ü$', r'x{1000}\|100000$', '^= 00ff10$', '^= 010000$'])
    r.case('sqlserver: dates and the odd types', u(db='shop'), [
        "SELECT CAST('2024-02-29' AS date), CAST('0001-01-01' AS date), CAST('23:59:59.1234567' AS time), CAST('01:02:03' AS time(0)), CAST('2024-01-02T03:04:05.997' AS datetime), CAST('1753-01-01' AS datetime), CAST('2024-01-02T03:04:00' AS smalldatetime), CAST('9999-12-31T23:59:59.9999999' AS datetime2), CAST('2024-01-02T03:04:05.678+02:00' AS datetimeoffset(3))",
        "SELECT CAST('A1B2C3D4-0000-1111-2222-333344445555' AS uniqueidentifier), CAST(5 AS sql_variant), CAST(N'v' AS sql_variant), CAST(CAST('2024-02-29' AS date) AS sql_variant), CAST('/1/2/' AS hierarchyid).ToString(), geography::Point(47.6, -122.3, 4326).ToString()", 'SELECT geometry::Point(1, 2, 0), hierarchyid::GetRoot()', 'SELECT @@VERSION'],
        [r'^= 2024-02-29\|0001-01-01\|23:59:59\.1234567\|01:02:03\|2024-01-02 03:04:05\.997\|1753-01-01 00:00:00(\.000)?\|2024-01-02 03:04:00\|9999-12-31 23:59:59\.9999999\|2024-01-02 03:04:05\.678 ?\+02:00$', r'^= A1B2C3D4-0000-1111-2222-333344445555\|5\|v\|2024-02-29\|/1/2/\|POINT', '^= ', '^= Microsoft SQL Server 2022'])
    r.case('sqlserver: parameters', u(db='shop'), [".params i:42 r:2.5 t:it's b:00ff n y ;; SELECT ?, ?, ?, ?, ?, ?, '?' AS q", '.params i:7 ;; SELECT ? + 1', '.params t:abc ;; SELECT CAST(? AS int)', '.params t:Grüße ;; SELECT LEN(?)'],
        [r"^= 42\|2\.5\|it's\|.*00ff\|\\N\|(1|true)\|\?$", '^= 8$', '^! server error', '^= 5$'])
    r.case('sqlserver: transactions, errors, messages', u(db='shop'), [
        'CREATE TABLE t (id int IDENTITY PRIMARY KEY, name varchar(5) UNIQUE)', '.begin', "INSERT INTO t(name) VALUES ('a'),('b')", '.rollback', 'SELECT COUNT(*) FROM t', '.begin', "INSERT INTO t(name) VALUES ('a')", '.scope', '.commit', 'SELECT COUNT(*) FROM t',
        "INSERT INTO t(name) VALUES ('a')", 'SELECT 1; SELECT 2; SELECT nope FROM t', 'SELECT 3', "PRINT 'hello; there'", "RAISERROR('careful', 10, 1) WITH NOWAIT", "RAISERROR('stop', 16, 1); SELECT 4", 'SELEC 1 FROM', "SELECT 1/0", "THROW 50001, 'mine', 1",
        'CREATE PROCEDURE two @n int OUTPUT AS BEGIN SELECT 10; UPDATE t SET name = name; SELECT 20; SET @n = 5; RETURN 3 END', 'DECLARE @x int; EXEC two @x OUTPUT; SELECT @x', 'EXEC two 1', 'SET NOCOUNT ON; SELECT 6', "SELECT name FROM t FOR XML PATH('')", 'SELECT name FROM t FOR JSON PATH', 'SELECT id, name FROM t COMPUTE SUM(id)'],
        ['changed=2', '^= 0$', r'^= shop\|dbo\|1$', '^= 1$', r'^! server error .*UNIQUE', r'^! server error .*nope', '^= 3$', '^~ .*hello; there', '^~ .*careful', '^! server error .*stop', '^! server error', '^! server error .*[Dd]ivide', '^! server error .*mine', '^= 10$', '^= 20$', '^= 5$', '^= 10$', '^= 6$', '^= <name>a</name>', r'^= \[\{"name":"a"\}\]', '^! server error'])
    r.case('sqlserver: cancelling, then going on', u(db='shop'), [".cancel 500 WAITFOR DELAY '00:00:20'", 'SELECT 5', '.cancel 400 SELECT COUNT_BIG(*) FROM sys.all_columns a, sys.all_columns b, sys.all_columns c', '.ping', '.cancel 300 SELECT a.* FROM sys.all_columns a, sys.all_columns b', 'SELECT 6'], ['^! cancelled', '^= 5$', '^! cancelled', '# ok', '^= 6$'])
    r.case('sqlserver: an answer over the limit', u(db='shop', options='max_result_bytes=100000'), ['SELECT a.name FROM sys.all_columns a', 'SELECT 7'], ['^! answer too large', '^= 7$'])
    r.case('sqlserver: a hundred thousand rows', u(db='shop'), ["SELECT TOP 100000 ROW_NUMBER() OVER (ORDER BY (SELECT 1)), CONCAT('row ', ROW_NUMBER() OVER (ORDER BY (SELECT 1))) FROM sys.all_columns a, sys.all_columns b"], [r'^= 1\|row 1$', 'rows=100000'])
    r.case('sqlserver: a script longer than a packet', u(db='shop'), ['SELECT ' + "N'%s' AS long, 8" % ('z' * 30000)], [r'z{1000}\|8$'])
    r.case('sqlserver: USE', u(), ['USE shop', '.scope', '.use master', '.scope', '.use nope', '.use shop', 'SELECT COUNT(*) FROM t'], [r'^= shop\|', r'^= master\|', '^! server error', '^= 1$'])
    r.case('sqlserver: objects', u(db='shop'), [
        'CREATE SCHEMA [Sales Dept]', 'CREATE TABLE [Sales Dept].[Order ]]x]]] (a int NOT NULL, b decimal(10,2) NOT NULL DEFAULT 1.5, c nvarchar(40), g AS (a * 2) PERSISTED, v varbinary(max), CONSTRAINT pk PRIMARY KEY NONCLUSTERED (a, b DESC), CHECK (a > 0))',
        'CREATE TABLE child (id int IDENTITY(5,2), a int, b decimal(10,2), m datetime2(3) SPARSE, CONSTRAINT fk FOREIGN KEY (a, b) REFERENCES [Sales Dept].[Order ]]x]]] ON DELETE CASCADE)', 'CREATE INDEX part ON child (a DESC) INCLUDE (b) WHERE a > 5',
        'CREATE VIEW v AS SELECT a, COUNT(*) AS n FROM child GROUP BY a', 'CREATE SEQUENCE sq AS int START WITH 5', 'CREATE FUNCTION addy(@a int, @b int) RETURNS int AS BEGIN RETURN @a + @b END', 'CREATE TRIGGER trg ON child AFTER INSERT AS BEGIN SET NOCOUNT ON END',
        'CREATE TYPE phone FROM varchar(20) NOT NULL', 'CREATE TYPE tt AS TABLE (x int PRIMARY KEY)', "EXEC sp_addextendedproperty 'MS_Description', 'a child', 'SCHEMA', 'dbo', 'TABLE', 'child'", 'CREATE TABLE temporal (id int PRIMARY KEY, f datetime2 GENERATED ALWAYS AS ROW START, u datetime2 GENERATED ALWAYS AS ROW END, PERIOD FOR SYSTEM_TIME (f, u)) WITH (SYSTEM_VERSIONING = ON)', '.tree shop'],
        ['Table child', 'Foreign Key fk', 'Sales Dept/Table Order \\]x\\]'], never=('AddressSanitizer', 'runtime error', r'^! (?!.*([Ff]ull-text|dm_pal_|does not show the text))'))


def oracle(r, pw):
    u = lambda user='shop', db='FREEPDB1', options='', **k: r.url('oracle', user, db, options, **k)
    r.case('oracle: users and a place for tables', u('system'), [
        "CREATE TABLESPACE users DATAFILE '/opt/oracle/oradata/FREE/FREEPDB1/users01.dbf' SIZE 50M AUTOEXTEND ON", f'CREATE USER shop IDENTIFIED BY "{pw}" DEFAULT TABLESPACE users QUOTA UNLIMITED ON users',
        'GRANT CONNECT, RESOURCE, CREATE VIEW, CREATE MATERIALIZED VIEW TO shop'], [r'connected oracle version=2[36]\..* encrypted=0', '# CREATE TABLESPACE', '# CREATE USER', '# GRANT'])
    r.case('oracle: only the older check of a password', u('older'), ['SELECT USER FROM dual'], ['^= OLDER$'])
    r.case('oracle: only the newer check of a password', u('newer'), ['SELECT USER FROM dual'], ['^= NEWER$'])
    r.case('oracle: wrong password', u(password='wrong'), [], [r'^! connect authentication failed \[28000\] ORA-01017'])
    r.case('oracle: no such service', u(db='nope'), [], ['^! connect connection failed .*ORA-12514'])
    r.case('oracle: an administrator', u('sys%20as%20sysdba', 'FREE'), ["SELECT USER, SYS_CONTEXT('USERENV','CON_NAME') FROM dual"], [r'^= SYS\|CDB\$ROOT$'])
    tls = lambda mode, host='localhost': r.url('oracle', 'shop', 'FREEPDB1', 'sslmode=' + mode, host=host, port='oracle-tls')
    r.case('oracle: TLS with any certificate', tls('no-verify'), ["SELECT SYS_CONTEXT('USERENV','NETWORK_PROTOCOL'), RPAD(TO_CLOB('x'), 200000, 'y') FROM dual", '.cancel 400 SELECT COUNT(*) FROM all_objects a, all_objects b, all_objects c', 'SELECT 2 FROM dual'],
           ['encrypted=1', r'^= tcps\|xy{1000}', '^! cancelled', '^= 2$'])
    r.case('oracle: TLS refuses a certificate for another host', tls('require'), [], ['^! connect TLS failed .*for another host'], ca='oracle.pem')
    r.case('oracle: no TLS where only TLS is', tls('disable'), [], ['^! connect connection lost'])
    r.case('oracle: numbers, text, dates', u(), [
        'SELECT 1, -1, 0, 1.5, 0.000001, 1e125, -1e-130, 12345678901234567890123456789012345678, CAST(1.5 AS NUMBER(5,2)), 1/3 FROM dual',
        'SELECT CAST(1.5 AS BINARY_FLOAT), CAST(0.1 AS BINARY_DOUBLE), BINARY_DOUBLE_INFINITY, BINARY_FLOAT_NAN, CAST(3.25 AS FLOAT), TRUE, CAST(NULL AS BOOLEAN) FROM dual',
        "SELECT 'Grüße 你好 🙂', CAST('abc' AS CHAR(5)), N'né你', '', CAST('x' AS NCHAR(3)) FROM dual", ".hex SELECT HEXTORAW('00ff10') FROM dual",
        "SELECT DATE '2024-02-29', DATE '-0044-03-15', TIMESTAMP '2024-01-02 03:04:05.123456789', TIMESTAMP '2024-01-02 03:04:05.5 +02:00', INTERVAL '1-2' YEAR TO MONTH, INTERVAL '-3 04:05:06.789' DAY TO SECOND FROM dual"],
        [r'^= 1\|-1\|0\|1\.5\|0\.000001\|1E\+125\|-1E-130\|12345678901234567890123456789012345678\|1\.5\|0\.3{40}$', r'^= 1\.5\|0\.1\|Infinity\|NaN\|3\.25\|true\|\\N$', r'^= Grüße 你好 🙂\|abc  \|né你\|\\N\|x  $', '^= 00ff10$',
         r'^= 2024-02-29 00:00:00\|-0044-03-15 00:00:00\|2024-01-02 03:04:05\.123456789\|2024-01-02 03:04:05\.500000000 \+02:00\|1-02\|-3 04:05:06\.789$'])
    r.case('oracle: large and odd types', u(), [
        "SELECT TO_CLOB('short'), RPAD(TO_CLOB('x'), 100000, 'y'), TO_NCLOB(N'né') FROM dual", """SELECT JSON('{"a":[1,2.5,"x",null,true],"b":{"c":"é"}}'), TO_VECTOR('[1.5, 2, -3]'), XMLTYPE('<a b="1">x</a>') FROM dual""",
        'SELECT CURSOR(SELECT 17 FROM dual) FROM dual', "SELECT level AS n, RPAD('r', 500, 'z') AS pad FROM dual CONNECT BY level <= 1234"],
        [r'^= short\|xy{1000,}\|né$', r'^= \{"a":\[1,2\.5,"x",null,true\],"b":\{"c":"é"\}\}\|\[1\.5,2,-3\]\|<a b="1">x</a>$', '^= 17$', 'rows=1234'])
    r.case('oracle: parameters', u(), [".params i:42 r:2.5 t:it's b:00ff n ;; SELECT ?, ?, ?, ?, ?, '?' FROM dual", '.params i:7 ;; SELECT ? + 1 FROM dual', '.params t:abc ;; SELECT TO_NUMBER(?) FROM dual', '.params t:Grüße ;; SELECT LENGTH(?) FROM dual'],
        [r"^= 42\|2\.5\|it's\|.*00ff\|\\N\|\?$", '^= 8$', r'^! server error \[22018\]', '^= 5$'])
    r.case('oracle: transactions, errors, messages', u(), [
        'CREATE TABLE t (id NUMBER GENERATED ALWAYS AS IDENTITY, name VARCHAR2(5) UNIQUE)', '.begin', "INSERT INTO t(name) VALUES ('a'), ('b')", '.rollback', 'SELECT COUNT(*) FROM t', '.begin', "INSERT INTO t(name) VALUES ('a')", '.commit', 'SELECT COUNT(*) FROM t',
        "INSERT INTO t(name) VALUES ('a')", 'SELECT nope FROM dual', 'SELECT 1/0 FROM dual', 'SELEC 1', "BEGIN DBMS_OUTPUT.PUT_LINE('hello; there'); END;", 'CREATE PROCEDURE bad AS BEGIN nope; END;', 'SELECT 3 FROM dual',
        "CREATE PROCEDURE res AS c SYS_REFCURSOR; BEGIN OPEN c FOR SELECT 10 AS x FROM dual; DBMS_SQL.RETURN_RESULT(c); OPEN c FOR SELECT 'b' AS y FROM dual; DBMS_SQL.RETURN_RESULT(c); END;", 'BEGIN res; END;'],
        ['changed=2', '^= 0$', '^= 1$', r'^! server error \[23000\] ORA-00001', r'^! server error \[42S22\]', r'^! server error \[22012\]', '^! server error', '^~ .*hello; there', 'PLS-00201', '^= 3$', '^= 10$', '^= b$'])
    r.case('oracle: cancelling, then going on', u('system'), ['.cancel 500 SELECT COUNT(*) FROM all_objects a, all_objects b, all_objects c', 'SELECT 5 FROM dual', '.cancel 500 DECLARE n NUMBER := 0; BEGIN LOOP n := n + 1; END LOOP; END;', 'SELECT 6 FROM dual'],
           ['^! cancelled', '^= 5$', '^! cancelled', '^= 6$'])
    r.case('oracle: an answer over the limit', u(options='max_result_bytes=100000'), ["SELECT RPAD('r', 500, 'z') FROM dual CONNECT BY level <= 5000", 'SELECT 7 FROM dual'], ['^! answer too large', '^= 7$'])
    r.case('oracle: objects', u(), [
        'CREATE TABLE "Order x]" (a NUMBER(10) NOT NULL, b NUMBER(10,2) DEFAULT 1.5 NOT NULL, c VARCHAR2(40 CHAR), d NUMBER DEFAULT ON NULL 3, g NUMBER GENERATED ALWAYS AS (a * 2) VIRTUAL, CONSTRAINT pk PRIMARY KEY (a, b), CONSTRAINT ck CHECK (a > 0))',
        'CREATE TABLE child (id NUMBER GENERATED BY DEFAULT ON NULL AS IDENTITY, a NUMBER(10), b NUMBER(10,2), CONSTRAINT fk FOREIGN KEY (a, b) REFERENCES "Order x]" ON DELETE CASCADE)', "COMMENT ON TABLE child IS 'a child''s table'",
        'CREATE INDEX part ON child (a DESC, UPPER(TO_CHAR(b)))', 'CREATE VIEW v AS SELECT a, COUNT(*) AS n FROM child GROUP BY a', 'CREATE MATERIALIZED VIEW mv AS SELECT a, b FROM child', 'CREATE SEQUENCE sq START WITH 5',
        'CREATE FUNCTION addy(a NUMBER, b NUMBER) RETURN NUMBER AS BEGIN RETURN a + b; END;', 'CREATE TRIGGER trg BEFORE INSERT ON child FOR EACH ROW BEGIN NULL; END;', 'CREATE TYPE pt AS OBJECT (x NUMBER, y NUMBER)', 'SELECT addy(2, 3) FROM dual', '.schema SHOP'],
        ['^= 5$', "Table CHILD .*a child's table", r'Foreign Key FK \| \(A, B\) -> .*ON DELETE CASCADE|Foreign Key FK \| ', 'definition of CHILD: CREATE TABLE', 'GENERATED BY DEFAULT ON NULL AS IDENTITY', 'Table Order x\\]', 'DEFAULT ON NULL 3'], never=('AddressSanitizer', 'runtime error', r'^! '))
    # Another user's: put together by the driver, since the server's own way needs a right that this one does not have.
    r.case('oracle: the tables of somebody else', u('system'), ['GRANT SELECT ON shop.child TO newer', 'GRANT SELECT ON shop.t TO newer', 'GRANT SELECT ON shop."Order x]" TO newer'], ['# GRANT', '# GRANT', '# GRANT'])
    r.case('oracle: their definitions', u('newer'), ['.schema SHOP'], ['definition of CHILD: CREATE TABLE "SHOP"."CHILD"', '"ID" NUMBER GENERATED BY DEFAULT ON NULL AS IDENTITY', '"D" NUMBER DEFAULT ON NULL 3', '"ID" NUMBER GENERATED ALWAYS AS IDENTITY'],
           never=('AddressSanitizer', 'runtime error', r'^! (?!.*TRG: .*you may not see it)'))   # (the trigger's text is not for them)


def db2(r, pw):
    u = lambda user='db2inst1', db='testdb', options='', **k: r.url('db2', user, db, options, **k)
    tls = lambda mode, **k: u(options='sslmode=' + mode, port='db2-tls', **k)
    r.case('db2: plain', u(), ['VALUES 1'], [r'connected db2 version=12\..* encrypted=0', '^= 1$'])
    r.case('db2: wrong password', u(password='wrong'), [], ['^! connect authentication failed'])
    r.case('db2: no such database', u(db='nope'), [], ['^! connect .*has no database "NOPE"'])
    r.case('db2: TLS with a certificate that is checked', tls('require'), ["VALUES CLOB(REPEAT('x', 30000))", '.cancel 700 SELECT COUNT(*) FROM syscat.columns a, syscat.columns b, syscat.columns c WHERE a.colname || b.colname < c.colname', 'VALUES 2'], ['encrypted=1', 'x{1000}', '^! cancelled', '^= 2$'])
    r.case('db2: TLS for an address', tls('require', host='127.0.0.1'), [], ['encrypted=1'])
    r.case('db2: TLS refuses a certificate of somebody else', tls('require'), [], ['^! connect TLS failed .*not signed by anyone'], ca='other.pem')
    r.case('db2: TLS with any certificate', tls('no-verify'), [], ['encrypted=1'], ca='other.pem')
    r.case('db2: TLS where there is none', u(options='sslmode=require'), [], ['^! connect '])
    r.case('db2: numbers, text, dates', u(), [
        'VALUES (CAST(1 AS SMALLINT), -2147483648, CAST(-9223372036854775808 AS BIGINT), CAST(1.5 AS REAL), CAST(0.1 AS DOUBLE), CAST(12345678901234567890.123456789 AS DECIMAL(31,9)), CAST(-1.5 AS DECIMAL(5,2)), TRUE, CAST(NULL AS BOOLEAN))',
        "VALUES (CAST('1.5' AS DECFLOAT(16)), CAST('-12345678901234567890123456789012.34' AS DECFLOAT(34)), CAST('NaN' AS DECFLOAT), CAST('-Infinity' AS DECFLOAT), CAST('1E+6000' AS DECFLOAT(34)), CAST('0.10' AS DECFLOAT(16)))",
        "VALUES ('Grüße 你好 🙂', CAST('abc' AS CHAR(5)), CAST('né你' AS VARGRAPHIC(10)), CAST('x' AS GRAPHIC(3)), '')", ".hex VALUES CAST(X'00ff10' AS VARCHAR(3) FOR BIT DATA)", ".hex VALUES CAST(BX'01' AS BINARY(3))",
        "VALUES (DATE '2024-02-29', TIME '23:59:59', TIMESTAMP '2024-01-02 03:04:05.123456', CAST('2024-01-02-03.04.05.123456789012' AS TIMESTAMP(12)), DATE '0001-01-01')"],
        [r'^= 1\|-2147483648\|-9223372036854775808\|1\.5\|0\.1\|12345678901234567890\.123456789\|-1\.50\|true\|\\N$', r'^= 1\.5\|-12345678901234567890123456789012\.34\|NaN\|-Infinity\|1E\+6000\|0\.10$', r'^= Grüße 你好 🙂\|abc  \|né你\|x  \|$', '^= 00ff10$', '^= 010000$',
         r'^= 2024-02-29\|23:59:59\|2024-01-02 03:04:05\.123456\|2024-01-02 03:04:05\.123456789012\|0001-01-01$'])
    r.case('db2: large types and many rows', u(), [
        "SELECT LENGTH(c), c FROM (SELECT CLOB(REPEAT('x', 30000)) || CLOB(REPEAT('y', 30000)) || CLOB(REPEAT('z', 30000)) AS c FROM sysibm.sysdummy1)", "VALUES XMLPARSE(DOCUMENT '<a b=\"1\">xé</a>')",
        "WITH n(i) AS (VALUES 1 UNION ALL SELECT i + 1 FROM n WHERE i < 3456) SELECT i, REPEAT('r', 300) AS pad FROM n"], [r'^= 90000\|x{30000}y{30000}z{30000}$', '^= <a b="1">xé</a>$', 'rows=3456'])
    r.case('db2: parameters', u(), [".params i:42 r:2.5 t:it's b:00ff n y ;; VALUES (CAST(? AS INT), CAST(? AS DOUBLE), CAST(? AS VARCHAR(10)), CAST(? AS VARBINARY(10)), CAST(? AS INT), CAST(? AS BOOLEAN), '?')", '.params i:7 ;; VALUES ? + 1',
        '.params t:abc ;; VALUES CAST(? AS INT)', '.params t:SYSDUMMY1 ;; SELECT name FROM sysibm.systables WHERE name = ?'], [r"^= 42\|2\.5\|it's\|.*00ff\|\\N\|true\|\?$", '^= 8$', r'^! server error \[22018\]', '^= SYSDUMMY1$'])
    r.case('db2: transactions, errors, procedures', u(), [
        'CREATE SCHEMA shop', 'CREATE TABLE shop.t (id INT NOT NULL GENERATED ALWAYS AS IDENTITY, name VARCHAR(5) NOT NULL UNIQUE)', '.begin', "INSERT INTO shop.t(name) VALUES ('a'), ('b')", '.rollback', 'SELECT COUNT(*) FROM shop.t', '.begin', "INSERT INTO shop.t(name) VALUES ('a')", '.commit',
        'SELECT COUNT(*) FROM shop.t', "INSERT INTO shop.t(name) VALUES ('a')", 'SELECT nope FROM sysibm.sysdummy1', 'VALUES 1/0', 'SELEC 1', 'SELECT * FROM nowhere', 'VALUES 3',
        "CREATE PROCEDURE shop.res() DYNAMIC RESULT SETS 2 LANGUAGE SQL BEGIN DECLARE c1 CURSOR WITH RETURN FOR SELECT colname FROM syscat.columns; DECLARE c2 CURSOR WITH RETURN FOR VALUES 'second'; OPEN c1; OPEN c2; END", 'CALL shop.res()',
        "CREATE PROCEDURE shop.two(IN p INT, OUT q INT, INOUT r VARCHAR(10)) LANGUAGE SQL BEGIN SET q = p + 1; SET r = r || '!'; END", '.params i:4 n t:hey ;; CALL shop.two(?, ?, ?)'],
        ['changed=2', '^= 0$', '^= 1$', r'^! server error \[23505\] SQL0803N', r'^! server error \[42703\] SQL0206N', r'^! server error \[22012\]', r'^! server error \[42601\]', r'^! server error \[42704\]', '^= 3$', r'rows=[0-9]{4,}', '^= second$', r'\|5\|hey!$'])
    r.case('db2: cancelling, then going on', u(), ['.cancel 700 SELECT COUNT(*) FROM syscat.columns a, syscat.columns b, syscat.columns c WHERE a.colname || b.colname < c.colname', 'VALUES 5'], ['^! cancelled', '^= 5$'])
    r.case('db2: an answer over the limit', u(options='max_result_bytes=100000'), ['SELECT colname, tabname FROM syscat.columns', 'VALUES 7'], ['^! answer too large', '^= 7$'])
    r.case('db2: objects', u(), [
        'CREATE TABLE shop."Order ""x""" (a INT NOT NULL, b DECIMAL(10,2) NOT NULL DEFAULT 1.5, c VARCHAR(40), g INT GENERATED ALWAYS AS (a * 2), x XML, CONSTRAINT pk PRIMARY KEY (a, b), CONSTRAINT ck CHECK (a > 0))',
        'CREATE TABLE shop.child (id INT NOT NULL GENERATED ALWAYS AS IDENTITY (START WITH 5 INCREMENT BY 2), a INT, b DECIMAL(10,2), big BIGINT, CONSTRAINT fk FOREIGN KEY (a, b) REFERENCES shop."Order ""x""" ON DELETE CASCADE)', "COMMENT ON TABLE shop.child IS 'a child''s table'",
        'CREATE INDEX shop.part ON shop.child (a DESC)', 'CREATE VIEW shop.v AS SELECT a, COUNT(*) AS n FROM shop.child GROUP BY a', 'CREATE SEQUENCE shop.sq AS INT START WITH 5', 'CREATE FUNCTION shop.addy(a INT, b INT) RETURNS INT RETURN a + b',
        'CREATE TRIGGER shop.trg BEFORE INSERT ON shop.child REFERENCING NEW AS n FOR EACH ROW SET n.big = 7', 'VALUES shop.addy(2, 3)', '.schema SHOP'],
        ['^= 5$', "Table CHILD .*a child's table", 'Trigger TRG .*BEFORE INSERT FOR EACH ROW', 'definition of CHILD: CREATE TABLE', 'Table Order "x"'], never=('AddressSanitizer', 'runtime error', r'^! '))
    # The ways to sign in that a server can ask for. (Over TLS as well: it does not care.)
    for way in ('SERVER_ENCRYPT', 'DATA_ENCRYPT'):
        r.server.run(f'su - db2inst1 -c "db2 update dbm cfg using AUTHENTICATION {way}; db2 force applications all; db2stop force; db2start; db2 activate db testdb"')
        if way == 'SERVER_ENCRYPT':
            r.server.run('su - db2inst1 -c "db2 update dbm cfg using ALTERNATE_AUTH_ENC AES_ONLY; db2stop force; db2start; db2 activate db testdb"')
            r.case('db2: only AES for the password', u(), ['VALUES 8'], ['^= 8$'])
            r.case('db2: only AES, wrong password', u(password='wrong'), [], ['^! connect authentication failed'])
            r.server.run('su - db2inst1 -c "db2 update dbm cfg using ALTERNATE_AUTH_ENC NOT_SPECIFIED; db2stop force; db2start; db2 activate db testdb"')
        r.case(f'db2: {way}', u(), ['VALUES 9'], ['^= 9$'])
        r.case(f'db2: {way} with TLS', tls('require'), ['VALUES 9'], ['encrypted=1', '^= 9$'])
