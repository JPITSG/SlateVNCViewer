# Validation

## Automated tests

Install Python 3 and PyCryptodome in the environment that CMake will discover. The tests run on Linux and only use loopback connections, made-up passwords and generated pictures.

```sh
python3 -m pip install pycryptodome
cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Release
cmake --build build/linux --parallel
ctest --test-dir build/linux --output-on-failure
```

- **unit** covers pixel formats, damage tracking, addresses, `.vnc` files, keysyms and the cryptographic building blocks with published vectors. It simulates servers at the end of long and busy lines to check when the viewer asks for updates. It decodes random overlapping pictures in every encoding on one and several threads and compares every pixel after each update. Pass a number to `slate_tests` to repeat this with that many different sets. It also feeds damaged data to the decoders, which must end with an error.
- **wire** runs `slate_probe`, the viewer without its window, against a small server written in Python. It covers the three protocol versions, simulated Mac, UltraVNC, TightVNC and RSA-AES logins, wrong passwords, refusals, required encryption, pixel formats, resizing, pointer shapes, keys, buttons, both clipboards, fences, continuous updates and pausing while the window is minimized. It also checks that the viewer asks for the next update before it decodes the current one, asks ahead over a long line, and shows a slow update piece by piece.

The wire test also shows that encryption works. Its server speaks TLS 1.3, TLS 1.2 with and without a certificate, and RSA-AES. It keeps every byte of a session and searches them for the password, a pressed key, both clipboards and the picture. The same search finds all of them in a session without encryption and none in an encrypted one. Further checks make sure that the viewer shows the right key, that refusing a key ends the connection before the name and password are sent, and that a session ends as soon as one byte was changed on the way. On Linux, the probe also searches all memory that it frees for the password, which must not be there any more.

Both also ran without findings under AddressSanitizer with UndefinedBehaviorSanitizer and under ThreadSanitizer.

The GitHub workflow runs both on Linux. It does not build the Windows application.

## Other servers

`tests/interop.py` starts real servers, changes their screens and compares what the viewer decoded with what the server shows. Unpack the server packages into one folder each and pass their parent folder.

```sh
python3 tests/interop.py build/linux/slate_probe SERVERS [tiger] [tight] [real4] [x11vnc]
```

| Server | Checked in 1.0.0 |
| --- | --- |
| TigerVNC 1.13.1 | Tight, ZRLE, Hextile, RRE and Raw without a differing pixel. JPEG, 65,536 and 256 colors within the expected loss. No password, TLSVnc, TLSNone, X509Vnc, X509None, RA2, RA2_256, RA2ne and RA2ne_256 |
| TightVNC 1.3.9 | Tight, Zlib, Hextile, CoRRE, RRE and Raw without a differing pixel. JPEG within the expected loss. VNC password |
| RealVNC 4.1.1 | ZRLE, Hextile, RRE and Raw without a differing pixel. VNC password |
| x11vnc 0.9.13 | Tight, ZRLE, Zlib, Hextile and Raw without a differing pixel. VNC password, X509Vnc, TLSVnc and the older TLS login without VeNCrypt |
| Slate VNC 1.0.40 | The server's own test fixture on Linux: Tight, ZRLE, Zlib, Hextile and Raw without a differing pixel, 16-bit color, X509Vnc, resizing up to 3840 × 2160, input and clipboard |

The older servers send parts of a picture as Raw when RRE would be larger. These tests also confirmed that the preferred encoding was used in all other cases.

## Windows application

Version 1.0.0 ran under Wine 64-bit on a virtual display, at 100 % and 200 % scaling, against TigerVNC 1.13.1 and the Slate VNC fixture. These were checked by hand:

- Saving, finding, importing and deleting connections, both themes, help and the activity log
- Trust questions, wrong and corrected passwords, remembered passwords and reconnecting after the server stopped
- Keys with modifiers, Ctrl+Alt+Del, Alt+Tab, mouse buttons and positions as the remote side received them
- Text clipboard in both directions, typing the clipboard, and saved pictures
- Scaling from 50 % to 200 %, moving at the edges, full screen, fewer colors and resizing the remote screen
- View only with the pointer of the server, pointer shapes and a server that connects to the viewer
- An SSH gateway with a stand-in for `ssh.exe` that asks for the host key and a password
- Direct3D and GDI drawing. At 100 % and lossless quality, the window matched the remote screen in every pixel

## Measurements

`slate_bench` asks a server for its whole screen again and again. **Picture** is the median time from asking until the last pixel is decoded, including the work of the server. **Slowest** is the longest of 40 rounds. **Viewer** is the part from the first byte of an update to its last pixel.

```sh
cmake --build build/linux --target slate_bench
build/linux/slate_bench ADDRESS password=TEXT
```

These numbers come from TigerVNC 1.13.1 with a 1600 × 1000 desktop, encrypted with TLS 1.3 on loopback. The Linux PC had other work to do at the same time, so treat them as a rough guide.

| Encoding | Picture | Slowest | Viewer | Size |
| --- | ---: | ---: | ---: | ---: |
| Tight with JPEG | 8.3 ms | 12.2 ms | 2.9 ms | 389 KB |
| Tight, lossless | 13.0 ms | 16.4 ms | 3.9 ms | 231 KB |
| ZRLE | 25.8 ms | 29.5 ms | 8.4 ms | 167 KB |
| Zlib | 12.8 ms | 16.6 ms | 3.9 ms | 231 KB |
| Hextile | 6.8 ms | 9.5 ms | 2.5 ms | 551 KB |
| Raw | 9.7 ms | 12.6 ms | 4.2 ms | 6,415 KB |

Small changes such as typed text took about 0.1 ms in the viewer in the same setup. These numbers do not include the display. **Connection details** in a session shows the time up to handing the picture to Windows.

## Remaining checks on Windows PCs

No real Windows PC was available for 1.0.0. These are the main things to look at first:

- Delay and tearing on real displays, with high refresh rates, variable refresh rates and several graphics cards
- Full screen across several monitors with different scaling
- The low-level keyboard hook, AltGr layouts, dead keys and input methods
- The real OpenSSH client and Windows Firewall questions in Listen mode
- Current Mac, UltraVNC and RealVNC servers
- A build with Visual Studio
