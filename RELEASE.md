# PrefetchParser v1.0.0

A fast Windows Prefetch viewer for manual PC checks. See which programs ran, when and from where, which files they loaded, and whether anything was deleted, unsigned or changed afterwards - plus 12 checks for prefetch bypasses.

## Download

Download **PrefetchParser.exe** below and run it. It asks for administrator rights (needed to read `C:\Windows\Prefetch`). No installation, no extra files.

The exe is not code-signed, so Windows SmartScreen may warn you the first time: click **More info → Run anyway**.

**Requirements:** Windows 10 (1607 or later) or Windows 11, 64-bit.

## Features

- **Every prefetch file** in `C:\Windows\Prefetch`: process name and icon, last run, path, on disk, signature, missing files, run count, loaded files
- **Red highlights** for programs that are no longer on disk or are unsigned, and for programs with missing files
- **Filters:** This session, Hide Windows, Not on disk, Unsigned, Modified (changed after its last run), and search across programs, paths and loaded files
- **Loaded Files** of the selected program with load order, on disk and signature; own filters (Only missing, On disk, Unsigned, Modified)
- **Run Times** (last 8 runs), **Volumes & Directories**, and a **Timeline** of every run of every program
- **Properties** window with all details of a program and its prefetch file
- **Prefetch Bypass Checks:** EnablePrefetcher, FileInfo driver, SysMain state, start time, suspended threads and service DLL, read-only and fake/renamed .pf files, redirected or locked-down Prefetch folder, emptied folder, and running programs without a prefetch file. Only real bypasses are marked DETECTED; things that also happen on clean computers are shown as notes
- Reads every prefetch version from **Windows XP to Windows 11**, including the compressed Windows 10/11 format
- Dark interface drawn with its own code, remembered settings, keyboard shortcuts

## Notes

- Times are shown in the local time of the computer it runs on.
- Program updates (browsers, Discord, Windows Update) also change files and remove old versions, so "Modified" and "Missing Files" are worth reading together with the path.
- Source code and build instructions: see the README.

Made by Nors.
