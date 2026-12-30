# Validation

## Automated tests

Install Python 3 and PyCryptodome in the environment that CMake will discover. The tests run on Linux and only use loopback connections, made-up passwords and generated pictures.

```sh
python3 -m pip install pycryptodome pefile
cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Release
cmake --build build/linux --parallel
ctest --test-dir build/linux --output-on-failure
```

- **unit** covers pixel formats, scaling without a graphics card, damage tracking, addresses, `.vnc` files, keysyms, connection errors and the cryptographic building blocks with published vectors. It simulates servers at the end of long and busy lines to check when the viewer asks for updates, and a server that stops reading. It decodes random overlapping pictures in every encoding, in full, 16-bit and 8-bit color, on one and several threads, and compares every pixel after each update. Pass a number to `slate_tests` to repeat this with that many different sets. It also feeds damaged data to the decoders, which must end with an error.
- **wire** runs `slate_probe`, the viewer without its window, against a small server written in Python. It covers the three protocol versions, simulated Mac, UltraVNC, TightVNC and RSA-AES logins, wrong passwords, refusals, required encryption, pixel formats, resizing, pointer shapes, keys with and without scan codes, lock keys, buttons, changes of quality, power control, both clipboards, fences, continuous updates and pausing while the window is minimized. It also checks that the viewer asks for the next update before it decodes the current one, asks ahead over a long line, and shows a slow update piece by piece. Servers that misbehave must not crash or block it, for example with a login that never ends, a text that is too long, empty rectangles, rectangles outside the screen or ones that take very long to draw.

The wire test also shows that encryption works. Its server speaks TLS 1.3, TLS 1.2 with and without a certificate, and RSA-AES. It keeps every byte of a session and searches them for the password, a pressed key, both clipboards and the picture. The same search finds all of them in a session without encryption and none in an encrypted one. Further checks make sure that the viewer shows the right key, that refusing a key ends the connection before the name and password are sent, and that a session ends as soon as one byte was changed on the way. If someone replaces the RSA keys or damages the start of TLS, no password is sent either. On Linux, the probe also searches all memory that it frees for the password, which must not be there any more.

**unit** and **wire** of 1.0.74 also ran without findings under AddressSanitizer with UndefinedBehaviorSanitizer and under ThreadSanitizer.

A fuzzer, which is not part of the repository, plays millions of different servers against the viewer without its window, under AddressSanitizer and UndefinedBehaviorSanitizer. It invents, changes, mixes and cuts off sessions, and keeps those that reach new code. It found two errors, which are fixed since 1.0.28 and 1.0.30. The last 1.9 million sessions, with the code of 1.0.51 and 1.0.61, had no findings.

**distribution** checks that `dist` keeps the newest build and the two before it, with matching checksums.

**updates** needs Windows or Wine. It checks the published executable with the same verification code as the app. It tests changed signatures, truncation, corrupted images, version mismatches, ignored releases, reinstall and downgrade decisions, and malformed helper arguments. It also covers synthetic Program Files permissions with the current account's token, and a distinct explanation for every failure. When run as administrator, it starts a second copy of itself with the token and launch code used to reopen the viewer after approval. Wine accepts launches that Windows refuses, so run it on Windows, too. It builds without the rest of the app:

```sh
cmake -S updater -B build/updater
cmake --build build/updater --config Release
ctest --test-dir build/updater -C Release --verbose
```

The GitHub workflow runs **unit**, **distribution** and **wire** on Linux and **updates** on Windows, and checks the signature of the published executable. It does not build the Windows application.

## Publishing updates

Use the signed build only on the release machine. The signing key lives outside the repository in `~/.config/slatevncviewer/release-signing.pem` with owner-only permissions. Keep a private backup. Existing installations trust the matching [public key](../updater/public_key.hpp).

1. Update `VERSION`, then build with `cmake -DRELEASE=ON -P build.cmake`. The release step requires Python 3, PyCryptodome and pefile. It checks the Windows executable and signs its version, length and SHA-256 digest.
2. Verify the pair with `python3 tools/release.py` and run the tests above. A normal build can change `dist/SlateVNCViewer.exe` without regenerating the ticket. Run the signed build last.
3. Commit the source, version, `dist/` changes and `updater/slate.ticket` together. Pushing that commit to `main` publishes the update.

## Other servers

