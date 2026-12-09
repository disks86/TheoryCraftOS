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
(`TransferSites::parse_address`).

## How it is built

| Part | File | What it does |
| --- | --- | --- |
| The window | `src/Desktop/TransferClient.{hpp,cpp}` | Menus, the connection row, the two sides, the queue lists, the log |
| The engine | `src/Desktop/TransferEngine.{hpp,cpp}` | The queue and the commands of both sides, on one worker thread |
| Sites and known servers | `src/Desktop/TransferSites.{hpp,cpp}` | `/AppStore/FileTransfer/sites.db`: the saved sites and the accepted identities |
| Site Manager | `src/Desktop/SiteManager.{hpp,cpp}` | The dialog that changes the saved sites |
| Questions | `src/Desktop/TransferDialogs.{hpp,cpp}` | "Is this the server?" and "The file is there already" |
| Access to the servers | `ITransferAccess`, implemented in `src/main.cpp` | Who signs in, how FTP is secured, the trusted identities |

The servers are the network file systems mounted at `/SFTP/<host[:port]>` and `/FTPS/<host[:port]>`, the same ones File Explorer shows.
The window never calls them on the interface thread: listing a folder, making, renaming and deleting, and every transfer go through the
engine, whose worker reports back and the window then updates itself (`TransferClient::process_events`). Commands run before transfers
and between the 256 KiB pieces of one, so the sides stay usable while a large file is on its way.

## Connecting

1. The server's identity. Before anything is sent, the SSH host key or the TLS certificate is checked against the identities accepted so
   far (`network::HostTrust`). A server seen for the first time, or one that shows another identity than last time, is put to the user with
   its SHA-256 fingerprint (an SSH key's as OpenSSH prints it, a certificate's as hex pairs). **Cancel** is the default button. Accepted
   identities are kept in `sites.db` and loaded when the desktop starts.
2. Signing in. FTP without a user name signs in as `anonymous`. Otherwise the server's request for a name and password opens the sign-in
   dialog; a refused password opens it again.
3. Plain FTP with a user name asks first, since the password and the files cross the network unprotected.

Passwords are never written anywhere. The one typed is kept in memory while the connection lasts, so that Reconnect does not ask again,
and forgotten on Disconnect.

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

## Keys

| Key | Does |
| --- | --- |
| Enter | In the host row: connect. In a path box: show that folder. On a folder: open it. On a file: transfer it |
| Backspace | Up one level |
| F2 | Rename |
| Del | Delete (asks first) |
| F5 | Refresh |
| Ctrl+A | Select all |

## Tests

- `tests/run_host_tests.sh TransferEngineTest`: the queue, every "if exists" choice, interruptions, commands, memory failures, threads.
- `tests/run_host_tests.sh TransferSitesTest`: the store, addresses, known servers, truncated and damaged databases.
- `tests/run_host_tests.sh UiGuideTest` (`tests/UiGuide/Transfer.inc`): the window, its dialogs and the Site Manager against a gated
  server, and against the interface guidelines.
- `tests/filetransfer_qemu.sh`: the real kernel under QEMU (a build with `TCOS_FILETRANSFER_SELFTEST`) opens the window, accepts the identity of a
  paramiko SFTP server on the host, uploads a 3 MiB file and downloads one; the script compares the fingerprint shown and the bytes that arrived.
- `tests/run_host_tests.sh SshFtpTest`, `tests/sftp_live.sh`, `tests/ftps_live.sh`: the protocols, the latter two against real servers.

## Open gaps

- SSH signs in with a password only: no public keys, no keyboard-interactive, no agent.
- Passwords are not saved, by design; there is no keyring to put them in yet.
- One connection per server, so one transfer at a time, and a listing waits for the piece being transferred.
- FTP uses passive mode only, and IPv4 only.
- No bandwidth limit, no synchronized browsing, no directory comparison, no remote file editing, no proxy support.
- A file's permissions are not shown or changed (the listing has name, size, type and time).
- The server's home folder is not asked for: a site without a server folder starts at `/`.
