#!/usr/bin/env python3
"""Runs the database drivers (tests/DatabaseLive.cpp) against real servers on this machine, loopback only.

  tests/database_live.py --servers DIR [--only NAME,...] [--keep] [--verbose]

DIR has the servers, unpacked from what their makers publish (nothing is installed): pg/ (the PostgreSQL project's Debian packages), maria/ (MariaDB's
linux-systemd tarball), redis/ (built in its source folder with `make BUILD_TLS=yes`), mongo/ (MongoDB's tarball), mssql/ (Microsoft's Ubuntu 22.04 package,
with Ubuntu's libldap-2.5-0 and libsss-nss-idmap0 unpacked into the same folder; needs bwrap). SQL Server is started only with --accept-sql-server-licence, which says
that you accept its licence terms: they are Microsoft's, for the Developer edition. oracle/ and db2/ have the makers' container images, fetched with
database_vm.py: container-registry.oracle.com database/free latest-lite, and icr.io db2_community/db2 12.1.6.0; they run in a small virtual machine, and only with
--accept-oracle-licence (Oracle Free Use Terms) and --accept-db2-licence (IBM's, for the Community Edition). One that is missing is skipped. Data,
certificates and logs go to DIR/run, new each time. --keep leaves the servers running until Enter is pressed.
Not part of run_host_tests.sh, since it needs those servers."""
import argparse, base64, glob, os, re, secrets, shutil, signal, socket, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PORTS = {'postgres': 15432, 'mysql': 13306, 'redis': 16379, 'rediss': 16380, 'mongodb': 17017, 'sqlserver': 11433, 'oracle': 11521, 'oracle-tls': 12484, 'db2': 15000, 'db2-tls': 15001}
PW = 'p-' + secrets.token_hex(8)   # for this run's servers only
passed = failed = 0


def build(work):
    tool = os.path.join(work, 'DatabaseLive')
    g = lambda p: sorted(glob.glob(os.path.join(ROOT, 'src', p)))
    sources = [os.path.join(ROOT, 'tests', f) for f in ('DatabaseLive.cpp', 'KernelStubs.cpp')]
    for p in ('Kernel/Sync.cpp', 'Math/FloatMath.cpp', 'Database/*.cpp', 'Database/Postgres/*.cpp', 'Database/MySql/*.cpp', 'Database/SqlServer/*.cpp', 'Database/Oracle/*.cpp', 'Database/Db2/*.cpp', 'Network/Kerberos/*.cpp', 'Network/Smb/Ntlm.cpp', 'Database/Redis/*.cpp',
              'Database/Mongo/*.cpp', 'Database/Sqlite/*.cpp', 'Database/Net/*.cpp', 'Dom/LegacyEncodings.cpp', 'Dom/Entities.cpp', 'Script/Number.cpp', 'Stream/StreamStatus.cpp',
              'Stream/Tcp/TcpStream.cpp', 'Async/Executor.cpp', 'FileSystem/FileSystemTypes.cpp', 'Network/ServerNetwork.cpp', 'Network/Checksum.cpp', 'Network/NetworkStack.cpp', 'Network/NetworkStackIpv6.cpp', 'Network/EgressQueue.cpp',
              'Network/NetworkStackSet.cpp', 'Network/PhysicalRoute.cpp', 'Network/Ip/*.cpp', 'Network/Link/*.cpp', 'Network/Udp/*.cpp', 'Network/Tcp/*.cpp', 'Network/Dhcp/*.cpp', 'Network/Dns/*.cpp', 'Network/Tls/TlsSocket.cpp', 'Network/Tls/TlsKeys.cpp',
              'Network/Tls/TlsCertificate.cpp', 'Network/Tls/TlsClientKey.cpp', 'Network/Tls/TlsSession.cpp', 'Crypto/*.cpp'):
        sources += g(p)
    subprocess.run([os.environ.get('CXX', 'g++'), '-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-I', ROOT + '/src', '-I', ROOT + '/tests', '-Wall', '-Wextra',
                    '-Wno-unused-parameter', *sources, '-o', tool], check=True)
    return tool


