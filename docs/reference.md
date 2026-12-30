# Slate VNC Viewer reference

This page covers details beyond the [quick start](../README.md#quick-start).

## Addresses and files

| Address | Meaning |
| --- | --- |
| `host` | Port 5900 |
| `host:1` | Display 1, which is port 5901. Numbers below 100 are displays |
| `host:5901`, `host::5901` | Port 5901. Two colons always mean a port |
| `[2001:db8::1]:1` | An IPv6 address with a display or port |
| `vnc://host:5901` | A web address. Names, passwords and options in it are ignored |

If a name has several addresses, the viewer tries the next one after 250 ms without waiting for the first to fail.

**Import**, a file on the command line and dropping a file onto the main window accept `.vnc` files of RealVNC, TightVNC and TigerVNC. The viewer takes over the host, port, user name, view only, shared and full screen settings and the password. Such files only scramble the password with a published key, so treat them like the password itself.

## Order of the connections

The list starts with the connection used last. To put it in your own order, drag a connection up or down. Hold it above or below the list to scroll, and press **Esc** to leave it where it was. After that, using a connection no longer moves it, and new ones go on top. While you search, a connection moves next to the match it is dropped at. Those that the search hides keep their order.

To return to the automatic order, right-click a connection and choose **Sort by last use**.

## Settings storage

Connections live in `HKEY_CURRENT_USER\Software\SlateVNCViewer`. Remembered passwords are encrypted for your Windows account with DPAPI. The viewer never writes them anywhere in readable form. Deleting a connection deletes its password. The keys of trusted servers are in `Servers` below the same key, by address and gateway.

To remove everything, delete `SlateVNCViewer.exe` and that registry key.

## Update verification and recovery

The viewer fetches [a signed release record](../updater/slate.ticket) over HTTPS from the public GitHub repository. The check sends no addresses, names, passwords, settings or activity logs. Only newer, unignored releases trigger automatic downloads. The viewer stores the automatic check preference, the choice to reopen **App updates** after a restart and the version to skip as `AutoCheckForUpdates`, `ReopenAfterUpdate` and `IgnoredUpdateVersion` in its registry key. `ListenAfterUpdate` holds the port during a restart if the viewer was waiting for servers.

The viewer verifies the record with its embedded RSA public key, then checks the executable's length, SHA-256 digest and x64 image type. The installer repeats those checks and verifies the staged file's Windows version and original filename before closing the current copy. The viewer has its own key and its own mark in the record, so it never accepts a release of the server. If the repository changes between requests, a mismatched download is rejected. Check again in a moment.

Before it offers an update, the viewer checks whether your normal Windows account can create temporary files beside `SlateVNCViewer.exe` and read, write and replace it. Owning the file alone does not guarantee these permissions. The viewer never changes permissions to make an update possible.

- **Your account** can update a writable portable copy without administrator approval. This also works in `Program Files\SlateVNCViewer` if only your account, Administrators, SYSTEM and TrustedInstaller own or can modify the folder and executable. Write access granted to a shared group such as Users blocks this route in Program Files.
- **Administrator approval** is available only in `Program Files\SlateVNCViewer`. For a protected installation, both items must be owned by Administrators, SYSTEM or TrustedInstaller. Only those accounts may have write or delete access or permission to change ownership or permissions. An administrator can approve this update for a standard user. Portable copies never request elevation for an update.
- **Personal administrator accounts** can also own or write to the folder or executable, if Windows confirms that your own account is an administrator. Start the viewer normally and use the same account to approve the update. The helper checks the account again.

An open session blocks the installation, because the restart would end it. An offer that nobody asked for also waits until Windows is unlocked, the main window is not minimized and no address is being edited.

The helper rechecks access before replacing `SlateVNCViewer.exe` and restarts the viewer under the original user account. If the new version fails to launch or exits before confirming startup, the helper attempts to restore the previous version. If startup stalls, it leaves a `.bak` file beside the executable. Keep that file until you confirm the new version works.

### If an update is blocked

Click the version number in the title bar to open **App updates**. If the last automatic check failed, it reads **Check failed** and opens the error. **Check now** contacts GitHub again. **Check installation** reports whether the update can run under your account, needs administrator approval or is blocked. This local check writes no files and requests no elevation. File locks, security software or later permission changes can still prevent replacement.

After correcting a problem, click **Check installation** again. If a verified download is still available, the installation button will reappear. You must still click it to start the update.

- **Portable copy running as administrator.** Close the viewer and open `SlateVNCViewer.exe` normally from a writable folder in your profile, such as `%LOCALAPPDATA%\Programs\SlateVNCViewer`. Avoid **Run as administrator**.
- **Insufficient access or read-only file.** Check the file's **Properties** and the folder's **Security** tab. For a personal copy, use a writable folder in your profile.
- **File ownership.** Check **Properties → Security → Advanced → Owner** on `SlateVNCViewer.exe`. If you installed it with your own administrator account, use that account to start the viewer and approve the update. Otherwise, ask an administrator to install a verified file owned by Administrators. Keep inherited permissions.
- **Folder ownership or unsafe permissions.** Have an administrator restore the protected Program Files permissions or create a fresh SlateVNCViewer folder owned by Administrators and install a verified copy there. Do not give Users write access to Program Files.
- **Administrator approval was blocked.** Ask an administrator to review the elevation policy or install the verified release manually.
- **Download or verification failure.** Check the network advice and any HTTP or WinHTTP code. If a file differs from the signed release, wait a moment and retry. The viewer discards the rejected download.

**Copy details** places the installed version, available version if known, error and recovery steps on the clipboard. It omits local paths, account names, addresses and the activity log. Nothing is sent to support automatically.

To install an update by hand, close the viewer and replace it with the [latest executable](../dist/SlateVNCViewer.exe) after checking its [SHA-256 checksum](../dist/SHA256SUMS). Keep the name `SlateVNCViewer.exe`. Your saved connections stay.

## Encryption

| Setting | Behavior |
| --- | --- |
| Automatic | Uses encryption if the server offers it and shows **Not encrypted** otherwise |
| Required | Refuses to connect without encryption |
| Off | Uses encryption only if the server allows nothing else |

The viewer prefers types in which the server proves who it is. The order is X.509 with TLS 1.2 or 1.3, then anonymous TLS, then RSA-AES. **RA2ne** encrypts the login but not the session, so the viewer counts it as not encrypted.

- **Trust.** The viewer remembers the SHA-256 value of the server's public key after you confirm it. If a server shows another key later, a warning appears and no password is sent until you decide. A certificate that Windows trusts for the host name is accepted and remembered without a question.
- **Known servers.** A warning also appears before anything is sent if a server encrypted its last connection and now does not, or if it showed its key before and now does not. If you connect anyway, the viewer forgets the key and treats the server as a new one.
- **Anonymous TLS** hides the traffic from listeners. It cannot prove who the server is, because there is no key to check.
- **Classic VNC passwords** use at most eight characters. This is a limit of the protocol. Mac and UltraVNC logins encrypt the password with short keys that the protocol sets. Use them inside a VPN or an SSH tunnel.

On the first connection, **Automatic** cannot tell whether someone on the way hides that the server offers encryption. Choose **Required** if you know that it does. With **Off**, there are no warnings about missing encryption.

### SSH gateway

The viewer starts `ssh.exe` from `System32\OpenSSH` with a forwarded port that only listens on this PC. For a Windows account, the user name can have a domain and spaces, as in `corp\alice@gateway`. Your `~\.ssh\config`, keys and known hosts apply. Questions from SSH appear in a window of the viewer, which passes the answer on and does not keep it. SSH ends together with the session, even if the viewer crashes.

## Waiting for a server

Click **Listen**, the antenna in the title bar, if the other side has to start the connection, for example behind a router. The viewer then accepts connections on port 5500, which the middle of the title bar shows. Use `--listen PORT` for another port. Windows may ask whether to let the viewer through the firewall. Every incoming connection opens a window and goes through the same key and password questions. Click **Listen** again to stop.

## Keyboard

Each key is sent as a symbol in your keyboard layout. If the server supports it, the viewer adds the position of the key, so games and other layouts work. AltGr and dead keys work as they do in Windows. Input methods of this PC, such as the Japanese one, are off in a session, because the remote computer has its own. The viewer releases all keys when it loses the focus.

| Keys | Action |
| --- | --- |
| Ctrl+Alt+Enter | Full screen on or off |
| Ctrl+Alt+End | Send Ctrl+Alt+Del |
| Ctrl+Alt+Shift+K | Menu with more keys |
| Ctrl+Alt+Shift+V | View only on or off |
| Ctrl+Alt+Shift+S | Save a picture |
| Ctrl+Alt+Shift+R | Refresh the picture |
| Ctrl+Alt+Shift+I | Connection details |
| Ctrl+Alt+Shift+M | Minimize |
| Ctrl+Alt+Shift+D | Disconnect |

On a keyboard with AltGr, a character that AltGr types always goes to the server, such as Ś on a Polish one. Press the left Ctrl and Alt keys for the shortcut with that letter.

Windows keeps Ctrl+Alt+Del and Win+L for itself. No program can send those from the keyboard.

## Picture

**Automatic** quality starts with full-color Tight and good JPEG quality for photos and videos. Text and flat areas stay exact. If the measured bandwidth falls below 16, 3 or 1 Mbit/s, it lowers the JPEG quality and compresses more, and goes back once there is clearly more room. **High**, **Medium** and **Low** stay at one level. **Lossless** never asks for JPEG.

65,536 and 256 colors reduce traffic further. Changing the number of colors reconnects, because servers may still send pictures in the old format.

At 100 %, every remote pixel is one pixel on your display. Smaller sizes average pixels, and larger ones keep edges sharp. The viewer stops asking for updates while its window is minimized.

## Protocol coverage

| Area | Support |
| --- | --- |
| Versions | RFB 3.3, 3.7 and 3.8, and the version numbers of old Mac and UltraVNC servers |
| Logins | None, VNC Authentication, VeNCrypt (Plain, TLSNone, TLSVnc, TLSPlain, X509None, X509Vnc, X509Plain), TLS (type 18), RSA-AES (RA2, RA2ne and their 256-bit variants), TightVNC without tunnels, Apple Remote Desktop (type 30) and UltraVNC MS-Logon II |
| Encodings | Tight with JPEG, ZRLE, TRLE, Zlib, Hextile, CoRRE, RRE, CopyRect and Raw |
| Pixel formats | 32, 16 and 8 bits per pixel |
| Updates | Incremental and full, ContinuousUpdates, Fence and LastRect |
| Pointer | Cursor, Cursor with alpha, X cursor and VMware cursor, and PointerPos |
| Size | DesktopSize and ExtendedDesktopSize, including requests to change it |
| Input | Keysyms, Unicode keysyms, QEMU key codes, LED state, vertical and horizontal wheel, and extra mouse buttons |
| Text | Latin-1 clipboard and the extended clipboard with Unicode. Messages of more than 1 MB are not sent, because common servers would end the session. Text of more than 16 MB from a server is skipped |
| Other | Bell, desktop name and xvp power control |

Not included: file transfer, audio, clipboard images, H.264 and TightPNG, tunnels, SASL and MSLogon I, and WebSocket gateways. The screen may have up to 32,767 pixels on each side. When the graphics card draws, its own limit applies, which usually is 16,384.

Everything from the server is checked before use. A message that breaks the protocol ends the connection with an explanation.
