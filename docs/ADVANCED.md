# For advanced use

Most people need nothing on this page. Settings that the window has are explained [here](SETTINGS.md).

[Installing on Linux](#installing-on-linux) · [Command line](#command-line) · [The settings file](#the-settings-file) · [Clips](#clips) ·
[File names](#file-names) · [Audio tracks](#audio-tracks) · [Trimming and sharing](#trimming-and-sharing) ·
[Reading the screen on Linux](#reading-the-screen-on-linux) · [Updates on Windows](#updates-on-windows) · [The log](#the-log)

## Installing on Linux

Download the package made for your release of the distribution from the [releases](https://github.com/SoWhatsGit/trophy-clips/releases/latest), then

    sudo apt install ./trophy-clips_*.deb     # Debian, Ubuntu
    sudo dnf install ./trophy-clips-*.rpm     # Fedora

Fedora leaves H.264 and H.265 out of its FFmpeg, so clips become AV1 there. For H.265, install the full `ffmpeg` from
[RPM Fusion](https://rpmfusion.org).

"Start recording when I log in" works on desktops such as KDE, GNOME and Xfce. Window managers mostly ignore
`~/.config/autostart`, so start it from their own configuration:

    exec trophy-clips-gui --background         # Sway, i3
    exec-once = trophy-clips-gui --background  # Hyprland

The desktop has the last word on the shortcut: it asks you to confirm the keys, and from then on you change them in its own
shortcut settings. Where a desktop cannot give programs shortcuts, bind a key to `trophy-clips save --no-wait`.

## Command line

    trophy-clips run
    trophy-clips save                 # the whole buffer
    trophy-clips save 15 --size 10    # the last 15 seconds, in at most 10 MB
    trophy-clips status | stop | finish | apps | encoders | help

The recorder is a program of its own, and `trophy-clips-gui` is a window and a tray icon for it. It keeps going without the window. If it fails, the
window starts it again, and the tray icon has a yellow dot until you look. If somebody ends it by force, as with the Task Manager, it stays off
until you start it or log in again, and only clips you saved are finished. (Linux tells which of the two it was from kernel 6.15 on; before, it
is started again after `kill -9`.)

Stopping it ends the recording at once. Clips that are not done go on in the background, and a new recording can start meanwhile.
Pressing Ctrl+C a second time, or `kill`, leaves them for the next time. `trophy-clips finish` goes on with them without recording.

## The settings file

`~/.config/trophy-clips/config`, or `%APPDATA%\trophy-clips\config`, as `key = value`. `trophy-clips help` lists all the keys. Some of them are
not in the window:

| Key | What it does |
|---|---|
| `bitrate` | Of the recording in kbit/s, for Instant without a memory limit, and where the processor records (40000) |
| `save_effort`, `save_passes` | A slower or faster preset to begin with, and more tries at meeting the size limit, without a time limit |
| `discard = 0` | Keeps what was saved in memory, so that clips overlap |
| `container = mkv` | Another type of file |
| `monitor = DP-1` | Another monitor than the primary one (Linux) |
| `capture = portal` | Asks the desktop for the screen (Linux) |

## Clips

* **They fit together.** The second of two clips starts with the very next frame, and the sound goes on without a break: put them end
  to end in an editor, and there is no seam.
* **One at a time.** Up to 16 clips can wait for their turn. If they take more than a quarter of the free space on your drive, the next ones are recorded with
  70% or 50% of the bitrate until there is room again.
* **On the drive until they are done.** What was recorded of a clip is also in `.trophy-queue`, a hidden folder in your clips folder. If the computer goes
  off, Trophy finishes the clip the next time. **Do not delete that folder** while clips are waiting; it goes away by itself. If there is no room for it, or
  the folder cannot be written to, the queue is in `~/.cache/trophy-clips` or `%LOCALAPPDATA%\trophy-clips` instead. If a program such as
  OneDrive syncs your clips folder, let it leave `.trophy-queue` out, or it may upload that as well.
* **If the folder cannot be written to**, say because the drive is full, the clip stays in memory and is tried again until it works.
* **If a game changes the resolution**, a clip from around then becomes two files, one for each size.

## File names

Clips are called `{title} {date}_{time}`, and each game gets a folder. **The title is what the game's window calls itself**, not the name of its
program, as many games share one. Counter-Strike 1.6, for example, runs as `hl.exe`, just like Half-Life, but its window says "Counter-Strike", so you get

    Clips/Counter-Strike/Counter-Strike 2026-12-27_08-24-31.mp4

If you want the program's name, there is `{app}` (`hl` here, or `hl_linux` on Linux). The rest are `{year}`, `{month}`, `{day}`, `{hour}`, `{minute}`
and `{second}`.

The game is what is in front when you save, or was up to 30 seconds before. Something is a game if it is in your list of games, if Trophy knows it as one, or if it fills the
screen and is not a browser, a player or the like. With anything else in front, the clip is called `Trophy Clip …`.

Windows, KDE and X11 tell which window is in front. On other Wayland desktops that works for games that use X11, as most do. For the rest, a game
from your list is found by its sound, and goes by its program's name.

## Audio tracks

`audio = multi` (the default) has a fixed layout: **mix**, **game**, **mic**, and from 4 on whatever you add, one line each:

    track = discord = app:discord
    track = music = app:spotify,firefox

The list of games is a *pool*, a saved list of programs that share a track. Start a game, then add it with one click in the settings, or by the name that
`trophy-clips apps` shows. That works while recording, too:

    trophy-clips pool games add factorio "Hades II.exe"

Games that Trophy knows are on the game track without being in there. While the pool is empty, so is every other program that no other track claims, except
chats, browsers, players and the like, which are only in the mix. Which programs Trophy knows is in [programs.txt](../data/programs.txt), which grows with each version.

## Trimming and sharing

"Trim and share", or `trophy-clips-share clip.mp4`, cuts a part out of a clip, or of any video you drag onto it, mixes the tracks you tick, and either saves the copy or
uploads it and puts the link on your clipboard. Copies are H.264, which plays everywhere. The original stays as it is.

* **Links come from [Catbox](https://catbox.moe/faq.php)**, which takes up to 200 MB and keeps a file until nobody has opened it for two years. It needs no
  account, so anyone with the link can watch, and **you cannot take an upload back yourself**. Nothing is sent before you press "Get a link".
* **In Discord**, plain links to Catbox do not play, so the link goes through [x266.mov](https://x266.mov/discord-embed), a page that tells Discord
  where the video is. That site is not ours: it [keeps](https://x266.mov/privacy) the links and the IP addresses of those who open them for 30 days.
  Anywhere else, use "Copy plain link".
* **Trophy remembers** the part, its tracks and the link in `shared.json`, not the copy. Share the same part again, and you get the same link while it works.

## Reading the screen on Linux

A small helper, `trophy-clips-kms`, gets the frames straight from the graphics driver: no question, on any desktop. The kernel requires a permission for
that (`cap_sys_admin`), which the packages give it. **Any program you run can then use the helper to see the screen without asking.** If you do not want
that, take the permission away, again after each update:

    sudo setcap -r /usr/lib/trophy-clips/trophy-clips-kms

Trophy then asks the desktop through its ScreenCast portal.

## Updates on Windows

Trophy asks GitHub for the newest release once a day, if it was installed with the installer. It downloads and installs only files that were signed with a
key that is not on GitHub. It installs when you open Trophy, before a recording starts, or when you press "Update now", and never while it records or finishes clips.
If Trophy was installed for everyone, Windows asks for an administrator, so it only installs when you press the button. `updates = 0` turns it off.

## The log

"Share log" makes one `.log` file in your Documents folder. It has the computer and its drivers, what went wrong, every clip, memory and load over time,
the settings, and Trophy's diary: what all its programs did, over restarts and crashes. **Nothing is sent by itself.** Your name and the folder for clips are left out.
The names of clips and games are in it, and those of programs that play sound or use the graphics card for video. The diary itself is `diary.log` in `~/.local/state/trophy-clips` or `%LOCALAPPDATA%\trophy-clips`, and takes 4 MB at most.