`tests/interop.py` starts real servers, changes their screens and compares what the viewer decoded with what the server shows. Unpack the server packages into one folder each and pass their parent folder.

```sh
python3 tests/interop.py build/linux/slate_probe SERVERS [tiger] [tight] [real4] [x11vnc]
```

| Server | Checked in 1.0.74 |
| --- | --- |
| TigerVNC 1.13.1 | Tight, ZRLE, Hextile, RRE and Raw without a differing pixel. JPEG, 65,536 and 256 colors within the expected loss. No password, TLSVnc, TLSNone, X509Vnc, X509None, RA2, RA2_256, RA2ne and RA2ne_256 |
| TightVNC 1.3.9 | Tight, Zlib, Hextile, CoRRE, RRE and Raw without a differing pixel. JPEG within the expected loss. VNC password |
| RealVNC 4.1.1 | ZRLE, Hextile, RRE and Raw without a differing pixel. VNC password |
| x11vnc 0.9.13 | Tight, ZRLE, Zlib, Hextile and Raw without a differing pixel. VNC password, X509Vnc, TLSVnc and the older TLS login without VeNCrypt |
| Slate VNC 1.0.40 | The server's own test fixture on Linux: Tight, ZRLE, Zlib, Hextile and Raw without a differing pixel, both open and with X509Vnc, 16-bit color, resizing up to 3840 × 2160, input and clipboard |

The older servers send parts of a picture as Raw when RRE would be larger. These tests also confirmed that the preferred encoding was used in all other cases.

## Windows application

Every version so far ran under Wine 64-bit on a virtual display, at 100 % and 200 % scaling, against TigerVNC 1.13.1, the Slate VNC fixture and small servers written in Python. These were checked in the window, and again after changes that could affect them:

- Saving, finding, importing, dropping and deleting connections, also by keyboard, double clicks, the command line, both themes, help and the activity log
- Dragging connections in a test build of 1.0.81: up, down, within a search, beyond the ends of the list and outside the window, with the wheel, canceled, and with unsaved text in the fields. The order after a restart, with new connections, and back to the last used one first
- Questions about new and changed keys, certificates that Windows trusts, a server that stops encrypting, wrong, corrected and remembered passwords, and reconnecting
- Keys with modifiers, Ctrl+Alt+Del, Alt+Tab, AltGr, text from programs that type, mouse buttons and positions as the remote side received them, also while a server floods the viewer with messages
- Keys that are down when the window loses the keyboard, and their release at the server
- Text clipboard in both directions, also while another program keeps it open, which side wins after a change on both, typing the clipboard, and saved and copied pictures
- Scaling from 50 % to 200 %, moving at the edges, full screen, fewer colors, resizing the remote screen, and screens from 0 × 0 to 20,000 × 12,000 pixels
- View only with the pointer of the server, pointer shapes, minimizing, power control, what a server refuses, and servers that connect to the viewer
- Closing a session at any moment, also while a server keeps the viewer as busy as it can, and another start while the app closes or does not answer
- An SSH gateway with a stand-in for `ssh.exe` that asks for the host key and a password, and the user names that reach it
- Updates in a test build of 1.0.79 with a key of its own and a small server in place of GitHub: automatic and manual checks, percentages, stopping, ignoring, reinstalling, older releases, missing, changed, shortened and overlong files, a silent network, both the portable and the Program Files route, and the way back from a version that ends or hangs at its first start. Sessions that block, stop or delay an update, waiting for servers before and after one, and another start during one
- The title bar during automatic update checks in a test build of 1.0.82, at 100 % and at 200 %, while waiting for servers and after a failed check: nothing outside the button with the version changes, and its icon stays in place. Also with open sessions and in the smallest window
- The explanations of the icons in the main window under the pointer and with the Tab key
- The status dots in a test build of 1.0.83, at 100, 125, 150, 175 and 200 %: each one is centered on the capital letters beside it. Wine draws circles half a pixel or a whole pixel too low, which a separate program measured and the comparison takes into account
- Direct3D and GDI drawing, and changing between them in a session after a simulated failure of the graphics card. At 100 % and lossless quality, the window matched the remote screen in every pixel with both, also in a test build that applies a rule of Windows which Wine does not have: a device context ends with the thread that made it. With GDI, parts that were drawn alone matched the whole window drawn again in every pixel, from 33 % to 300 %, also where the remote pointer moved and changed

