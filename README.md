# Trophy

Keeps the last moments of your screen in memory and writes a clip when you ask.
Nothing touches the disk until then, and nothing is ever drawn on the screen.

<p align="center">
  <img src="data/screenshots/window.png" width="480" alt="The main window while recording: 97 of 120 seconds in memory, and a button to save a clip">
  <br><br>
  <img src="data/screenshots/share.png" width="720" alt="Trim and share: a clip with a part marked on its timeline, a volume for each sound track, and a button to get a link">
</p>

**New here?** [What it does](#in-plain-words) · [Why so much memory?](#why-is-it-using-so-much-memory) ·
[Instant or Efficient?](#instant-or-efficient)
· [What to choose](#just-tell-me-what-to-choose) · [Every setting](#every-setting-one-by-one) · [Get it](#get-it)

## In plain words

Trophy films your screen all the time, but only remembers the last bit, one minute unless you change it. Nothing
is saved. Then something great happens, you press **Alt+F10**, and that last minute becomes a video in
your `Videos/Clips` folder. That is all there is to it.

**You do not have to change any setting.** Install it, press "Start recording", play.

### Why is it using so much memory?

Because the last minute has to be somewhere, and Trophy keeps it in memory (RAM) instead of writing to your
drive all day. **On a normal screen (1080p, 60 fps) that is about 0.6 GB.** Faster screens and longer clips take more, but unless
you allow it, the recording and the clips you saved stay within a sixteenth of your computer's memory. It does not grow while you
play: the oldest second goes as a new one comes in.

![Memory that Trophy takes, on a computer with 16 GB](data/how/memory.svg)

So if you see a screenshot of Trophy with 10 GB or more, that person asked for it. This decides how much it takes:

* **A longer clip.** Each minute you want to go back takes about 0.4 GB at 1080p and 60 fps, until the limit is reached. From then
  on, longer clips are recorded with a lower bitrate.
* **Saving.** After you press the button, Trophy makes the clip small, which takes 1 to 3 GB on top for a few
  minutes. If you save several clips in a row, the later ones wait for their turn, in memory while
  there is room and otherwise on your drive. When they are done, all of that is given back.
* **"Memory limit" in the settings.** The most that Trophy should take: a sixteenth of your computer's memory on "Automatic". The
  recording gets as much as it takes to look almost lossless, up to half. When everything together takes more than the limit,
  clips that wait stay only on your drive. A larger number, up to a quarter of your memory, makes clips look better
  if you record more than a minute, or at 1440p and 120 fps, or have only 8 GB. The settings say what would be enough.

Want it to take less? Choose a shorter clip, a smaller "Memory limit", or "Instant" for saving.

### What if the power goes off?

Clips that you saved are safe, even if they were not finished: a few seconds after you press the button, there is a copy
on your drive. Trophy keeps it until the video is done, and finishes the rest as soon as you open it again. The same if Trophy crashes, or if you turn
off the computer too early. Only what you had not saved yet is gone.

### Can I close it while it is still saving?

Yes. Stop the recording, quit Trophy, start another recording: the clips you saved are finished in the background either way,
and the program that does it ends by itself after that. Only shutting down the computer or installing a new version
interrupts it, and then it goes on the next time you open Trophy.

### Instant or Efficient?

This is the setting "Saving". **If you are not sure, leave it on Efficient.**

Think of packing a suitcase. *Instant* throws everything in: done at once, but you need a big suitcase.
*Efficient* folds every shirt: it takes a while, but the same things fit into a much smaller one.

| | Instant | Efficient |
|---|---|---|
| What happens when you press the button | The recording goes into a file just as it is | The recording is compressed again, slowly and carefully |
| Which part of the computer does the work | The graphics card, already while you play | The processor, after you press the button |
| Your clip is ready | after about a second | after a few minutes. You can go on playing, or close Trophy |
| One minute takes about | 300 MB | 150 MB with High, 85 MB with Medium, 40 MB with Low |
| At the same file size it looks | worse | **better** |
| Good for | a quick look, slow computers, lots of free space on the drive | sending to friends, keeping, editing |

<sub>The sizes are from a fast shooter at 1440p and 60 fps, with everything else as it comes. Calm games take less with Efficient.</sub>

**Why does the slow one look better?** The graphics card records while you play, so it has a few thousandths of a second for each frame
and stores it in the first way that works. The processor gets to it later, without any hurry, and can look for the best way.

**Does Efficient slow down my game?** It is made not to: it takes only a small part of the processor, and gives way to
the game. If you do notice it on an older computer, take Instant.

**One thing to avoid:** Instant together with a small "Keep files under", such as 10 MB. Instant cannot make
a clip smaller afterwards, so everything has to be recorded in poor quality from the start. For small files, take Efficient.

### Just tell me what to choose

| I want… | Set this |
|---|---|
| it to just work | nothing, it is ready |
| to send clips to friends | "Keep files under": the limit of your chat app, such as 10 MB. Or press "Trim and share" for a link |
| clips to edit later | Processing level: High. Leave Saved codec on H.265 |
| the smallest files | Saved codec: AV1, Processing level: Low |
| clips to be ready at once | Saving: Instant |
| it to run well on an old computer | Clip length: 30 seconds, Frame rate: 30, Saving: Instant |
| the very best | Processing level: High, Saved codec: AV1 if your editor opens it |

### Every setting, one by one

| Setting | What it does | Normally |
|---|---|---|
| **Saving** | *Efficient*: takes a few minutes in the background, and gives small files that look good. *Instant*: done in a second, but the files are larger. [More about that](#instant-or-efficient) | Efficient |
| **Clip length** | How far back a clip goes. Longer takes more memory. | 60 seconds |
| **Frame rate** | How smooth the video is. 60 is what most videos have; 120 looks smooth in slow motion, and makes larger files. | 60 |
| **Lighter** | Only there if your graphics card cannot record. Takes less of your processor, for a slightly softer image. | off |
| **Buffer codec**, or **Codec** with Instant | The format of the recording. With Efficient the saved file does not depend on it, and Automatic takes the best your graphics card has: AV1, else H.265, else H.264. If your graphics card cannot record the one you choose, Trophy takes another. | Automatic |
| **Saved codec** (Efficient) | The kind of video file. *H.265*: small, and opens in video editors. *AV1*: smallest, but some editors cannot open it. *H.264*: opens everywhere, but is the largest. | H.265 |
| **Processing level** (Efficient) | How much work goes into a clip after you save it: how good it looks, and how long you wait. For a clip of one minute: High up to about 5 minutes, Medium 3, Low 1. Slow computers may need longer. You can go on playing. | Medium |
| **Keep files under** | No clip gets larger than this. The longer the clip, the worse it looks at the same size. | No limit |
| **Memory limit** | The most memory that Trophy should take. The recording gets up to half; when everything together takes more than the limit, clips that wait stay only on your drive, and look the same. The clip being compressed stays in memory, and needs another 1 to 3 GB. With Instant nothing waits, so all of it is for the recording, which becomes the file: with a number it looks as good as fits, and files are larger. | Automatic: a sixteenth of your memory |
| **Folder** | Where your clips go. | `Videos/Clips` |
| **File names** | What clips are called: the game, the date and the time. | game, date, time |
| **Subfolders** | Puts the clips of each game in a folder of their own. | one per game |
| **Save with** | The keys that save a clip. | Alt+F10 |
| **Play a sound when a clip is saved** | Two rising notes: you have the clip. The same, but out of tune: you have it, but so many clips are waiting that it was recorded with a little less quality, to save room. Two falling ones: that did not work, for example because the drive is full. So you know without leaving the game. | on |
| **Start recording when I log in** | Trophy starts with your computer, so that you cannot forget it. | off |
| **Audio tracks** | Keeps the game, your microphone and other programs apart, so that you can turn down a friend or a song later, in an editor. | mix, game, mic |

## Status

Early, but in use. What has been tried so far:

| | NVIDIA | AMD | Intel |
|---|---|---|---|
| **Linux** (PipeWire) | works | works | untested |
| **Windows** (10 version 2004 or later) | untested | works | untested |

Without a GPU that can encode, the processor does it. Reports about the untested ones
are welcome.

## Get it

* **Windows:** download the installer, `trophy-clips-setup-VERSION.exe`, from the
  [releases](https://github.com/SoWhatsGit/trophy-clips/releases). It is not signed, so
  Windows may warn about it: choose "More info", then "Run anyway".
* **Debian, Ubuntu, Fedora:** download the `.deb` or `.rpm` made for your release from
  the same place, then

      sudo apt install ./trophy-clips_*.deb
      sudo dnf install ./trophy-clips-*.rpm

  Fedora leaves H.264 and H.265 out of its FFmpeg, so clips become AV1 there. For
  H.265, install the full `ffmpeg` from [RPM Fusion](https://rpmfusion.org).

* **Arch Linux and others:** see [Build](#build).

## Build

Needs CMake, a C17 compiler, FFmpeg, PipeWire, libsystemd (or elogind/basu),
libdrm, gbm, EGL, GLES, xcb-randr and libwayland with their headers. Qt 6 is optional, for the GUI,
and its Multimedia module for the sharing window.

    cmake -B build && cmake --build build -j
    ctest --test-dir build

### Arch Linux

    cd packaging/arch && makepkg -si

This builds the last commit, installs it and gives the helper described below
its permission, also after updates.

### Debian, Ubuntu and Fedora

    packaging/linux/build.sh OUT

makes a `.deb` or `.rpm` for the distribution it runs in and puts it into the folder
`OUT`. It installs what building needs, so run it as root in a fresh container. Every
release of a distribution needs a package of its own, because their FFmpegs differ.

### Reading the screen on Linux

A small helper, `trophy-clips-kms`, gets the frames straight from the graphics
driver: no question, on any desktop. The kernel requires a permission for that,
which has to be given again whenever the file is replaced:

    sudo setcap cap_sys_admin+ep build/trophy-clips-kms

Any program you run can then use the helper to see the screen without asking.
Without the permission, Trophy asks the desktop through its ScreenCast portal,
as it does with `capture = portal`. With several monitors it records the primary
one; `monitor = DP-1` picks another.

### Windows

Built on Linux with [llvm-mingw](https://github.com/mstorsjo/llvm-mingw);
`data/windows-toolchain.cmake` says what it expects where.

    packaging/windows/build.sh

makes, in `build-win`, a zip of a folder that has everything it needs and runs from
anywhere, and the installer, `trophy-clips-setup-VERSION.exe`. That needs
[NSIS](https://nsis.sourceforge.io): `makensis`, or its zip version in `.win/nsis`,
which runs in Wine.

The installer is for one user or for everyone. A newer one closes Trophy, replaces
the old version and leaves settings and clips alone; `/S` does so without questions.

## Use

    trophy-clips run
    trophy-clips save                 # the whole buffer
    trophy-clips save 15 --size 10    # the last 15 seconds, in at most 10 MB
    trophy-clips status | stop | apps | encoders | help

**Alt+F10** saves a clip while recording. `shortcut = Ctrl+Shift+F9` changes it,
as does the GUI. On Linux the desktop has the last word: it asks you to confirm
the keys, and changes them in its own shortcut settings from then on. Where a
desktop cannot give programs shortcuts, bind a key to `trophy-clips save --no-wait`.

`trophy-clips-gui` is a window and tray icon for the same things. The recorder is a
separate program and keeps going without it. Should the recorder fail, it is started
again, and the tray icon gets a yellow dot until you look at the window.

If something is wrong, the button "Share log" makes one `.log` file in your
Documents folder, to be sent to whoever helps you. It has the computer and its drivers, what went
wrong, every clip with its place in the queue, memory and load over time, the settings, and Trophy's
diary: what all its programs did, over restarts and crashes. Nothing is sent by itself. Your
name and the folder for clips are left out; the names of clips and games are in it, so have a look before you post it
in public. The diary is `diary.log` (and `diary-before.log`, 2 MB each) in `~/.local/state/trophy-clips` or
`%LOCALAPPDATA%\trophy-clips`.

"Start recording when I log in", in its settings, works on Windows and on desktops
such as KDE, GNOME and Xfce. Window managers mostly ignore `~/.config/autostart`, so
start it from their own configuration:

    exec trophy-clips-gui --background         # Sway, i3
    exec-once = trophy-clips-gui --background  # Hyprland

Settings live in `~/.config/trophy-clips/config`, or `%APPDATA%\trophy-clips\config`, as `key = value`, with the names of
the options in `trophy-clips help`.

Clips saved one after the other fit together: the second starts with the very
next frame, and the sound goes on without a break. Put them end to end in an
editor and there is no seam. (Not with `discard = 0`, which keeps what was saved
in the buffer, so that clips overlap.)

Clips are saved one at a time, and up to 16 can wait for their turn. If they take more than a quarter of your free space,
the next ones are recorded with 70% or 50% of the bitrate until there is room again, and have a sound of their own. A clip is only refused
if neither the drive nor the memory has room for it. Until a clip is done, what was recorded of it is also in a file in `~/.cache/trophy-clips` or
`%LOCALAPPDATA%\trophy-clips` (or next to the clips, if there is more room), and when Trophy takes more than `memory_mb`, they do not stay in
memory as well. If Trophy or the computer ends before, the clip is finished the next time.

Stopping the recorder, or closing its terminal, ends the recording at once and gives back its memory. The clips go
on without it, one at a time, and a new recording can start meanwhile; its clips come after them. `trophy-clips status` tells
how far they are. Pressing Ctrl+C a second time leaves them for the next time, and so does ending the program with
`kill`. `trophy-clips finish` goes on with them without recording.

A short sound tells when a clip has been taken, and another one when that was refused or it cannot be written. It is at
the start of the next clip as well, but only in the mix, track 1. `sounds = 0` turns both off.

A clip that cannot be written, say because the disk is full, stays in memory and is
tried again until it works. If you stop the recorder first, it goes to the default
folder instead, if that has room.

### File names

Clips are called `{title} {date}_{time}` and each game gets a folder:
`Clips/Team Fortress 2/Team Fortress 2 2026-12-27_08-24-31.mp4`. Change that in the
settings, or with `name` and `game_folders` (`title`, `app` or `off`). There are also
`{app}` for the game's program (`hl2`), `{year}`, `{month}`, `{day}`, `{hour}`,
`{minute}` and `{second}`.

The game is what is in front on the recorded monitor when you save, or was up to 30 seconds
before, if you had to leave it to save. Something is a
game if it is in the pool `games` (see below), or fills the screen and is not a
browser, a player or the like. With anything else in front, the clip is called
`Trophy Clip …` and stays out of the folders.

Windows, KDE and X11 tell which window is in front. On other Wayland desktops that
works for games that use X11, as most do; for the rest, a game of the pool is found
by its sound, and goes by its program's name.

### Trimming and sharing

`trophy-clips-share clip.mp4`, or "Trim and share" in the window or the application
menu, plays a clip (or drag any video onto its window), cuts a part out of it, mixes the tracks you tick, and either saves
the copy or uploads it and puts the link on your clipboard. Copies are H.264, which plays in
browsers and chats; the original stays as it is. Copies made for a link are deleted
when Trophy quits.

Links come from [Catbox](https://catbox.moe/faq.php), which takes up to 200 MB
and keeps a file until nobody has opened it for two years. Copies are compressed to
fit; the window tells you if a part is too long to look good like that, which begins
at about five minutes of 1440p at 60 fps. It needs no account, so anyone with the
link can watch, and you cannot take an upload back yourself. Nothing is sent
before you press "Get a link".

Discord stopped playing plain links to Catbox, so the link you get goes
through [x266.mov](https://x266.mov/discord-embed), a page that tells Discord where
the video is. The preview is black until you press play. That site is not ours: it
[keeps](https://x266.mov/privacy) the links and the IP addresses of those who open
them for 30 days, and if it closes, posted links stop working. Anywhere but in
Discord use "Copy plain link", which opens the video itself.

Trophy remembers what you shared, not the copy itself: the part, its tracks
and the link. Share the same part again and you get the same link
while it works, or a new upload when it does not. Opening the clip brings back
its last trim. The list is `~/.local/state/trophy-clips/shared.json`.

### Audio tracks

`audio = single` records one track: everything you hear, plus the microphone.

`audio = multi` (the default) has a fixed layout:

1. **mix**: the same as `single`. Video players play only the first track, so
   this is what you hear when you browse your clips. Mute it when editing with
   the others.
2. **game**: the applications in the pool `games`. While that is empty, every
   application no other track claims.
3. **mic**: the default input device.
4. and up: whatever you add, one line each: `track = discord = app:discord`

A pool is a saved list of applications that share a track, such as every game
you play. Start a game, then add it by the name `trophy-clips apps` shows, or with
one click in the GUI. That also works while recording:

    trophy-clips pool games add factorio "Hades II.exe"

## How it works

    capture -> fast GPU encode -> packets in memory -> slow, efficient encode -> file

[HOW-IT-WORKS.md](HOW-IT-WORKS.md) shows every step in charts, for everybody. In short:

* Recording uses a high bitrate and a cheap encoder, because it only costs RAM.
  For "Efficient" clips it is almost lossless: 200 Mbit/s at 1440p and 120 fps, which is the most (400 for 4K and for wide screens from 3440x1440 or 3840x1080 on), 56 at 1080p and 60, or
  what fits into half of a sixteenth of the memory, or of `memory_mb` ("Memory limit" in the settings).
  Without a GPU that can record, it is `bitrate`. The size of the files does not depend on it.
* Without a GPU that can record, the processor does (x264). `light = 1` ("Lighter" in the
  settings, which show it only then) takes less of it, for an image a little less sharp.
* "Efficient" saving re-encodes with a slow software encoder (H.265 by default) at
  constant quality, at the lowest priority and on a small part of the processor: one
  core of eight or, with two L3 caches, the part that games do not prefer. With a size
  limit it searches for the best quality that fits. It may take 6 times as long as the
  clip (High), 2.5 times (Medium) or 1.5 times (Low); if it would take longer, the encoder gets
  a faster preset. `save_effort` is the preset to begin with, and `save_passes` lifts
  the time limit. Clips always keep the monitor's resolution. If a game changes that, a
  clip from before and after becomes two files, one for each size.
* AV1 makes smaller files (`save_codec = av1`, or "Saved codec" in the settings), but
  some video editors cannot open it, Premiere Pro among them. H.264 opens
  everywhere. With "Instant" saving the key is `codec`.
* "Instant" saving (`save_codec = copy`) skips all this: the recording is the
  clip. It then uses H.265 if your GPU has it, at a bitrate that keeps
  a full clip under `save_mb`. Files are larger or look less good than the
  processor's. Only a clip during which the computer could not keep up is
  compressed again, to give it a constant frame rate.
* Clips are decoded on the GPU where that works, for saving and for trimming.
* The screen comes from the graphics driver (KMS) on Linux, or from the desktop's
  ScreenCast portal, and from Desktop Duplication on Windows.
* Application tracks are PipeWire links from each matching application to that
  track, or process loopback on Windows. What you hear is not changed.

## Layout

    src/core        portable: config, ring, encoders, compressor, muxer, IPC
    src/platform    what a platform implements, and linux/ and windows/
    src/cli, src/gui, src/share

What changed from version to version is in [CHANGELOG.md](CHANGELOG.md).

## License

Copyright (C) 2026 SoWhatsGit

Trophy is free software: you can redistribute it and/or modify it under the
terms of the GNU General Public License, version 3 or, at your option, any later
version. It comes without any warranty. See [LICENSE](LICENSE).

The Windows version comes with FFmpeg, Qt and the LLVM runtime, which have licences
of their own: see the folder `licenses` in it, or [data/licenses](data/licenses).
