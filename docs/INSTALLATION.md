# Installation and usage

> TrinityX360 (named PS5X360Reloaded until v1.0.5) is an Xbox 360 emulator for the PS5, based on
> [PS5X360](https://github.com/BrinooTk/PS5X360) by BrinooTk and on
> [Xenia Canary](https://github.com/xenia-canary/xenia-canary). Its title id is `PPSA83600`, so its
> folder is `/data/homebrew/PPSA83600`; the official PS5X360 is `PPSA50011` and stays installed
> beside it.

## Visible log folder (development v0.4.2-preview)

Game-session files prefer `/data/homebrew/PPSA83600/logs`. Each filename includes
the game name, source key and session date. The file header includes title ID,
source path and emulator version. Every launch starts a separate file.

If the application mount refuses writes, logs remain in persistent sandbox
storage. Run `tools/Download PS5 logs.bat` on your computer while the title's
storage is mounted: it exports them to that same `logs` folder through FTP and
creates a shareable ZIP. Exported files remain browsable after closing the app.
Early startup logs are collected separately as sandbox-prefixed boot files.

## Requirements

- A PS5 with an already working homebrew environment. The development setup is firmware **13.60**, etaHEN, ShadowMountPlus and kstuff; other configurations are unverified.
- An FTP client on your computer and network access to your PS5. The development FTP service uses port **2121**; use your console's own address.
- Your own Xbox 360 game files. No games, BIOS or keys are provided.

## Install the release

1. Download the latest **PPSA83600.zip** from the [GitHub Releases page](https://github.com/grzegorz2047/TrinityX360/releases). GitHub's automatic “Source code” archives are not the installable build.
2. Extract the ZIP. You should see `PPSA83600`, containing the executable, assets, installation guide, release notes and license notices.
3. Connect your FTP client to your PS5's IP address and configured FTP port.
4. Copy the **entire** `PPSA83600` folder to `/data/homebrew/`. The final executable path must be `/data/homebrew/PPSA83600/eboot.bin`.
5. Allow ShadowMountPlus to register the title. Open **TrinityX360** from the PS5 home screen.

Keep `sce_module`, `sce_sys` and `assets` alongside `eboot.bin`. Copying only the executable is insufficient.

## Add games

Use a separate folder for every game inside:

```text
/data/homebrew/PPSA83600/assets/roms/
```

Examples:

```text
roms/Game One/default.xex
roms/Game One/...all extracted data files...
roms/Game Two/game.iso
roms/Game Three/...GOD or STFS header and matching data...
```

Supported library formats:

| Format | What to copy |
| --- | --- |
| Extracted game | `default.xex` and all companion folders/files |
| Disc image | The `.iso` file |
| GOD / STFS | The package header and its matching `.data` folder, when required |

Reopen the emulator, or press **Square → Refresh game list**.

### Multiple locations and external devices (development v0.3.0-preview)

Open **Settings → Game folders**. Press **Square** to browse for a location,
**Cross** to enter a folder, **Circle** to go up a level, and **Triangle** to
add the folder currently displayed. **Square** cancels the folder picker.
Select a configured location and press **Triangle** to remove it from the list.

The library merges all configured locations and avoids duplicate entries from
overlapping folders. Removing a location does not remove its game files.
Disconnected locations remain saved and show as unavailable; connect the device
and refresh the library. The application can only scan mounts it can access.
This feature does not mount or unlock a device by itself.

Default locations include `/app0/assets/roms`, `/data/xbox360`, and
`/mnt/usb0/xbox360`, `/mnt/usb1/xbox360`, `/mnt/ext0/xbox360`, `/mnt/ext1/xbox360`.
Only visible paths contribute games. There is no guarantee all of these mounts
are exposed by every console setup.

For manual configuration, `game_paths.txt` holds one absolute PS5 directory
per line under `/download0/xbox360ps5`. An optional `assets/game_paths.txt` can
seed a new installation. Saved configuration takes priority. Reopen the title
after editing the file outside the application.

### Games on a network share (SMB) (v1.0.9)

You can keep games on a PC or a NAS and play them over your home network (an
SMB share). They appear in the normal library next to your local games. The
share is only read: nothing on it is ever changed or deleted, and saves stay on
the console.

**Before you start**

- A payload loader (elfldr) must be running on the console. TrinityX360 uses it
  to start its built-in network helper the first time a share is used; there is
  nothing extra to install. This was tested with etaHEN; other setups are
  unverified. Without it, shares do not work, but local games still do.
- The server must allow **SMB 2 or SMB 3**. SMB 1 is not supported; on an older
  NAS, turn SMB 2/3 on in its settings. A Windows 11 PC has been tested on the
  console; NAS units have not been tested yet.
- The console and the server must be on the same network, and the PS5 must be
  able to reach the server on TCP port **445** (check the server's firewall).
  Port 445 is always used.
- Windows refuses guest access, so a Windows share needs a user and a password.

**Example: sharing a folder from a Windows PC**

1. Create a separate local Windows user just for the console, with a password.
2. Share the folder that holds your games and give that user **read-only** access.
3. Allow file sharing (TCP 445) from the PS5 in the Windows firewall.
4. Note the PC's IP address, for example `192.168.1.20`.

**Add a share**

Shares are added on the web settings page; the TV app has no form for typing
an address and password.

1. Start TrinityX360 and open the web settings page on a phone or a PC, from
   the address or QR code the app shows, as for the other web settings. The
   address is also shown in **Settings → Game folders**.
2. Open the **Network** tab (the last tab).
3. Fill in **Add a share**:

   | Field | What to enter |
   | --- | --- |
   | **Or paste an address: smb://server/share/folder** | Optional shortcut, for example `smb://192.168.1.20/Games/Xbox360` or `\\192.168.1.20\Games\Xbox360`. On **Save**, the server, share, folder and domain come from the address instead of the fields below, and so do a user and password if the address holds them. The address itself is not saved. |
   | **Name** | Your own name for the share, 1 to 32 characters (letters, digits, spaces, `-`, `_`, `.`). Each share needs a different name. If left empty when you paste an address, the share's name is used. |
   | **Server (IP address)** | The server's IP address, for example `192.168.1.20`. A host name also works, but the IP address is more reliable. |
   | **Share** | The share's name on the server, without slashes. |
   | **Folder in the share (optional)** | A folder inside the share that holds your games, for example `Games/Xbox360`. Leave empty to use the whole share. |
   | **User (empty: guest)** | The user name on the server. Leave empty only if the server allows guests (Windows does not). |
   | **Password** | That user's password. |
   | **Domain (optional)** | Usually empty. |
   | **Security** | **Automatic** fits most servers. Choose **Signing required** or **Encryption required** only if your server demands it (encryption needs SMB 3). |

4. Press **Save**. The page shows **Saved. The library is refreshed.** The
   share is added at the end of **Settings → Game folders** automatically (as
   `/smb/<Name>`, followed by the folder if you entered one) and the library
   is scanned again. If a game is running, this happens when you are back in
   the library.
5. On the share's card, press **Test connection**. A working share shows
   **Connected: N items in the folder (N ms)**. Any other result starts with
   **Not connected:**; see the table below.

You can add up to 16 shares.

**Change or remove a share**

- On the web page, press **Edit** on the share's card, change the fields and
  press **Save**. Leave **Password** empty to keep the saved password. To remove
  a saved password completely, remove the share and add it again.
- **Remove** on the web page asks for confirmation first. Its games leave the
  library; nothing is deleted on the share.

**On the TV**

In **Settings → Game folders**, a share's row shows its `/smb/...` folder. Select
it and press **Cross** (**Test connection**) to check it; the result appears
under the row and on the web page. **Triangle** (**Remove**) first shows a
warning; press **Triangle** again on the same row within 3 seconds to forget the
share, together with its saved address, user and password. Waiting or moving to
another row cancels. Nothing on the share is deleted. **Square** (**Add**) only browses local
folders; shares are added on the web page.

**What can be kept on a share**

| Format | On a share |
| --- | --- |
| Disc image (`.iso`) | Yes (tested on the console) |
| GOD / STFS game package | Yes (not tested on the console yet) |
| Extracted game (`default.xex`) | Yes (not tested on the console yet) |
| Title updates and DLC | No: keep them on the console's local storage |

- Games may sit up to 6 folder levels below the share folder you entered.
- Discs of an extracted multi-disc game are not grouped together on a share.
- New games copied to the share appear after **Settings → Refresh game list**.
- If the same game (same title and same file size) is both on the console and
  on a share, the library shows one tile and always starts the local copy. Two
  different formats (for example an ISO locally and a GOD package on the share)
  stay as two tiles.
- If the server is off or unreachable during a scan, its games are simply
  missing until the next refresh.

**Speed and network drops**

Measured with the PS5 and a Windows 11 laptop both on Wi-Fi: the network
delivered about 7-11 MiB/s while driving in a disc-image game; while the
game streamed a lot of data, single waits of 1-2 seconds happened. A wired
network has not been measured yet. If the server stops answering, the game
pauses and continues by itself when the connection comes back (a 10-second
Wi-Fi drop paused the game for about 12-18 seconds). If no answer arrives within about 20 seconds, the read fails and the
game may stop with an error or crash. There is no on-screen notice while the
game waits for the share; the wait is recorded in the log.

**Privacy**

The server, user, domain and password are stored only in
`/data/homebrew/PPSA83600/network-shares.txt`. The password is kept there in
plain text, because the console has no secure storage the app can use, so use
a separate account with read-only access. The web page never shows the
password again. Logs show only `/smb/<Name>/...` paths, and bug-report ZIPs,
saves ZIPs and web downloads do not include this file.

**Test results**

| Result after **Not connected:** | What to check |
| --- | --- |
| user name or password refused | The user and password. On Windows, use a real account (guests are refused) with read access to the share. |
| server not reachable | The IP address, that the server is on and awake, and that its firewall allows TCP 445 from the PS5. |
| share not found | **Share** must match the share's name on the server. |
| folder not found | **Folder in the share (optional)** must be an existing folder inside the share. |
| timed out | The server stopped answering; wake it up and test again. |
| the network helper could not start (is the payload loader, elfldr, running?) | Start your payload loader (for example etaHEN), then test again. |
| connection error | Any other problem: check the settings above and test again. |

A sleeping NAS can make the first test or scan fail: test again or refresh the
game list.

## Controls

| DualSense | Library | Xbox 360 gameplay input |
| --- | --- | --- |
| D-pad / stick | Select game or option | D-pad / stick |
| Cross | Launch / confirm | A |
| Circle | Close panel / back | B |
| Square | Settings | X |
| Triangle | Details and patches | Y |
| L1 / R1 | Library filters | LB / RB |
| OPTIONS | — | Start |
| Touchpad click | — | Emulator guide by default |

### In-game guide

Click the **touchpad** to open the guide. Use **L1 / R1** to switch pages.

- **Game:** resume, return to the library, send Xbox BACK, exit.
- **Settings:** FPS display, sound, image filter and touchpad behavior.

The guide reveals from the center of the screen and retracts when closed. The game keeps running behind it, but controller buttons are intercepted while the guide is open.

If you select **Touchpad click → Back button**, the touchpad sends Xbox BACK directly. Open the guide with **OPTIONS + touchpad** instead.

## VSync (development v0.4.0-preview)

Open **Settings → VSync** and use Cross, Left or Right to switch it on/off.
The default is **On**; the choice is saved. Closing the settings panel restarts
the emulator to apply a changed value before graphics initialization. Reverting
the value before closing cancels that restart.

This is Xenia's **emulated** vertical synchronization (`vsync`), not a promise
to disable PS5 display synchronization. Canary calculates part of its frame
pacing at startup, so the setting is not changed while a game is running.
Disabling it may affect gameplay timing and audio; it does not guarantee 60 FPS.
The applied value is recorded in each game log.

## Language

**Settings → Language** controls the interface and the language reported to the next game launched.

- **Automatic (console):** reads the PS5 system language.
- Interface translations: **English, Portuguese and Spanish**.
- Unsupported interface languages, or a failed system-language query, fall back to **English**.
- Manual choices are saved. Existing game-language preferences remain until a new selection is made.
- Games only show languages that are actually included in that game's version. Choosing a language does not add a translation to the game.

## Profiles and saves

The emulator creates a **Player** profile on first use. Choose or create a gamertag in **Settings → Player profile**. Names allow up to 15 letters and numbers and must start with a letter.

Each profile has its own saved games and achievements. The selected profile applies to the next game launched. Treat achievements as local emulator data; no Xbox network synchronization is provided.

## Covers

Select **Settings → Download covers** to fetch missing artwork from XboxUnity. The PS5 needs internet access.

Local artwork takes priority:

- Extracted game: place `cover.png` or `cover.jpg` in the game's folder.
- ISO: place an image with the same base filename beside it, such as `game.jpg` beside `game.iso`.

## Community patches

The release includes Xenia Canary community patches in `assets/patches`. They are **disabled by default**.

Select a game, press **Triangle**, select a patch and press **Cross** to toggle it. A patch is only applied to a matching executable version. Not every game has patches.

The v0.4.5 development build connects these choices to the native Canary core.
Per-game logs report executable hashes and `Patches: applied` names.
A checkbox alone is not proof of application; mismatching hashes are rejected.

GTA IV **Unlock FPS** requires **Settings > VSync > Off**, then restart.
Unlocking a limit does not guarantee 60 FPS in demanding scenes.
Keep detailed logging off for ordinary gameplay.

60 FPS patches may alter timing or cause scene-specific problems. If a patched game misbehaves, disable the patches and retest.

## Updates

Close the emulator before replacing its files. Back up your game library and saves first. Copy the new release's application files over the existing installation. Keep your own `assets/roms` folders; the release contains no game data.

After updating, reopen the title so it loads the new executable. Existing settings are stored separately under `/download0/xbox360ps5`.

## Troubleshooting

| Symptom | What to check |
| --- | --- |
| No games listed | Correct `assets/roms` path, one folder per game, complete game files, then refresh the list |
| Title missing from home screen | Complete folder copied to `/data/homebrew/PPSA83600`; check your working ShadowMountPlus setup |
| Old interface after an update | Fully close and reopen the emulator |
| Black screen, crash or graphical corruption | Disable patches; note the exact scene; check [compatibility notes](COMPATIBILITY.md) |
| Cover download fails | Internet/DNS access; use local artwork as an alternative |
| Games on a network share missing | Press **Test connection** on the share; see [Games on a network share (SMB)](#games-on-a-network-share-smb-v109). Games copied later appear after **Refresh game list** |

### Saved data (v0.5.4-preview)

Open **Settings > Saved data** to see the active directory and data grouped by
game and profile. The preferred location is `/data/homebrew/PPSA83600/saves`.
If direct `/data` access is blocked, `/app0/saves` is tried through the title's
installation mount. The UI may display that equivalent mount path.
The folder also contains profiles and achievements; back it up as a complete
tree with the emulator closed. Do not replace it when updating application files.

On first use, the emulator copies existing `/download0/xbox360ps5/content`
into the new location and retains the original. Subsequent starts use the new
data without copying older progress over it. If the new directory cannot be
written or the initial copy fails, the original location remains active and
the log records the fallback. The UI displays the actual location in use.
Do not delete the old content until your saves and profiles have been checked.

### Separate game logs

Logs prefer `/data/homebrew/PPSA83600/logs/`. If that location is inaccessible,
the title uses `/app0/logs/`, then `/download0/xbox360ps5/LOGS/` as a fallback.
Each launch creates a new file containing the selected game's name, a source
identifier, UTC date/time and a collision counter. Its header includes the
release version, title ID and executable path. Launch failures are recorded too.
Boot/library messages have their own `Game-Launcher-...log` file.

The first 8 MiB segment is preserved; verbose sessions additionally use three
rolling `.part1.log`, `.part2.log`, `.part3.log` files. Send all files with the
same session prefix when reporting a problem. Native crash reports append to
the original session file; errors before game selection remain in `boot.log`.
Old sessions are kept until you remove them. Detailed logs slow games down;
enable them only while diagnosing a problem.

To download through FTP **while TrinityX360 is open**, browse to the title sandbox,
usually `/mnt/sandbox/PPSA83600_000/download0/xbox360ps5/LOGS/`.
The sandbox suffix may vary. The persistent `/user/download/PPSA83600/download0.dat`
is a mounted image, not a plain directory to browse. Log files remain stored
between runs, but the FTP sandbox mount may disappear when the title closes.

With the `tools` folder included in the development ZIP (or the source),
download the files and create a shareable ZIP:

```sh
python tools/console.py game-logs --host YOUR_PS5_IP
```

The ZIP is written under `build/PS5X360-logs-<date>.zip`. The downloader also
supports old builds that only have `engine.log` and `boot.log`.
On Windows with Python installed, double-click `tools/Download PS5 logs.bat`
and enter the PS5 IP address; the same ZIP is generated. Keep these tools on
your computer; they are not application files to copy to the console.

When opening an issue, include release version, firmware, game name and title ID, region/executable version, enabled patches, reproduction steps and a screenshot/video or log excerpt. Do not upload game files.

## Performance options (v0.5.6)

The in-game Guide includes **Memory update window** (16, 64 or 256 KiB) and **Optimize dynamic buffers**. Compare in the same scene; turn dynamic-buffer optimization off if it causes a regression or graphical issue. These choices reset when the emulator restarts. The public build does not automatically interrupt presentation for CPU sampling; manual measurement may pause the image for five seconds.