Another test, which is not part of the repository, clicks, types and drags at random in the main window and in sessions. It runs in a copy of its own, without the user's files and without a network, against small servers that change their screens, refuse or stay silent. It looks for crashes and for windows that no longer answer. The main window of 1.0.52 crashed after 325 actions, which is fixed since 1.0.53. The 58,000 actions with 1.0.61, 43,000 with 1.0.71 and 135,000 with 1.0.74 found nothing else in the viewer. Two of the last twelve runs got stuck. The stacks of the second show an endless loop in the old X11 library below Wine, which Windows does not have.

## Measurements

`slate_bench` asks a server for its whole screen again and again. **Picture** is the median time from asking until the last pixel is decoded, including the work of the server. **Slowest** is the longest of 40 rounds. **Viewer** is the part from the first byte of an update to its last pixel.

```sh
cmake --build build/linux --target slate_bench
build/linux/slate_bench ADDRESS password=TEXT
```

These numbers come from version 1.0.51 and TigerVNC 1.13.1 with a 1600 × 1000 desktop, encrypted with TLS 1.3 on loopback. They are the medians of seven runs. The Linux PC had other work to do at the same time, so treat them as a rough guide. The server sets the pace here: version 1.0.1 took the same time in alternating runs, although its decoder is slower.

| Encoding | Picture | Slowest | Viewer | Size |
| --- | ---: | ---: | ---: | ---: |
| Tight with JPEG | 10.5 ms | 14.1 ms | 3.5 ms | 385 KB |
| Tight, lossless | 18.0 ms | 21.5 ms | 5.2 ms | 233 KB |
| ZRLE | 34.9 ms | 41.1 ms | 10.7 ms | 168 KB |
| Zlib | 17.5 ms | 20.7 ms | 5.0 ms | 233 KB |
| Hextile | 9.4 ms | 11.8 ms | 3.3 ms | 547 KB |
| Raw | 10.2 ms | 12.4 ms | 4.8 ms | 6,415 KB |

A typed letter took 0.02 ms in the viewer in the same setup. These numbers do not include the display. **Connection details** in a session shows the time up to handing the picture to Windows.

Over a long line, waiting matters more than decoding. For the next table, the screens of three servers showed a clock, and a small relay delayed the connection. **Age** is the median time from a change on the server's screen until the viewer had it. It includes half the round trip and the time for which the server collects changes. Version 1.0.1 still sent one request at a time.

| Server, round trip | Age in 1.0.1 | Age in 1.0.51 | Pictures a second |
| --- | ---: | ---: | ---: |
| TightVNC 1.3.9, 50 ms | 59 ms | 43 ms | 20, now 52 |
| TightVNC 1.3.9, 100 ms | 110 ms | 70 ms | 10, now 48 |
| RealVNC 4.1.1, 100 ms | 110 ms | 71 ms | 10, now 46 |
| x11vnc 0.9.13, 100 ms | 126 ms | 83 ms | 9, now 43 |

Servers with continuous updates, such as TigerVNC and Slate VNC, do not wait for requests in either version.

Many servers send the whole screen as a single rectangle, which the viewer decodes on the way. At 1 Gbit/s, a busy 3840 × 2160 desktop was complete after 24 ms with ZRLE (2.8 MB) and 28 ms with Zlib (3.4 MB). Version 1.0.1 needed 41 ms and 49 ms.

Under Wine on loopback, a pressed key reached the server after 0.5 ms. While the server sent 50,000 to 440,000 small messages a second, it usually took 1 to 3 ms.

Without a graphics card, a small change to a 2560 × 1440 desktop that was fitted into the window took 0.5 ms of processor time under Wine, and drawing the whole window 6.5 ms.

## Remaining checks on Windows PCs

No real Windows PC was available so far. These are the main things to look at first:

- Delay and tearing on real displays, with high refresh rates, variable refresh rates and several graphics cards
- Virtual machines, Remote Desktop sessions and other PCs without a usable graphics card, where GDI draws
- Full screen across several monitors with different scaling
- A taskbar that hides itself, next to a maximized window
- The low-level keyboard hook, layouts with AltGr and dead keys
- The real OpenSSH client and Windows Firewall questions in Listen mode
- Current Mac, UltraVNC and RealVNC servers
- An update from start to finish, with the approval in Windows for a copy in Program Files, and the message after an update that failed
- A build with Visual Studio
