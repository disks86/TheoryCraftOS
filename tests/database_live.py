#!/usr/bin/env python3
"""Runs the database drivers (tests/DatabaseLive.cpp) against real servers on this machine, loopback only.

  tests/database_live.py --servers DIR [--only NAME,...] [--keep] [--verbose]

DIR has the servers, unpacked from what their makers publish (nothing is installed): pg/ (the PostgreSQL project's Debian packages), maria/ (MariaDB's
linux-systemd tarball), redis/ (built in its source folder with `make BUILD_TLS=yes`), mongo/ (MongoDB's tarball), mssql/ (Microsoft's Ubuntu 22.04 package,
with Ubuntu's libldap-2.5-0 and libsss-nss-idmap0 unpacked into the same folder; needs bwrap). SQL Server is started only with --accept-sql-server-licence, which says
that you accept its licence terms: they are Microsoft's, for the Developer edition. One that is missing is skipped. Data,
certificates and logs go to DIR/run, new each time. --keep leaves the servers running until Enter is pressed.
Not part of run_host_tests.sh, since it needs those servers."""
import argparse, glob, os, re, secrets, shutil, signal, socket, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PORTS = {'postgres': 15432, 'mysql': 13306, 'redis': 16379, 'rediss': 16380, 'mongodb': 17017, 'sqlserver': 11433}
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


class Runner:
    def __init__(self, tool, run, verbose): self.tool, self.run, self.verbose = tool, run, verbose

    def url(self, kind, user='', db='', options='', password=None, host='localhost'):
        login = f'{user}:{PW if password is None else password}@' if user or password is not None else ''
        return f'{kind}://{login}{host}:{PORTS[kind]}/{db}{"?" + options if options else ""}'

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


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--servers', required=True)
    p.add_argument('--only', default='')
    p.add_argument('--accept-sql-server-licence', action='store_true')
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
                              ('sqlserver', start_sqlserver, cases.sqlserver)):
        if a.only and name not in a.only.split(','): continue
        if name == 'sqlserver' and not a.accept_sql_server_licence:
            print('skip sqlserver (its licence terms: --accept-sql-server-licence)')
            continue
        server = start(d, run)
        if not server:
            print('skip', name, '(not there)')
            continue
        try:
            test(r, PW)
            if a.keep:
                print('password', PW, '- Enter stops', name)
                input()
        finally: server.stop()
    print(f'{passed} passed, {failed} failed')
    sys.exit(failed != 0)


if __name__ == '__main__': main()
