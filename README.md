# <img src="assets/slate.svg" width="36" alt=""> Slate VNC Viewer

**See and use another computer with as little delay as possible.** Slate VNC Viewer is a portable VNC client for Windows 10 and 11 (x64). It belongs to [Slate VNC](https://github.com/JPITSG/SlateVNC), the server, and speaks the standard protocol, so it also works with TigerVNC, TightVNC, x11vnc and [other servers](#compatibility). It is a single executable without an installer or administrator privileges, free under the [MIT License](LICENSE).

**[Download SlateVNCViewer.exe](https://github.com/JPITSG/SlateVNCViewer/raw/refs/heads/main/dist/SlateVNCViewer.exe)** · [Current version](dist/VERSION) · [Previous builds](dist/) · [SHA-256 checksums](dist/SHA256SUMS)

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/dark.png">
  <img src="docs/light.png" alt="Slate VNC Viewer with three saved connections, the settings of the selected one and the activity log">
</picture>

[Light theme](docs/light.png) · [Dark theme](docs/dark.png) · [Session](docs/connected.png) · [Question about a new server](docs/trust.png)

## Quick start

1. Run `SlateVNCViewer.exe` and enter the address of the server. `host` uses port 5900, `host:1` means display 1 (port 5901), and `host:5901` or `host::5901` names the port itself. The executable is not code-signed, so Windows may ask before it starts the first time.
2. Click **Connect**. This also saves the connection in the list, where a double-click opens it next time. The last used one is on top until you drag connections into your own order.
3. If the connection is encrypted, compare the key with the one that the server shows, then choose **Trust and connect**. Slate VNC, the server, lists it in **Activity** as `pin-sha256`.
4. Enter the password. It is only kept if you tick **Remember on this PC**.

> [!WARNING]
> Classic VNC sends the screen, your input and the clipboard without encryption. The viewer encrypts whenever the server can and shows **Not encrypted** if it cannot. Set **Encryption** to **Required** to refuse such a connection, or use a VPN or an [SSH gateway](#encryption-and-trust).

## In a session

![An encrypted session with a code editor and a chart on the remote desktop](docs/connected.png)

The title bar shows the encryption, the round trip, updates per second and bandwidth, next to the menus for keys, view, picture and screenshots. All pictures here show sample connections and a sample desktop, captured under Wine at 200 % scaling.

| Task | What to do |
| --- | --- |
| Use the full screen | Click the arrows or press **Ctrl+Alt+Enter**. Move the pointer to the top edge for the controls. **Use every display** spans all your monitors. |
| Send special keys | Open the keyboard menu for Ctrl+Alt+Del, Alt+Tab, the Windows key and others, or press **Ctrl+Alt+End** for Ctrl+Alt+Del. In full screen, Alt+Tab and the Windows key go to the server. **Always send Alt+Tab** does that in a window too. |
| Change the size | Fit the picture to the window or choose 50 % to 200 %. **Resize the remote screen with the window** asks the server to change its resolution instead. Move the pointer to an edge to see more of a large picture. |
| Save bandwidth | Choose the quality, the number of colors and the encoding in the picture menu. **Automatic** measures the connection and adapts. **Lossless** shows every pixel exactly. |
| Copy and paste | Text travels both ways. For a sign-in screen without a clipboard, choose **Type the text on the clipboard**. |
| Take a picture | Save the remote screen as a PNG file in `Pictures\Slate VNC` or copy it. |
| Only watch | Choose **View only** or press **Ctrl+Alt+Shift+V**. The pointer of the other side stays visible. |
| Restart the remote PC | If the server allows it, the keyboard menu offers to shut down, restart or reset it. |
| Judge the connection | Click the **i** in the title bar for the encoding, the encryption and the time from the network to the display. |

If the connection is lost, the viewer connects again by itself. Every session has its own window and network thread, so one slow server does not hold up another. Press **F1** in the main window for all keyboard shortcuts.

## Encryption and trust

<img src="docs/trust.png" width="640" alt="The question whether this is the right server, with its key, and the buttons Cancel and Trust and connect">

**Automatic** picks the best protection that the server offers: TLS through VeNCrypt or RSA-AES. The first time, you confirm the server's key. The viewer remembers it and warns you if it ever changes, or if the server suddenly stops encrypting. Certificates that Windows already trusts for that host name need no question.

Fill in **SSH gateway** as `user@host` or `user@host:port` to reach a server through SSH. This uses the OpenSSH client of Windows with your keys and configuration, and asks for passwords in its own window. The gateway opens the connection, so `localhost` in **Address** means the gateway itself.

## App updates

Click the version number in the title bar to open **App updates** and compare your version with the latest signed build on GitHub. By default, the viewer checks when the main window opens and every hour while it stays open. It downloads an update in the background and offers it once no session is open. Installation always requires your approval.

- **Install and restart** replaces the executable and opens the main window again with your saved connections and settings. If the viewer was waiting for servers, it does so again. Select **Reopen App updates after restart** to see the result. The viewer remembers this choice.
- **Ignore this version** skips automatic offers for that version. A manual check still offers it and can **Reinstall and restart** the current version. The viewer refuses downgrades.
- **Stop check** cancels a download. You can also click the red progress that replaces the version number in the title bar. Clear **Check automatically at startup and every hour** for manual checks only.
- **Check installation** checks the running copy without installing anything. If a check fails, the dialog explains why and shows **What to do**. Use **Copy details** to share the versions and the explanation. If an automatic check fails, the version number changes to **Check failed**. Click it to see the reason.

Sessions come first. The viewer never checks by itself while one is open, and stops a download of its own when you connect.

Keep the filename `SlateVNCViewer.exe` and launch it normally. The viewer updates under your account when you can safely replace the file. Only `Program Files\SlateVNCViewer` installations can request Windows administrator approval. See [update verification and recovery](docs/reference.md#update-verification-and-recovery). Versions before 1.0.79 cannot update themselves. [Download](https://github.com/JPITSG/SlateVNCViewer/raw/refs/heads/main/dist/SlateVNCViewer.exe) a newer one once to replace them.

## Low latency

- Input leaves right away from the thread that receives it, and never waits for a picture.
- The network thread decodes, uploads and presents by itself with Direct3D 11. It does not wait for the user interface or the vertical blank. If there is no usable graphics card, it draws with GDI and scales the picture itself. When the graphics card restarts, for example for a new driver, the picture comes back from the copy in memory.
- Where the server supports it, updates arrive without a request for each. Otherwise, the viewer asks for the next update before it decodes the current one. Over a long line, it keeps several requests on the way, so the picture stays about as smooth as nearby.
- Large rectangles are decoded while they arrive, and several at once on up to eight threads. Finished parts move to the graphics card while the rest is still on its way. Updates that take longer than 60 ms appear piece by piece.
- The local pointer follows your hand immediately, with the shape that the server sends.

See [what was measured](docs/testing.md#measurements).

## Compatibility

The viewer supports protocol versions 3.3, 3.7 and 3.8 with Tight, ZRLE, TRLE, Zlib, Hextile, CoRRE, RRE, CopyRect and Raw. It signs in with VNC passwords, TLS and X.509 (VeNCrypt), RSA-AES, TightVNC logins, Mac accounts and Windows accounts of UltraVNC. It opens `.vnc` files and `vnc://` addresses and [waits for servers](docs/reference.md#waiting-for-a-server) that connect to it.

It was tested against TigerVNC, TightVNC, RealVNC 4, x11vnc and Slate VNC on Linux and Wine. Mac and UltraVNC logins were only tested against a simulated server. The [testing notes](docs/testing.md) list the versions and what is still unchecked on real Windows PCs.

File transfer, audio, H.264 and the cloud services and account logins of RealVNC are not included. A current RealVNC server has to use **VNC password** authentication and an encryption setting that permits other viewers, such as **Prefer off**.

## Command line

```text
SlateVNCViewer.exe [address | file.vnc] [options]

--connection NAME       Open a saved connection
--view-only             Only watch
--full-screen           Start in full screen
--exclusive             Disconnect other viewers
--user NAME             Sign in with this name
--gateway USER@HOST     Connect through an SSH server
--encryption MODE       automatic, required or off
--quality LEVEL         automatic, lossless, high, medium or low
--listen [PORT]         Wait for servers that connect to this PC
```

Together with a saved connection, the other options apply to that session only. There is no option for a password, because other programs can read command lines.

## Build from source

Use Linux with CMake 3.24 or newer, Ninja and a C++20-capable x86-64 MinGW-w64 POSIX toolchain on your `PATH`. The first build downloads LibreSSL, libjpeg-turbo and zlib-ng and checks their pinned SHA-256 hashes.

Run this command from the repository root.

```sh
cmake -P build.cmake
```

The build reads [VERSION](VERSION) and writes `dist/SlateVNCViewer.exe`. It keeps the two preceding releases as `SlateVNCViewer-<version>.exe` and refreshes `dist/VERSION` and `dist/SHA256SUMS`. The build files also have settings for Visual Studio 2022, but that build has not been tried yet.

The [reference](docs/reference.md) covers storage, security and the protocol. The [testing notes](docs/testing.md) explain the tests.

## License

Slate VNC Viewer is available under the [MIT License](LICENSE). You may use, change and share it, also commercially, as long as you keep the copyright and license notice. The executable embeds the project license and the notices for LibreSSL, libjpeg-turbo, zlib-ng and the bundled [Inter](assets/fonts/Inter-OFL.txt) and [Cascadia Code](assets/fonts/CascadiaCode-OFL.txt) font subsets. It also includes the [winpthreads notices](licenses/winpthreads.txt) and the [notice for K1 Max Manager](licenses/k1-max-manager.txt), from which the updater was adapted.
