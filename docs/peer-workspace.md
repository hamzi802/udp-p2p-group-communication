# Peer Workspace guide

Peer Workspace is a browser interface for the same C++ peer you can run from the terminal. Use it to connect to a group, chat, share a file, and download a peer's file.

## Build and open the workspace

From the repository root, run these commands on Linux. You need a C++17 compiler, CMake, OpenSSL development headers, Python 3.9 or newer, and a browser.

```bash
cmake -S . -B build
cmake --build build --parallel
python3 apps/peer/gui.py
```

The launcher prints a URL such as `http://127.0.0.1:39001`. Open the **exact URL it prints** if your browser does not open automatically. Use `--no-browser` to print the URL without trying to launch a tab. If your CMake build directory is different, pass `--peer-bin /path/to/build/apps/peer/peer`.

The white-and-blue layout places Connection above the workspace tabs in small browser windows so the chat and file controls fit the available width.

## Connect two peers from the GUI

Run `python3 apps/peer/gui.py` on each laptop. On a single computer, run the same command twice in separate terminals and use each launcher's browser URL. The GUI handles the UDP port and creates a separate data directory for each launcher.

1. On the first laptop, leave **Join a group** blank and click **Start peer**. Once it is online, **This peer’s join address** appears below the Start and Leave buttons.
2. For laptops on the same Wi-Fi, select the address marked with the first laptop's Wi-Fi interface. For example, it might be `192.168.1.25:42713`. For two peers on one computer, select **This computer only**. Click **Copy**.
3. Paste the copied address into **Join a group** on the second workspace. Click **Start peer** and check the **Online peers** list in either tab.

Open **Advanced settings** to supply a fixed port or reuse a particular data directory. A fixed port can help if you have a firewall rule for that port. The printed browser URL belongs to your own workspace, and the join address belongs to the peer others connect to over UDP.

## Chat, share, and download

| Action | In the workspace |
| --- | --- |
| Send a message | Open **Chat**, type in the composer, and press Enter or click **Send**. Other connected peers see the sender's ID. |
| Share a file | Open **Files** and click **Share file**. The workspace stages the selected file locally, then asks the C++ peer to share it. If the file is already on the machine running the launcher, **Share from a local path** lets the C++ peer read it directly. |
| View files | **Files** refreshes while the page is open. The **Chunks** column shows how many pieces are available and how many the file contains. Use **Refresh** to request the latest catalog immediately. |
| Download a file | Click **Download** on its catalog row. Watch **Activity** for the result and output path. The C++ peer writes the result to `downloads/` inside that peer's data directory. |
| Leave the group | Click **Leave** to send the peer's graceful exit command. Use Ctrl+C in the launcher terminal to stop the workspace and its peer process. Closing a browser tab leaves the peer running. |

If no peer appears, check that the seed is online, the bootstrap address points to its **UDP** port, and the two machines can reach that port on the LAN. If the web tab itself is unavailable, copy the exact loopback URL from the terminal and keep the launcher running. In a remote terminal session, use SSH port forwarding with the same local and remote web port, then open the URL the launcher printed. Use `--web-port` to choose a specific port for forwarding.

## How the code works

1. [`gui.py`](../apps/peer/gui.py) serves the workspace on `127.0.0.1`. The browser does the drawing, so this launcher needs no Tk or XWayland connection. The HTTP port is independent of the peer's UDP port.
2. **Start peer** launches the built `peer` executable as a subprocess. The launcher sends commands such as `/peers`, `/share`, `/files`, `/get`, and `/leave` to its standard input. It reads responses from standard output on a background thread.
3. The C++ peer runs discovery, chat, storage, and downloads. Its output gives the browser sender IDs, catalog entries, peers, and transfer results. The browser reads that state and updates the relevant view.
4. [`index.html`](../apps/peer/web/index.html) defines the controls, [`style.css`](../apps/peer/web/style.css) styles the layout, and [`app.js`](../apps/peer/web/app.js) connects the controls to the local launcher. Start here if you want to change the appearance or add a button.
