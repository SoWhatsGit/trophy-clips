# Changelog

What changed for people who use Trophy, newest first. Versions are numbered
major.minor.patch; the ones here are tags in the repository and
[releases](https://github.com/SoWhatsGit/trophy-clips/releases).

## 0.2.3 (2027-01-01)

### Fixed

* On Linux, what you hear no longer changes when a recording starts or stops. Trophy made your speakers follow the clock of your
  microphone, which could be heard as a hitch and a change in pitch, and it could change the sample rate of your speakers.
* "Efficient" clips with a size limit that begin calmly and end in a fight no longer take many times as long. Such a clip could be
  compressed up to eight times, for over an hour, while the others waited.
* A clip is no longer saved uncompressed, and larger than your limit, because Trophy was ended twice while compressing it, as with the Task
  Manager or in a power cut. That takes two crashes now, or being ended four times.

## 0.2.2 (2026-12-31)

### Changed

* **"Record without CUDA"**, the experiment for NVIDIA cards on Windows, now keeps frames on the card all the way to its encoder. Before,
  they went through memory, only not with CUDA. If you have it on, you get this by itself. "Share log" tells how your games ran with
  it and with CUDA, and which way frames went.

### Fixed

* On Linux with a scaled screen, such as 125%, the settings said that an almost lossless recording needs twice the memory that it does.
  Only that text was wrong. If you set a larger limit because of it, you can go back.

## 0.2.1 (2026-12-31)

### Added

* The window tells when another program records or streams as well, such as OBS or gpu-screen-recorder. Both share the one part of
  the graphics card that is for video, and that can make games and clips stutter.
* "Share log" has how busy that part of the graphics card is, and with which programs.

### Changed

* The installer for Windows reminds you to turn off ShadowPlay and the like if Trophy starts with Windows.
* Trophy knows some games by name now, such as Apex Legends, Counter-Strike and Call of Duty. They are on the game track, and clips are
  named after them, even if your list of games has only others. It grows with each version.
* If the graphics card cannot keep up with recording, clips that are being compressed leave it alone and use only the processor
  for some minutes. The clips are the same.

### Fixed

* "Instant" clips could take minutes, because a single missing frame was enough to compress the whole clip. Now they are always saved at
  once, unless you set a size limit that they do not fit. Where frames are missing, the one before is shown for longer, so such a clip has a
  variable frame rate. "Efficient" still fills the gaps.
* Ending the recorder with the Task Manager no longer brings it back: it stays off until you start it or log in again. Only
  clips you saved are finished in the background. After a crash it is still started again.
* On Linux, Trophy kept memory it no longer needed, up to several gigabytes after a long game, until it was closed. It gives it back
  at once now.
* Screenshot tools such as Spectacle and the Snipping Tool are no longer taken for games. Nor are After Effects,
  the programs for the lights of MSI's hardware, and Discord's helper.

## 0.2.0 (2026-12-30)

### Added

* **Clips you saved survive a power cut**, a crash, or turning off the computer too early. Trophy keeps what was
  recorded of a clip on your drive until its video is done, and finishes the rest as soon as you open it again. The
  file is deleted then. It is in a hidden folder next to your clips, `.trophy-queue`, so that it takes no room on another drive.
* Clips that wait for their turn no longer pile up in memory. When Trophy
  takes more than the "Memory limit" in the settings, they wait only on your drive.
* Up to 16 clips can wait for their turn, not 8, as long as there is room for them on your drive.
* **Close Trophy whenever you like**: stopping the recording or quitting takes effect at once, and the clips you
  saved are finished in the background. The window shows how far they are, and you can start recording again
  meanwhile. Before, it did not answer until the last clip was done, which took minutes.
* **A sound when a clip is saved**, two rising notes, and two falling ones if that did not work, so that you know
  without leaving the game. The settings turn it off.
* **A third sound**, the rising notes out of tune: the clip is saved, but was recorded with a little less quality, because
  so many are waiting that room gets tight. Before, Trophy would only refuse the next clip.
* **Trophy updates itself on Windows.** Once a day it asks GitHub for a new version, downloads it while you are not playing, and
  installs it the next time you open Trophy, or when you press "Update now". Never while you record. The settings turn it off. Only
  installers that are signed by Trophy's makers are accepted.
* **"Record without CUDA"**, an experiment for NVIDIA cards on Windows, in the settings. It may cost games less. If the video is
  not sound, Trophy goes back to the usual way by itself. The test version of Trophy that did this is no longer needed.
* A button **"Share log"** in the window, for when something is wrong. It puts one file into your Documents folder and
  shows it there, ready to be sent to somebody who helps you. It was "Save report", only in the tray icon's menu.
* "Open folder" marks the clip in your file manager.
* Drag a video from your files onto "Trim and share" to open it.
* The README is short and for everybody now, and the details have pages of their own.

### Changed

* With an AMD graphics card, and on Linux an Intel one too, what is recorded stays on the card until it is encoded,
  instead of going through the computer's memory and back. That should take a little less from your games, and lose fewer
  frames when the card is busy. Trophy tries it out when recording starts, and goes the old way if it does not work.
* A clip is named after the game also if you left it up to 30 seconds before saving.
* **One memory limit** in the settings, for everything Trophy does. The recording gets what it needs to look almost lossless, up to
  half, and clips that wait make room when it all takes more, also because one is being compressed. Normally the limit is a sixteenth
  of your computer's memory; a number may be up to a quarter. If you had set "Memory" before, which was for the recording alone, the
  number is twice as large now.
* **The processing level no longer changes how large a clip gets.** High, Medium and Low aim for the same quality and use the
  same size limit; the level says only how hard Trophy works to make it look good at that size, and how long that takes. Before, Medium
  and Low made smaller files that looked worse, also when there was room. So clips with Medium or Low and without a limit are larger
  now: set "Keep files under" if you want them small.
* While your list of games is empty, chats, browsers and media players are no longer on the game's sound track. They are still in the mix.
* **The settings are tidier.** How clips are saved comes first, and only the options that go with it are shown: for Instant the
  codec, the size limit and the memory limit, for Efficient also the codec it is saved in and the processing level ("Quality" before).
  The window says how large an Instant clip gets. Folder, names and shortcut have a page of their own.
* You can choose the codec of the recording. If your graphics card does not know it, Trophy takes another one it does know. With
  Efficient, Automatic now records in AV1 if the card can, else in H.265, which look better than H.264 at the same size.
* AV1 recordings of an AMD RX 7000 at 1080p had two black lines at the bottom, as the card can only do 1082 lines. Compressed clips no
  longer have them, and the files of Instant clips say that they should be left out, which not every player does.
* With Instant, a memory limit set by hand decides how good the recording is, and so how large files get. Before, it had
  no effect above 40 Mbit/s.
* **Better clips without changing a setting:** with "Memory limit" on "Automatic", the recording is now as detailed as is
  practical for your screen, frame rate and memory, up to almost lossless. It was the same 40 Mbit/s for
  everybody, which is little for fast games in 1440p. A clip of one minute at 1080p and 60 fps takes about 0.4 GB.
  With 8 GB of memory or for long clips it can be less than before: then raise the "Memory limit".
* With a lot of recording memory, Trophy no longer records more than it takes to look almost lossless: 200 Mbit/s at
  1440p and 120 fps. Clips that wait take a third less room.
* Clips under a size limit use nearly all of it. Before, a sixth was left over on average.
* High takes a slower way to compress AV1 if there is time for it, which looks better at the same size.

### Fixed

* **Saving with Efficient takes much less time on slower computers.** Trophy could spend the whole time limit on finding out that
  it is too slow. Processors with small cores use all of them for it now, up to a quarter of the processor.
* With an NVIDIA card, clips could be shorter than asked for in busy games, as the recording took more memory than planned.
* Closing Trophy, or installing a new version, could need a second try if its window was open.
* Frames were lost when the graphics card was busy for a moment, 50 ms at 120 fps. Now it may take up to half a
  second at 1080p, and about 0.4 at 1440p, or less if your card has under 8 GB of memory.
* When the graphics card stayed busy for longer, Trophy made it worse: it also encoded frames in which nothing had
  changed. Now it leaves those out until it has caught up, and clips lose fewer frames.
* On Windows, Trophy asks for its little work on the graphics card to go before the game's.
* The diary says how many frames were lost, also that way, and on Windows how full the graphics card's memory was.
  It also says when a game comes to the front or leaves it.
* Catbox sometimes gives a link and stores nothing, so that others get an empty video. Trophy looks now before it gives
  you the link, tells you, and uploads the clip again if you share it once more, so that Catbox takes it for a new one.
* "Trim and share" went on showing the link of the part you shared before when you chose another one.

## 0.1.5 (2026-12-28)

### Added

* Trophy keeps a diary of what it does, over restarts, crashes and blue screens: every clip with
  its place in the queue, what it cost and how it ended, how much memory and processor time is used,
  frames that were lost, and anything that failed. If the computer went off while Trophy was recording, it
  notices that the next time. The diary stays on your computer and takes 4 MB at most.
* Trophy notices when it takes more memory than it should, when the computer runs out of it, and when
  recording stands still.

### Changed

* "Save report" in the tray icon's menu replaces "Copy report". It saves a `.log` file in your Documents
  folder, ready to be sent to somebody who helps you: your computer and its drivers, what went wrong, all
  clips, memory over time, your settings and the diary. On Windows also blue screens and
  graphics driver failures of the last two weeks. Your name and the folder for clips are left out; the
  names of clips and games are in it.

## 0.1.4 (2026-12-28)

### Changed

* Saving takes much less time where the size limit matters: Trophy looks at a few short pieces of
  the clip first, instead of trying again and again with all of it. And a clip that fills 80%
  of the limit is done; more is hardly seen.
* Saving has a time limit: about 6 times the length of the clip with High, 2.5 times with Medium, and
  1.5 times with Low. If it would take longer, Trophy compresses in a faster way, which
  looks a little less good. Slow computers may still need more.
* The settings have one choice for how clips look: High, Medium or Low. "Effort" and "Passes"
  are gone from there. If you changed them, that stays, and `save_effort`
  and `save_passes` still work in the settings file.

### Fixed

* Saving long clips as AV1 took far too much memory, more with every frame: over 30 GB for
  two minutes at 1440p and 120 frames a second. The same happened while recording where
  only the processor's AV1 encoder is available.
* On processors with 3D V-Cache on Linux, saving a clip could slow down games: it ran on the same
  half of the processor. It now takes the other, whichever way that is set.
* Clips of Quake Champions and other games that put their version in the window's title are
  named without it.
* While Trophy tries again to meet the size limit, the try before no longer takes memory.

## 0.1.3 (2026-12-28)

### Added

* Screens in HDR: clips get the normal colours that players and editors expect,
  and bright highlights keep their detail.
* "Lighter, for slower computers" in the settings, where no graphics card can record: takes
  about a third of the processor time, at 30 pictures a second.
* "Copy report" in the tray icon's menu: copies what somebody who helps you needs to know,
  to paste into a chat. Your name is taken out of it.
* Old games that change the screen's resolution are recorded in that resolution, for
  instance 800x600, not stretched to the one before. If a clip has both, it is saved as two files.

### Changed

* Recording takes less of the processor: pictures are prepared on the GPU, also where a
  Linux desktop shares its screen. With an NVIDIA card, encoding a moving picture takes
  less than half as much.
* New clips are called `{title} {date}_{time}`, with a space after the title, unless your
  settings say otherwise.
* Clips without a game are called "Trophy Clip", not "clip".
* Without a GPU that can encode, recording takes about half as much of the processor as
  before and looks the same.
* Reading the screen from the graphics driver costs next to nothing any more: the helper
  took 4% of a processor core, and now 0.3%.
* Saving a clip disturbs games less, above all those that use the whole processor: it
  stays on one core of eight, and on Linux only takes time that no other program wants. It takes about twice as long for that.
  Processors with two caches, such as the 7950X3D, save as before.

### Fixed

* With AMD graphics cards on Linux, H.265 clips saved with "Instant" as MP4 were nothing but
  green and coloured garbage.
* With KDE on Linux, clips were as dark as the screen: its brightness setting darkens the
  picture itself where a monitor cannot be told. At 50%, white came out as light grey. A clip
  now has the colours the game made, whatever the brightness.
* The window takes any number of seconds to save, and says so if that is more than Trophy
  keeps. Before, it refused to let you type it.

## 0.1.2 (2026-12-28)

### Added

* Packages for Debian, Ubuntu (`.deb`) and Fedora (`.rpm`).
* "Trim and share" is in the application menu, and in Windows' Start menu.

### Changed

* Links are always from Catbox, and copies of any length are compressed to fit its
  200 MB. Litterbox, which long ones went to, does not take uploads from Trophy. The
  window says so when a part is too long to look good.
* If FFmpeg lacks the encoder for a format, as Fedora's does, Trophy records and
  compresses with another, AV1 if need be.
* Windows: the licences of FFmpeg, Qt and the other parts that come with Trophy are in
  the folder `licenses`, with where to get their source code.

## 0.1.1 (2026-12-28)

### Added

* A recorder that fails is started again by itself, a few times if need be. The tray
  icon gets a yellow dot until you look at the window, which says what happened. The
  log of the recorder that failed is kept as `recorder-before.log`.

### Changed

* "Instant" clips have a constant frame rate, too: one during which the computer could
  not keep up is compressed to fill the gaps. All others are saved as before.

### Fixed

* Linux: the shortcut for saving a clip could end the recorder without a word, and
  what was in memory was lost.
* Linux: logging out could end the recorder in the middle of writing a clip. It now
  finishes the clip first, if the desktop gives it the time.
* Arch package: a busy computer could make the build fail, because of tests that run
  in real time.

## 0.1.0 (2026-12-27)

The first release.

### Recording

* The whole primary monitor, at its own resolution and a constant frame rate, kept in
  memory until you save a clip. Nothing is drawn on the screen.
* On Linux straight from the graphics driver, or through the desktop's portal. On
  Windows with Desktop Duplication.
* Encoding on NVIDIA, AMD and Intel GPUs, or on the processor. With several GPUs the
  graphics card is used.
* A track with everything, so that any player plays all of it, and separate tracks for
  the game, the microphone and applications of your choice.

### Saving

* Alt+F10, or a shortcut of your choice; a button, the tray icon, or
  `trophy-clips save`.
* "Efficient" compresses with the processor, with few threads and on the part of it
  that games do not use; "Instant" keeps what the GPU recorded. Both respect a size
  limit.
* H.265 by default, or AV1 or H.264.
* Clips saved in a row fit together without a seam.
* Files are named after the game, with a folder for each.
* A clip that cannot be written, on a full disk for instance, stays in memory until
  it can.

### Sharing

* A window to trim a clip, choose its tracks and their volume, and get a link that
  plays in Discord. No account needed.
* Links are remembered, and used again while they work.

### Packages

* An installer for Windows, and a PKGBUILD for Arch Linux.
