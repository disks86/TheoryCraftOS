# File Transfer

File Transfer copies files between this computer and a server. It is a kernel-mode application of the desktop (`desktop::TransferClient`,
Start menu: **File Transfer**), in the manner of FileZilla: this computer's files on the left, the server's on the right, a queue of
transfers below and a log of what happened above.

## Protocols

| Protocol | What it is | Usual port |
| --- | --- | --- |
| SFTP (SSH) | The SSH file transfer protocol (`network::SftpFileSystem`) | 22 |
| FTP over TLS (explicit) | FTP that turns TLS on with `AUTH TLS` before signing in (FTPES) | 21 |
| FTP over TLS (implicit) | FTP inside TLS from the first byte (FTPS) | 990 |
| FTP (not encrypted) | Plain FTP. Asked about before a name and a password are sent | 21 |

The host box also takes a whole address: `sftp://`, `ftpes://`, `ftps://` or `ftp://`, then `user[:password]@host[:port][/folder]`
(`TransferSites::parse_address`). An IPv6 address goes in brackets where a port may follow: `sftp://ann@[2001:db8::5]:2222/home`. A site
keeps it without the brackets; the file systems are given `[address]` or `[address]:port`.

## How it is built

| Part | File | What it does |
| --- | --- | --- |
| The window | `src/Desktop/TransferClient.{hpp,cpp}` | Menus, the connection row, the two sides, the queue lists, the log |
| The engine | `src/Desktop/TransferEngine.{hpp,cpp}` | The queue and the commands of both sides, on worker threads: up to ten transfers at once and one more thread for commands |
| Sites and known servers | `src/Desktop/TransferSites.{hpp,cpp}` | `/AppStore/FileTransfer/sites.db`: the saved sites and their options, the accepted identities, the settings, and the password vault |
| Site Manager | `src/Desktop/SiteManager.{hpp,cpp}` | The dialog that changes the saved sites |
| Questions | `src/Desktop/TransferDialogs.{hpp,cpp}` | "Is this the server?", "The file is there already", a short form (master password, passphrase, a server's questions, settings) and the permissions dialog |
| Access to the servers | `ITransferAccess`, implemented in `src/main.cpp` | Who signs in and with what, the proxy, the connection limit, FTP's security and data mode, the home folder, the trusted identities |
| Keys and proxies | `src/Network/Ssh/SshKey.{hpp,cpp}`, `src/Network/Proxy/ProxyConnector.{hpp,cpp}` | Private key files and their signatures; SOCKS5, SOCKS4a and HTTP CONNECT |

The servers are the network file systems mounted at `/SFTP/<host[:port]>` and `/FTPS/<host[:port]>`, the same ones File Explorer shows.
The window never calls them on the interface thread: listing a folder, making, renaming and deleting, and every transfer go through the
engine, whose worker reports back and the window then updates itself (`TransferClient::process_events`). Commands run before transfers
and between the 256 KiB pieces of one, so the sides stay usable while a large file is on its way.

## Connecting

1. The server's identity. Before anything is sent, the SSH host key or the TLS certificate is checked against the identities accepted so
   far (`network::HostTrust`). A server seen for the first time, or one that shows another identity than last time, is put to the user with
   its SHA-256 fingerprint (an SSH key's as OpenSSH prints it, a certificate's as hex pairs). **Cancel** is the default button. Accepted
   identities are kept in `sites.db` and loaded when the desktop starts.
2. Signing in. A site says how (Site Manager, **Logon type**):

   | Logon type | What happens |
   | --- | --- |
   | Anonymous | FTP signs in as `anonymous` |
   | Ask for the password | The server's request for a name and password opens the sign-in dialog; a refused password opens it again. Nothing is kept |
   | Saved password | The password comes out of the vault (below) |
   | Key file (SFTP) | The private key in the file signs in. An encrypted key asks for its passphrase, and says when it was wrong. A key the server refuses leaves the password dialog as the way in |
   | Interactive (SFTP) | The server's own questions (a password, a one-time code) are shown as it words them, round by round |

   A connection made from the host row asks for the password, or signs in to FTP as `anonymous` when no user is named. What an SSH
   server says before the sign-in (its banner) goes to the log. An expired SSH password is asked for anew through the same questions.
3. Plain FTP with a user name asks first, since the password and the files cross the network unprotected.
4. Where it starts. A site that names no server folder starts in the folder the server puts the user in (SFTP `REALPATH .`, FTP `PWD`
   after the login), or at `/` when the server does not say.

A server whose identity nobody answered about is not left marked: when the dialog is cancelled or the window closes,
`HostTrust::stop_asking` takes the mark back, so File Explorer reaches that server as it did before.

### Key files

OpenSSH's own format (`-----BEGIN OPENSSH PRIVATE KEY-----`, plain or encrypted with bcrypt and AES-CTR, AES-CBC, AES-GCM or
ChaCha20-Poly1305), and unencrypted PEM: PKCS#1 RSA, SEC1 EC and PKCS#8. Key types: Ed25519, RSA (signed with `rsa-sha2-512`,
`rsa-sha2-256`, and `ssh-rsa` only where the server has nothing better) and ECDSA on P-256, P-384 and P-521. The file is read when the
connection is made and forgotten when it ends.

