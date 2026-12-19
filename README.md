# PrefetchParser

<img src="res/app.ico" width="48">

A fast viewer for Windows Prefetch (.pf) files, made for manual PC checks (screenshare) in FiveM and other games. It shows which programs ran on the computer, when, from where, which files they loaded, and whether something was deleted, unsigned or changed afterwards. It also checks the computer for common ways of turning prefetch recording off ("bypasses").

- Single `.exe`, no installation, no third-party libraries
- Interface drawn with its own Direct2D code (dark theme, Q blue accent)
- Reads every prefetch version from Windows XP to Windows 11, including the compressed Windows 10/11 format (own decompressor)

## Requirements

- Windows 10 (version 1607 or later) or Windows 11, 64-bit
- Administrator rights: the program asks for them when it starts, because only administrators can read `C:\Windows\Prefetch`

The `.exe` is not code-signed, so Windows SmartScreen may show a warning the first time: click "More info", then "Run anyway".

## Supported prefetch versions

| Prefetch version | Windows |
|---|---|
| 17 | XP / Server 2003 |
| 23 | Vista / 7 / Server 2008 |
| 26 | 8 / 8.1 / Server 2012 |
| 30 / 31 | 10 / 11 (MAM compressed) |

## The window

**Toolbar:** PrefetchParser (click it for the About window) · search · filters · **Bypass Checks** · **Refresh**

**Upper list** - one row per prefetch file in `C:\Windows\Prefetch`:

| Column | Meaning |
|---|---|
| Process Name | The program, with its icon |
| Last Run | When it last started |
| Process Path | Where it ran from (converted to a drive letter) |
| On Disk | Whether the program is still there |
| Signature | Signed or Unsigned (checked in the background) |
| Missing Files | How many of the files it loaded are no longer on disk (red when above 0) |
| Runs | How many times Windows recorded it starting |
| Files | How many files it loaded |

Click a column header to sort, drag column edges to resize. Rows of programs that are no longer on disk or are unsigned are red; red is the only highlight color.

**Filters (upper list):**
- **This session:** only programs run since the computer last started
- **Hide Windows:** hide programs that run from the Windows folder
- **Not on disk:** only programs that are gone (deleted, moved, renamed or on a drive that is not connected)
- **Unsigned:** only programs without a valid digital signature
- **Modified:** only programs whose file was changed after they last ran (the file may have been swapped after use; program updates also do this)

**Lower list tabs:**
- **Loaded Files:** every file the selected program loaded while it started: File Name, Full Path, Index (the order Windows recorded them in, 1 = first), On Disk, Signature (for executables such as .exe, .dll and .sys; data files such as .nls, .ttf or .pak cannot be signed and show "-"). Missing and unsigned files are red.
- **Run Times:** the last 8 runs, how long ago, and whether they were in this session
- **Volumes & Directories:** the disks the program used (device path, serial, creation time, drive letter, connected or not) and the directories it used (on disk or not)
- **Timeline:** every run of every listed program, newest first. Double-click a row to select that program in the upper list.

**Filters (lower list):** **Only missing**, **On disk**, **Unsigned**, **Modified** (files changed after the selected program last ran), plus its own search box.

**Properties** (double-click, Enter or right-click): process name and path, on disk, file modified time (and whether that was after its last run), signature, run count with all 8 run times, loaded files (and how many are gone), volumes, directories, prefetch file path, hash, format, prefetch file times. Buttons: Show in Explorer, Copy, Close.

**Right-click menus:** copy rows (tab-separated, pastes into a spreadsheet), copy path or name, show in Explorer, open the program's folder, properties.

**Status bar:** rows shown, programs not on disk, unsigned programs, bypass checks found, the prefetch folder, the last refresh time, a warning when not running as administrator, and "made by Nors".

Times are always shown in the local time of the computer the program runs on.

## Prefetch Bypass Checks

The button next to Refresh opens a window with 12 checks. They run when the program starts and with every Refresh; when something is found, the button turns red and shows how many.

| Check | DETECTED when |
|---|---|
| Prefetch is on (EnablePrefetcher) | Prefetch is turned off (0) or set to boot only (2) |
| FileInfo driver is on and not modified | The driver that gives the prefetcher its file names does not start at boot or is not running |
| SysMain service state | The service that writes the .pf files is missing, stopped or not set to start automatically |
| SysMain start time | Never on its own: a restart after boot is shown as a note, because Windows also restarts it after updates |
| SysMain suspended threads | SysMain is frozen by suspending its threads (checked twice, 0.3 s apart) |
| SysMain service DLL is the original | The service points to a DLL other than `System32\sysmain.dll` |
| Read-only prefetch files | .pf files are read-only, hidden or system, so Windows cannot update them |
| Duplicate prefetch entries | Fake .pf files (empty or plain text: typed or echoed), or renamed or copied ones (the hash in the name does not match the file). Files Windows is writing at that moment are skipped |
| Prefetch folder is not redirected | The folder is missing or is a link to another place |
| Prefetch folder permissions | A "deny" rule blocks writing to the folder |
| Prefetch folder was not emptied | Fewer than 20 .pf files, or all of them newer than this boot (not on a Windows installed in the last two days) |
| Running programs have a prefetch file | A program running from outside Windows, Program Files and ProgramData\Microsoft (Downloads, Desktop, AppData, Temp, other drives) for more than two minutes has no .pf file. Programs started in the first 10 minutes after boot or sign-in are skipped, because Windows records those in its boot trace |

Results are **OK** or **DETECTED** (red). DETECTED is only used when it is a bypass for sure. Things that also happen on clean computers - a settings key written after boot, SysMain restarted by Windows, few files on a new Windows - stay OK with a short note in the result and the details. **N/A** means it could not be checked. Select a check to read its details; "Copy report" copies all results as text.

## Shortcuts

| Key | Action |
|---|---|
| F5 | Refresh |
| Ctrl+F | Search |
| Ctrl+C | Copy selected rows |
| Ctrl+A | Select all |
| Enter | Properties |
| Tab | Switch between the upper and lower list |
| Esc | Clear selection / close a window |
| Arrows, PgUp, PgDn, Home, End | Move between rows |
| Ctrl or Shift + click | Select more than one row |

Settings (filters, sorting, column widths, window position, split ratio) are saved in `%APPDATA%\PrefetchParser\settings.ini`.

## Building

**Visual Studio:** open the folder with "Open Folder" (CMake project) and build the `PrefetchParser` target.

**MinGW (Linux or MSYS2):** `./build_mingw.sh` → `build/PrefetchParser.exe`

The logo is `res/app.ico`; replace it with a file of the same name to change it.

## Tests

`tests/run_tests.sh <folder with .pf files>` builds the parser with memory checks (AddressSanitizer / UBSan), parses every file, fuzzes them with damaged variants and runs the helper checks.

## Project layout

```
src/prefetch.h/.cpp   Prefetch parser + XPRESS Huffman decompressor (platform independent)
src/checks.h/.cpp     Prefetch bypass checks (registry, services, processes, folder)
src/main.cpp          Windows interface (Direct2D, own drawing)
res/                  manifest, version info, logo
tests/                test tools
```

Made by Nors - [github.com/norsdev1](https://github.com/norsdev1)