def certificates(run):
    q = dict(check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, cwd=run)
    for name in ('ca', 'other'):
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', name + '.key', '-out', name + '.pem', '-days', '30', '-subj', '/CN=Test ' + name,
                        '-addext', 'basicConstraints=critical,CA:TRUE', '-addext', 'keyUsage=critical,keyCertSign,cRLSign'], **q)
    subprocess.run(['openssl', 'req', '-newkey', 'rsa:2048', '-nodes', '-keyout', 'srv.key', '-out', 'srv.csr', '-subj', '/CN=localhost'], **q)
    open(run + '/srv.ext', 'w').write('subjectAltName=DNS:localhost,IP:127.0.0.1\nbasicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n')
    subprocess.run(['openssl', 'x509', '-req', '-in', 'srv.csr', '-CA', 'ca.pem', '-CAkey', 'ca.key', '-CAcreateserial', '-out', 'srv.pem', '-days', '30', '-extfile', 'srv.ext'], **q)
    open(run + '/both.pem', 'w').write(open(run + '/srv.key').read() + open(run + '/srv.pem').read())
    os.chmod(run + '/srv.key', 0o600)


class Server:
    def __init__(self, run, name, port, command, env=None):
        self.log = open(f'{run}/{name}.log', 'ab')
        self.name = name
        self.process = subprocess.Popen(command, stdout=self.log, stderr=self.log, stdin=subprocess.DEVNULL, env=env, start_new_session=True)
        for _ in range(600):
            if self.process.poll() is not None: sys.exit(f'{name} did not start: see {run}/{name}.log')
            try:
                socket.create_connection(('127.0.0.1', port), 1).close()
                return
            except OSError: time.sleep(0.1)
        sys.exit(f'{name} does not listen')

    def stop(self):
        self.process.send_signal(signal.SIGINT if self.name == 'postgres' else signal.SIGTERM)
        try: self.process.wait(30)
        except subprocess.TimeoutExpired: self.process.kill()


def start_postgres(d, run):
    b = glob.glob(d + '/pg/usr/lib/postgresql/*/bin')
    if not b: return None
    env = dict(os.environ, LD_LIBRARY_PATH=d + '/pg/usr/lib/x86_64-linux-gnu', LC_ALL='C.UTF-8')
    open(run + '/pw', 'w').write(PW)
    share = d + '/pg/usr/share/postgresql/' + b[0].split('/')[-2]
    subprocess.run([b[0] + '/initdb', '-D', run + '/pgdata', '-U', 'postgres', '--pwfile', run + '/pw', '-A', 'scram-sha-256', '-L', share], check=True, env=env, stdout=subprocess.DEVNULL)
    open(run + '/pgdata/pg_hba.conf', 'w').write('host all md5user 127.0.0.1/32 md5\nhost all plainuser 127.0.0.1/32 password\nhostssl all tlsonly 127.0.0.1/32 scram-sha-256\n'
                                                 'hostnossl all tlsonly 127.0.0.1/32 reject\nhost all all 127.0.0.1/32 scram-sha-256\n')
    return Server(run, 'postgres', PORTS['postgres'], [b[0] + '/postgres', '-D', run + '/pgdata', '-p', str(PORTS['postgres']), '-c', 'listen_addresses=127.0.0.1', '-c', 'unix_socket_directories=',
                  '-c', 'ssl=on', '-c', f'ssl_cert_file={run}/srv.pem', '-c', f'ssl_key_file={run}/srv.key'], env)