### Saved passwords

A site's password and its proxy's password can be kept. They are encrypted in `sites.db` with AES-256-GCM under a key made from a
**master password** with PBKDF2-HMAC-SHA-256 (600 000 rounds, a random salt); each is padded to a multiple of 64 bytes and bound to its
site, so a row copied to another site does not open. The master password is chosen when the first password is saved, is asked for once
each time File Transfer starts and a saved password is needed, and is never stored. **File > Master Password...** changes it, or - for
somebody who forgot it - forgets every saved password with it. Without the master password a site still connects: its own password is
asked for.

Passwords that are only asked for are kept in memory while the connection lasts, so that Reconnect does not ask again, and forgotten on
Disconnect.

### Proxies, FTP data connections, IPv6

- A site can go through a SOCKS5, SOCKS4a or HTTP CONNECT proxy, with a user name and password where the proxy wants them. The proxy
  is given the server's name, so the proxy looks it up.
- FTP data connections are passive (EPSV, then PASV) unless the site says **Active mode** (EPRT or PORT: the server connects back). A
  server that refuses the chosen way is tried the other way. Active mode does not work through a proxy, and the Site Manager says so.
- SFTP and FTP reach IPv6 servers by address or by a name that has only an IPv6 address. A name with both is reached over IPv4.

## Transfers

- **Upload** and **Download** put what is chosen on a side into the queue, to go to the folder shown on the other side, and start the
  queue. **Add to Queue** only queues. Enter or a double click on a file transfers it; dragging from one side to the other does the same.
- A folder goes with everything in it. Symbolic links to folders and special nodes (devices, pipes) are skipped.
- **If the file exists**: Ask (the default), Replace, Replace If Newer (newer, or of another size), Resume (add what is missing), Keep
  Both (the new file gets a number), Skip. The question can set the answer for every file in the queue.
- **Keep Modification Times** gives the copy the time of the original (SFTP `SETSTAT`, FTP `MFMT` where the server has it).
- A connection that breaks is tried again twice from where the target ends. A transfer that fails or is stopped keeps what arrived;
  **Retry Failed Transfers** goes on from there.
- The queue has three lists: queued files, failed (and stopped) transfers, successful transfers.
- **Edit > Settings...**: how many files are transferred at once (1 to 10, two unless changed) and a download and an upload limit in
  KiB a second (all transfers of a direction share it). A site may set its own number of connections; otherwise there is one more
  connection than transfers, so that looking into a folder does not wait for a file. The status bar shows the speed.

## More to do with a server's files

