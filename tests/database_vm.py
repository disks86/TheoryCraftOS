"""Runs a database that is published only as a container image, for database_live.py: the image is unpacked onto a disk of its own and started in a small virtual
machine with this computer's Linux kernel, since such a server wants several users and root. The machine has no way out to a network; the ports asked for
are forwarded from 127.0.0.1. Needs qemu-system-x86_64, /dev/kvm, busybox, cpio, mke2fs and a readable /boot/vmlinuz.

  tests/database_vm.py HOST REPOSITORY TAG DIR   downloads an image's layers (DIR/*.layer) and config.json, checking every digest. Read the licence first."""
import ctypes, glob, hashlib, json, os, posixpath, re, secrets, shlex, shutil, signal, socket, subprocess, sys, tarfile, tempfile, time, urllib.error, urllib.parse, urllib.request

INIT = r'''#!/bin/busybox sh
B=/bin/busybox
$B mkdir -p /proc /sys /dev /root
$B mount -t proc proc /proc; $B mount -t sysfs sys /sys; $B mount -t devtmpfs dev /dev
$B mkdir -p /dev/pts /dev/shm; $B mount -t devpts pts /dev/pts; $B mount -t tmpfs -o size=75% shm /dev/shm
$B ip link set lo up; $B ip addr add 10.0.2.15/24 dev eth0; $B ip link set eth0 up
$B mount -t ext4 /dev/vda /root || $B poweroff -f
if [ ! -f /root/.unpacked ]; then $B tar xf /dev/vdb -C /root && $B touch /root/.unpacked || $B poweroff -f; fi
for d in dev proc sys; do $B mkdir -p /root/$d; $B mount -o rbind /$d /root/$d; done
$B rm -rf /root/vm; $B cp -r /vm /root/vm; $B chmod -R a+rX /root/vm
$B hostname dbhost; echo '127.0.0.1 localhost
10.0.2.15 dbhost' > /root/etc/hosts; $B rm -f /root/etc/resolv.conf; : > /root/etc/resolv.conf
$B setsid $B chroot /root /bin/bash /vm/start.sh > /dev/ttyS0 2>&1 < /dev/null &
exec 9<> /dev/hvc0; $B stty raw -echo <&9   # (kept open, or it would be as before)
while :; do $B dd bs=4096 if=/dev/hvc0 2> /dev/null | $B chroot /root /bin/bash > /dev/hvc0 2>&1; done   # (through a pipe, so that it does not talk as to a person)
'''


# The layers of an image (DIR/*.layer, in order) as one tar file, what later layers delete left out.
def flatten(source, out):
    layers, final = sorted(glob.glob(source + '/*.layer')), {}
    clean = lambda n: posixpath.normpath('/' + n).lstrip('/')

    def drop(test):
        for k in [k for k in final if test(k)]: del final[k]

    for i, layer in enumerate(layers):
        with tarfile.open(layer, 'r:*') as t:
            for m in t:
                n = clean(m.name)
                folder, base = posixpath.split(n)
                if base == '.wh..wh..opq': drop(lambda k: k.startswith(folder + '/') and final[k] != i)
                elif base.startswith('.wh.'):
                    gone = posixpath.join(folder, base[4:])
                    drop(lambda k: (k == gone or k.startswith(gone + '/')) and final[k] != i)
                elif n: final[n] = i
    with tarfile.open(out, 'w', format=tarfile.GNU_FORMAT) as o:
        for i, layer in enumerate(layers):
            with tarfile.open(layer, 'r:*') as t:
                for m in t:
                    m.name = clean(m.name)
                    if final.get(m.name) != i: continue
                    m.pax_headers = {}
                    if m.islnk(): m.linkname = clean(m.linkname)
                    o.addfile(m, t.extractfile(m) if m.isreg() else None)


