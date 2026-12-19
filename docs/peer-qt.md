# Peer Workspace in C++ and Qt 6

`peer_qt` is a native Qt Widgets app. It lets you connect to peers, chat, pick a local file to share, and download files from the group catalog.

## Build and run

On Linux, install the Qt 6 development libraries for **Widgets** and **Network** alongside the project's CMake, C++ and OpenSSL requirements. On Debian and Ubuntu those Qt libraries are in `qt6-base-dev`. Qt Creator is optional and can be installed separately as `qtcreator`.

Run these commands from the repository root.

```bash
cmake -S . -B build -DBUILD_PEER_QT=ON
cmake --build build --target peer_qt --parallel
./build/apps/peer/peer_qt
```

`BUILD_PEER_QT` makes Qt an explicit build dependency for the desktop target. The ordinary CMake build can still be configured with the option off for command-line use and CI.

Once it is built, reopen it from a graphical desktop by running `./build/apps/peer/peer_qt` from the repository root. Click **Quick Guide** in the window header or press **F1** to follow the steps inside the app.

The white-and-blue workspace places Connection beside the tabs in a wide window and above the tabs in a narrow window. Drag the divider to give either panel more room. The connection panel scrolls when space is limited.

## Open in Qt Creator

1. Choose **File → Open File or Project** and open the repository's top-level `CMakeLists.txt`.
2. Select a **Desktop Qt 6** kit. In the initial CMake configuration, add `BUILD_PEER_QT:BOOL=ON`. For an existing configuration, set it in **Projects → Build → CMake** and apply the setting.
3. Choose `peer_qt` in the run configuration, then click **Run**. CMake builds the `peer` executable alongside it.

The widgets are defined in C++ in [`apps/peer/peer_qt.cpp`](../apps/peer/peer_qt.cpp). That is the file to open in Creator when you want to change the layout or a button.

## Connect two laptops on the same Wi-Fi

1. Open the Qt app on the first laptop. Leave **Join address** empty and click **Start peer**. The app chooses a free UDP port and a separate data folder.
2. In **Your join address**, select an address for the Wi-Fi interface and click **Copy**. Paste the address into the second laptop's **Join address** field and click **Start peer**. For two app instances on a single computer, select **This computer only** instead.
3. Confirm the other peer appears under **Online peers**. Enter a chat message to check the connection.

| What you want to do | Where to do it |
| --- | --- |
| Chat with the group | Open **Chat**, type a message, and press Enter or click **Send**. |
| Share a file | Open **Files**, click **Share file**, and pick a file from your computer. |
| Download a file | Select the file's row and click **Download selected**. Find the saved path in **Activity** or use the download directory shown under the file list. |
| Leave the group | Click **Leave**. You can use **Start peer** again without reopening the app. |
| Pick a port or folder | Open **Advanced settings** before starting. Automatic folders are created under the operating system's Qt app-data location. |
| Revise the C++ headers and byte counts | Open **Header Reference**. **Wire layout** lists all 15 fields, their offsets, and sizes. Change **Payload bytes** to calculate the encoded datagram size. **Functions and types** explains the packet codec, integer helpers, transport, peer directory, and chat functions. |

The [protocol specification](protocol.md#3-header-48-bytes) is the full reference for the 48-byte wire header. For example, the five-byte text `hello` makes a 53-byte application datagram before the operating system adds its UDP and IP headers.

## If something goes wrong

| What you see | What to check |
| --- | --- |
| `Could not find a package configuration file provided by Qt6` | Install the Qt 6 development packages and rerun the build commands. In Qt Creator, check that the selected kit uses Qt 6. |
| The `peer_qt` executable is missing | Configure with `-DBUILD_PEER_QT=ON` and build the `peer_qt` target. |
| The window cannot connect to a display | Launch it from a terminal in your graphical Linux session. |
| **Online peers** is empty | Check that the host is online, you copied the host's Wi-Fi join address, and both devices can reach its UDP port. On a guest Wi-Fi network, access between devices may be blocked. |
| A file or transfer is missing | Click **Refresh** in **Files**, then check **Activity** for connection or transfer messages. |

## How it works

- **Qt Widgets** draws the window and handles clicks, keyboard input, file selection and the clipboard.
- **`QProcess`** runs the built C++ `peer` executable next to `peer_qt`. The window sends the same commands that the terminal accepts, such as `/share`, `/files`, `/get`, and `/leave`.
- **The C++ peer** handles the actual UDP network, chat, catalog and file transfers. The window reads its output and updates the relevant view. Qt's event loop keeps the window responsive while the peer runs.