def start_mysql(d, run):
    m = d + '/maria'
    if not os.path.exists(m + '/bin/mariadbd'): return None
    subprocess.run([m + '/scripts/mariadb-install-db', '--no-defaults', '--basedir=' + m, '--datadir=' + run + '/mysql', '--auth-root-authentication-method=normal'], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    open(run + '/init.sql', 'w').write(f"ALTER USER root@localhost IDENTIFIED BY '{PW}';\nCREATE USER native@'%' IDENTIFIED BY '{PW}';\nGRANT ALL ON *.* TO native@'%' WITH GRANT OPTION;\n"
        f"INSTALL SONAME 'auth_ed25519';\nCREATE USER ed@'%' IDENTIFIED VIA ed25519 USING PASSWORD('{PW}');\nGRANT ALL ON *.* TO ed@'%';\nCREATE USER nopw@'%';\n"
        f"CREATE USER tlsonly@'%' IDENTIFIED BY '{PW}' REQUIRE SSL;\n")
    return Server(run, 'mysql', PORTS['mysql'], [m + '/bin/mariadbd', '--no-defaults', '--basedir=' + m, '--datadir=' + run + '/mysql', f'--port={PORTS["mysql"]}', '--bind-address=127.0.0.1',
                  '--socket=' + tempfile.mkdtemp(prefix='tcos-live-') + '/s', '--skip-name-resolve', f'--init-file={run}/init.sql', f'--ssl-cert={run}/srv.pem', f'--ssl-key={run}/srv.key', f'--ssl-ca={run}/ca.pem', '--event-scheduler=ON'])


def start_redis(d, run):
    b = d + '/redis/src/redis-server'
    if not os.path.exists(b): return None
    return Server(run, 'redis', PORTS['redis'], [b, '--bind', '127.0.0.1', '--port', str(PORTS['redis']), '--tls-port', str(PORTS['rediss']), '--tls-cert-file', run + '/srv.pem', '--tls-key-file', run + '/srv.key',
                  '--tls-ca-cert-file', run + '/ca.pem', '--tls-auth-clients', 'no', '--requirepass', PW, '--user', 'reader', 'on', '>' + PW, '~*', '+@read', '+@connection', '+info', '--save', '', '--dir', run])


def start_mongo(d, run):
    b = d + '/mongo/bin/mongod'
    if not os.path.exists(b): return None
    os.mkdir(run + '/mongo')
    return Server(run, 'mongodb', PORTS['mongodb'], [b, '--dbpath', run + '/mongo', '--port', str(PORTS['mongodb']), '--bind_ip', '127.0.0.1', '--nounixsocket', '--auth', '--tlsMode', 'preferTLS',
                  '--tlsCertificateKeyFile', run + '/both.pem', '--tlsCAFile', run + '/ca.pem', '--tlsAllowConnectionsWithoutCertificates'])


def start_sqlserver(d, run):
    m = d + '/mssql'
    if not os.path.exists(m + '/opt/mssql/bin/sqlservr'): return None
    os.mkdir(run + '/mssql')
    for f in ('srv.pem', 'srv.key'): shutil.copy(f'{run}/{f}', run + '/mssql/' + f)
    open(run + '/mssql/mssql.conf', 'w').write('[network]\ntlscert = /var/opt/mssql/srv.pem\ntlskey = /var/opt/mssql/srv.key\ntlsprotocols = 1.2,1.3\n[telemetry]\ncustomerfeedback = false\n')
    # It wants to be in /opt and to write to /var/opt: it gets its own view of the file system, where it can write nothing else, and no name lookups (so no usage reports).
    env = dict(ACCEPT_EULA='Y', MSSQL_PID='Developer', MSSQL_SA_PASSWORD=PW, MSSQL_TCP_PORT=str(PORTS['sqlserver']), MSSQL_IP_ADDRESS='127.0.0.1', MSSQL_MEMORY_LIMIT_MB='3000', PATH='/usr/bin:/bin', HOME='/var/opt/mssql',
               LD_LIBRARY_PATH='/opt/mssql/lib:' + m + '/usr/lib/x86_64-linux-gnu')
    server = Server(run, 'sqlserver', PORTS['sqlserver'], ['bwrap', '--die-with-parent', '--unshare-pid', '--ro-bind', '/', '/', '--dev', '/dev', '--proc', '/proc', '--tmpfs', '/opt', '--ro-bind', m + '/opt/mssql', '/opt/mssql',
                    '--tmpfs', '/var/opt', '--bind', run + '/mssql', '/var/opt/mssql', '--tmpfs', '/tmp', '--ro-bind', '/dev/null', os.path.realpath('/etc/resolv.conf'), '/opt/mssql/bin/sqlservr'], env)
    for _ in range(120):   # (it listens before it lets anyone in)
        log = run + '/mssql/log/errorlog'
        if os.path.exists(log) and 'Recovery is complete' in open(log, encoding='utf-8', errors='replace').read(): return server
        time.sleep(1)
    sys.exit('sqlserver does not get ready')


# The password of this run is set when the machine starts: the disk was made with another one, and nothing that is done to it stays.
def start_oracle(d, run):
    folder = d + '/oracle'
    if not os.path.exists(folder + '/config.json'): return None
    script = lambda pw: {'start.sh': f'. /vm/image.env\nexport HOME=/home/oracle ORACLE_PWD={pw}\nexec runuser -u oracle -- /bin/bash -c "$SCRIPT_BASE_DIR/$RUN_FILE"\n'}
    ready = 'DATABASE IS READY TO USE!'
    database_vm.prepare(folder, script('P-' + secrets.token_hex(8)), ready, '. /vm/image.env; runuser -u oracle -- bash -c "echo shutdown immediate | sqlplus -s / as sysdba; lsnrctl stop"')
    m = database_vm.Machine(folder, run + '/oracle.log', script(PW), {PORTS['oracle']: 1521, PORTS['oracle-tls']: 2484})
    m.wait_for(ready, 900)
    # TLS with the certificate that the server made for itself (for "dbhost"). The listener hands such connections to another process, where TLS starts anew.
    print(m.run(r'''. /vm/image.env; A=/opt/oracle/oradata/dbconfig/FREE
sed -i 's/(ADDRESS = (PROTOCOL = IPC)/(ADDRESS = (PROTOCOL = TCPS)(HOST = 0.0.0.0)(PORT = 2484))\n      (ADDRESS = (PROTOCOL = IPC)/' $A/listener.ora
for f in listener sqlnet; do echo 'SSL_CLIENT_AUTHENTICATION = FALSE
WALLET_LOCATION = (SOURCE = (METHOD = FILE)(METHOD_DATA = (DIRECTORY = /opt/oracle/admin/FREE/xdb_wallet)))' >> $A/$f.ora; done
runuser -u oracle -- bash -c "lsnrctl stop; lsnrctl start; echo 'alter system register;' | sqlplus -s / as sysdba" | grep -iE 'error|TNS-|ORA-'; sleep 3'''), end='')
    shown = subprocess.run(['openssl', 's_client', '-connect', f'127.0.0.1:{PORTS["oracle-tls"]}'], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=30).stdout
    certificate = re.search('-----BEGIN.*?END CERTIFICATE-----', shown, re.S)
    if not certificate: m.stop(), sys.exit('oracle does not do TLS')
    open(run + '/oracle.pem', 'w').write(certificate.group(0) + '\n')
    # A user with only the older kind of password check, and one with only the newer.
    print(m.run('''. /vm/image.env; runuser -u oracle -- bash -c "sqlplus -s / as sysdba" <<'S' | grep -E 'ORA-|SP2-'
alter session set container=FREEPDB1;
create user older identified by "PW";
create user newer identified by "PW";
grant create session to older, newer;
declare s varchar2(1000);
begin
  select spare4 into s from sys.user$ where name='OLDER';
  execute immediate 'alter user older identified by values '||chr(39)||regexp_substr(s,'S:[0-9A-F]+')||chr(39);
  select spare4 into s from sys.user$ where name='NEWER';
  execute immediate 'alter user newer identified by values '||chr(39)||regexp_substr(s,'T:[0-9A-F]+')||chr(39);
end;
/
S'''.replace('PW', PW, 2)), end='')
    return m


def start_db2(d, run):
    folder = d + '/db2'
    if not os.path.exists(folder + '/config.json'): return None
    script = lambda pw: {'start.sh': f'. /vm/image.env\nexport HOME=/root LICENSE=accept DB2INST1_PASSWORD={pw} DBNAME=testdb PERSISTENT_HOME=false\nexec /var/db2_setup/lib/setup_db2_instance.sh\n'}
    ready = 'Setup has completed'
    database_vm.prepare(folder, script('P-' + secrets.token_hex(8)), ready, 'sleep 5; su - db2inst1 -c "db2 force applications all; db2 terminate; db2stop force"')
    m = database_vm.Machine(folder, run + '/db2.log', script(PW), {PORTS['db2']: 50000, PORTS['db2-tls']: 50001})
    m.wait_for(ready, 900)
    # Its key file is a PKCS #12 one, with the password beside it in a "stash" of its own kind.
    subprocess.run(['openssl', 'pkcs12', '-export', '-in', run + '/srv.pem', '-inkey', run + '/srv.key', '-certfile', run + '/ca.pem', '-name', 'srv', '-passout', 'pass:' + PW, '-out', run + '/srv.p12'], check=True)
    stash = bytes(b ^ 0xF5 for b in PW.encode() + b'\0' + bytes(1 + secrets.randbelow(255) for _ in range(128 - len(PW))))   # (a second NUL anywhere, and the file is refused)
    files = ''.join(f"base64 -d > $S/{name} <<'Z'\n{base64.encodebytes(data).decode()}Z\n" for name, data in (('s.p12', open(run + '/srv.p12', 'rb').read()), ('s.sth', stash)))
    m.run(f'''echo 'db2inst1:{PW}' | chpasswd
S=/home/db2inst1/ssl; mkdir -p $S
{files}chown -R db2inst1 $S; chmod 700 $S; chmod 600 $S/*
su - db2inst1 -c "db2 update dbm cfg using SSL_SVR_KEYDB $S/s.p12 SSL_SVR_STASH $S/s.sth SSL_SVR_LABEL srv SSL_SVCENAME 50001 SSL_VERSIONS TLSV12,TLSV13; db2set DB2COMM=TCPIP,SSL; db2 force applications all; db2stop force; db2start; db2 activate db testdb"''')
    return m


class Runner:
    def __init__(self, tool, run, verbose): self.tool, self.run, self.verbose = tool, run, verbose

    def url(self, kind, user='', db='', options='', password=None, host='localhost', port=None):
        login = f'{user}:{PW if password is None else password}@' if user or password is not None else ''
        return f'{kind}://{login}{host}:{PORTS[port or kind]}/{db}{"?" + options if options else ""}'

    # Runs `script` and checks that every pattern of `expect` is found, in this order, and nothing of `never`.
    def case(self, name, url, script, expect, never=('AddressSanitizer', 'runtime error', r'^! (?!.*expected)'), ca='ca.pem'):
        global passed, failed
        p = subprocess.run([self.tool, url, '--ca', f'{self.run}/{ca}'], input='\n'.join(script) + '\n' if script else '', capture_output=True, text=True, timeout=300, errors='replace')
        out = p.stdout + p.stderr
        at, wrong = 0, []
        for e in expect:
            m = re.compile(e, re.M).search(out, at)
            if not m: wrong.append('missing: ' + e)
            else: at = m.end()
        failures_wanted = any(e.startswith('!') or e.startswith(r'^!') for e in expect)
        for n in never:
            if failures_wanted and n.startswith('^!'): continue
            wrong += ['not wanted: ' + m.group(0) + out[m.end():m.end() + 200].split('\n')[0] for m in list(re.compile(n, re.M).finditer(out))[:5]]
        if wrong: failed += 1
        else: passed += 1
        print('FAIL' if wrong else 'ok  ', name)
        if wrong: print('     ' + '\n     '.join(wrong))
        open(f'{self.run}/{re.sub(chr(91) + "^a-z0-9" + chr(93) + "+", "-", name.lower())}.out', 'w').write(out)
        if self.verbose or wrong: print(re.sub('^', '       | ', out[:6000 if wrong else 10**6], flags=re.M))
        return out


sys.path.insert(0, os.path.join(ROOT, 'tests'))
import database_live_cases as cases   # noqa: E402
import database_vm   # noqa: E402


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--servers', required=True)
    p.add_argument('--only', default='')
    p.add_argument('--accept-sql-server-licence', action='store_true')
    p.add_argument('--accept-oracle-licence', action='store_true')
    p.add_argument('--accept-db2-licence', action='store_true')
    p.add_argument('--keep', action='store_true')
    p.add_argument('--verbose', action='store_true')
    a = p.parse_args()
    d = os.path.abspath(a.servers)
    run = d + '/run'
    shutil.rmtree(run, ignore_errors=True)
    os.makedirs(run, mode=0o700)
    tool = build(d)
    certificates(run)
    r = Runner(tool, run, a.verbose)
    for name, start, test in (('postgres', start_postgres, cases.postgres), ('mysql', start_mysql, cases.mysql), ('redis', start_redis, cases.redis), ('mongodb', start_mongo, cases.mongodb),
                              ('sqlserver', start_sqlserver, cases.sqlserver), ('oracle', start_oracle, cases.oracle), ('db2', start_db2, cases.db2)):
        if a.only and name not in a.only.split(','): continue
        flag = {'sqlserver': 'accept_sql_server_licence', 'oracle': 'accept_oracle_licence', 'db2': 'accept_db2_licence'}.get(name)
        if flag and not getattr(a, flag):
            print(f'skip {name} (its licence terms: --{flag.replace("_", "-")})')
            continue
        server = start(d, run)
        if not server:
            print('skip', name, '(not there)')
            continue
        r.server = server
        try:
            test(r, PW)
            if a.keep:
                print('password', PW, '- Enter stops', name)
                input()
        finally: server.stop()
    print(f'{passed} passed, {failed} failed')
    sys.exit(failed != 0)


if __name__ == '__main__': main()