class Machine:
    # `files` (name to text) are put in /vm; start.sh is run by root. With `keep` what happens on the disk stays there.
    def __init__(self, folder, log, files, ports, memory='6G', keep=False, tar=None):
        self.work = tempfile.mkdtemp(prefix='tcos-vm-')
        root = self.work + '/initrd'
        for d in ('bin', 'lib64', 'vm'): os.makedirs(f'{root}/{d}')
        shutil.copy('/usr/bin/busybox', root + '/bin/busybox')
        for word in subprocess.run(['ldd', '/usr/bin/busybox'], capture_output=True, text=True).stdout.split():
            if word.startswith('/'):
                os.makedirs(root + os.path.dirname(word), exist_ok=True)
                shutil.copy(word, root + word)
        open(root + '/init', 'w').write(INIT)
        os.chmod(root + '/init', 0o755)
        config = json.load(open(folder + '/config.json'))['config']
        files = dict(files, **{'image.env': ''.join('export ' + k + '=' + shlex.quote(v) + '\n' for k, v in (e.split('=', 1) for e in config['Env']))})
        for name, text in files.items(): open(f'{root}/vm/{name}', 'w').write(text)
        names = subprocess.run(['find', '.'], cwd=root, capture_output=True, check=True).stdout
        with open(self.work + '/initrd.img', 'wb') as f: subprocess.run(['cpio', '-o', '-H', 'newc', '-R', '0:0', '--quiet'], input=names, stdout=f, cwd=root, check=True)
        forward = ''.join(f',hostfwd=tcp:127.0.0.1:{here}-:{there}' for here, there in ports.items())
        command = ['qemu-system-x86_64', '-enable-kvm', '-cpu', 'host', '-smp', '4', '-m', memory, '-display', 'none', '-no-reboot', '-kernel', f'/boot/vmlinuz-{os.uname().release}', '-initrd', self.work + '/initrd.img',
                   '-append', 'console=ttyS0 panic=-1 quiet', '-serial', 'file:' + log, '-monitor', 'none', '-nic', 'user,model=virtio-net-pci,restrict=on' + forward, '-device', 'virtio-serial',
                   '-chardev', f'socket,id=c,path={self.work}/shell,server=on,wait=off', '-device', 'virtconsole,chardev=c',
                   '-drive', f'file={folder}/disk.img,format=raw,if=virtio,cache=unsafe' + ('' if keep else ',snapshot=on')]
        if tar: command += ['-drive', f'file={tar},format=raw,if=virtio,readonly=on']
        self.log = log
        self.process = subprocess.Popen(command, stdin=subprocess.DEVNULL, start_new_session=True,
                                        preexec_fn=lambda: ctypes.CDLL(None).prctl(1, signal.SIGKILL))   # (PR_SET_PDEATHSIG: it ends with this program)
        self.shell = socket.socket(socket.AF_UNIX)
        for _ in range(100):
            try: self.shell.connect(self.work + '/shell')
            except OSError: time.sleep(0.1)
            else: break

    # Waits for a line of start.sh.
    def wait_for(self, text, seconds):
        for _ in range(seconds * 2):
            if os.path.exists(self.log) and text in open(self.log, errors='replace').read(): return
            if self.process.poll() is not None: break
            time.sleep(0.5)
        self.stop()
        sys.exit(f'the server does not get ready: see {self.log}')

    # Runs a script as root in the machine and returns what it printed.
    def run(self, script, seconds=300):
        mark = secrets.token_hex(8)
        body = f'/vm/{mark}.sh'
        self.shell.settimeout(seconds)
        self.shell.sendall(f"cat > {body} <<'{mark}'\n{script}\n{mark}\nbash {body} </dev/null 2>&1; rm -f {body}; echo end-{mark[:8]}-{mark[8:]}\n".encode())
        out = b''
        end = f'end-{mark[:8]}-{mark[8:]}'.encode()
        while end not in out:
            more = self.shell.recv(65536)
            if not more: break
            out += more
        return out.split(end)[0].decode(errors='replace')

    def stop(self, orderly=False):
        if orderly and self.process.poll() is None:
            self.shell.sendall(b'sync; mount -o remount,ro / ; echo s > /proc/sysrq-trigger; sleep 2; echo o > /proc/sysrq-trigger\n')
            try: self.process.wait(60)
            except subprocess.TimeoutExpired: pass
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait()
        self.shell.close()
        shutil.rmtree(self.work, ignore_errors=True)