- **File Permissions...** shows who may read, write and run what is chosen on the server, as nine boxes and as the number `chmod`
  takes, and changes it (SFTP `SETSTAT`; FTP `MFF UNIX.mode` or `SITE CHMOD`). For a folder it can go to everything inside, to the files
  only, or to the folders only. The server's side has a Permissions column.
- **View or Edit** fetches a file of the server into `/AppStore/FileTransfer/Edit/<n>/`, opens it with the program for its kind and
  watches the copy. When it has been saved, File Transfer offers to upload it in place of the server's file (when its window is the one
  in use; until then the log says so). The copies are removed on Disconnect.
- **Properties** (Alt+Enter, last in each side's menu): the property sheet for a file of this computer; for the server's, what the
  list knows about it.
- **View > Compare Folders**: each side says in a *Compared* column what the other has differently: *Only here*, *Newer*, *Older*
  (times more than a minute apart), *Different size*, *Different kind*.
- **View > Synchronized Browsing**: a step into a folder, or up, on one side is taken on the other. Where the other side has no such
  folder it is turned off, and says so. A path typed into a path box moves that side only.

## Keys

| Key | Does |
| --- | --- |
| Enter | In the host row: connect. In a path box: show that folder. On a folder: open it. On a file: transfer it |
| Backspace | Up one level |
| F2 | Rename |
| Del | Delete (asks first) |
| F5 | Refresh |
| Alt+Enter | Properties |
| Ctrl+A | Select all |

## Tests

- `tests/run_host_tests.sh TransferEngineTest`: the queue, every "if exists" choice, interruptions, commands, memory failures, several
  transfers at once, the speed limit against a clock of its own, permissions through folders. Also clean under ThreadSanitizer.
- `tests/run_host_tests.sh TransferSitesTest`: the store, addresses (IPv6 too), site options, settings, the vault (PBKDF2 vectors, wrong
  and changed master passwords, damaged and truncated rows), known servers, truncated and damaged databases.
- `tests/run_host_tests.sh UiGuideTest` (`tests/UiGuide/Transfer.inc`): the window, its dialogs and the Site Manager against a gated
  server, every way of signing in, and the interface guidelines.
- `tests/run_host_tests.sh SshFtpTest SftpThreadTest FtpTest ProxyTest CryptoTest`: the protocols against in-process servers: key files
  (50 vectors, truncated and bit-flipped), public key, keyboard-interactive and password logins, FTP conversations in both data modes and
  over IPv6, the connection pools under threads, the proxies, bcrypt-pbkdf and Ed25519 signatures.
- `tests/sftp_live.sh`, `tests/ftps_live.sh`: real servers on loopback (paramiko, pyftpdlib), with `tests/proxy_test_server.py`.
- `tests/filetransfer_qemu.sh`: the real kernel under QEMU (a build with `TCOS_FILETRANSFER_SELFTEST`) opens the window, accepts the
  server's identity, uploads a 3 MiB file and downloads one; the script compares the fingerprint shown and the bytes that arrived. One
  round over SFTP, one over FTP with explicit TLS.

## Open gaps

- No SSH agent: the system has none. Keys come from files.
- Key files that are not read: legacy encrypted PEM (`Proc-Type: 4,ENCRYPTED`), encrypted PKCS#8, PuTTY `.ppk`, DSA, security-key
  (`sk-`) keys and certificates. They are refused as unsupported.
- Interoperability is tested against paramiko and pyftpdlib. OpenSSH's `sshd` was not on the test machine.
- FTP over TLS does not resume the control connection's TLS session on data connections; a server that insists on it (vsftpd
  `require_ssl_reuse=YES`) refuses transfers.
- FTP active mode announces this machine's own address, so it does not work from behind NAT. `ACCT` is not sent.
- IPv6 through the kernel's own TCP stack has unit tests of the connector only; it was not run end to end in QEMU.
- A server's file opened for editing is watched for as long as the connection lasts; changes saved after Disconnect are not uploaded.
- The Properties of a server's file are what the listing said, not a property sheet.