# The disk of an image in `folder` (its layers and config.json), made when it is not there yet: unpacked, and started once with `files` until `ready`.
def prepare(folder, files, ready, finish, seconds=1800):
    if os.path.exists(folder + '/prepared'): return
    disk, tar, log = folder + '/disk.img', folder + '/image.tar', folder + '/prepare.log'
    for f in (disk, log):
        if os.path.exists(f): os.remove(f)
    print('unpacking', folder, flush=True)
    if not os.path.exists(tar): flatten(folder, tar)
    with open(disk, 'wb') as f: f.truncate(24 << 30)
    subprocess.run(['/sbin/mke2fs', '-q', '-t', 'ext4', disk], check=True)
    m = Machine(folder, log, files, {}, keep=True, tar=tar)
    m.wait_for(ready, seconds)
    print(m.run(finish, 600))
    m.stop(orderly=True)
    os.remove(tar)
    open(folder + '/prepared', 'w').close()


# Downloads a public image for this kind of computer, without signing in.
def download(host, repository, tag, folder):
    class NoLogin(urllib.request.HTTPRedirectHandler):   # (the store that a registry sends on to must not get the token)
        def redirect_request(self, *a):
            r = super().redirect_request(*a)
            if r: r.remove_header('Authorization')
            return r
    opener, token = urllib.request.build_opener(NoLogin), None
    kinds = ', '.join('application/vnd.' + t for t in ('docker.distribution.manifest.list.v2+json', 'oci.image.index.v1+json', 'docker.distribution.manifest.v2+json', 'oci.image.manifest.v1+json'))

    def get(path):
        nonlocal token
        for _ in range(2):
            r = urllib.request.Request(f'https://{host}/v2/{repository}/{path}', headers={'Accept': kinds})
            if token: r.add_header('Authorization', 'Bearer ' + token)
            try: return opener.open(r, timeout=60)
            except urllib.error.HTTPError as e:
                ask = e.headers.get('WWW-Authenticate', '')
                if e.code != 401 or not ask.startswith('Bearer'): raise
                q = dict(re.findall(r'(\w+)="([^"]*)"', ask))
                realm = q.pop('realm')
                q.setdefault('scope', f'repository:{repository}:pull')
                j = json.load(urllib.request.urlopen(realm + '?' + urllib.parse.urlencode(q), timeout=60))
                token = j.get('token') or j.get('access_token')
        sys.exit(f'{host} does not give {repository} to everybody')

    def blob(digest, path):
        h = hashlib.sha256()
        with get('blobs/' + digest) as r, open(path, 'wb') as f:
            while part := r.read(1 << 20):
                h.update(part)
                f.write(part)
        if 'sha256:' + h.hexdigest() != digest: sys.exit(f'{path} is damaged')

    m = json.load(get('manifests/' + tag))
    if 'manifests' in m: m = json.load(get('manifests/' + next(x['digest'] for x in m['manifests'] if x['platform']['architecture'] == 'amd64')))
    os.makedirs(folder)
    blob(m['config']['digest'], folder + '/config.json')
    for i, layer in enumerate(m['layers']):
        print(f'{i + 1} of {len(m["layers"])}: {layer["size"]} bytes', flush=True)
        blob(layer['digest'], f'{folder}/{i:03}.layer')


if __name__ == '__main__':
    if len(sys.argv) != 5: sys.exit(__doc__)
    download(*sys.argv[1:])
