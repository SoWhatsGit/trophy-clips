# Trophy

**Something great just happened in your game? Press Alt+F10, and the last minute is a video.**

Trophy records your screen all the time, but only remembers the last bit. Nothing is written to your drive until you
ask for it, and nothing is ever drawn over your game. Free, open source, for Windows and Linux.

<p align="center">
  <img src="data/screenshots/window.png" width="480" alt="The main window while recording: 97 of 120 seconds in memory, and a button to save a clip">
  <br><br>
  <img src="data/screenshots/share.png" width="720" alt="Trim and share: a clip with a part marked on its timeline, a volume for each sound track, and a button to get a link">
</p>

## Get started

1. **Download it** from the [releases](https://github.com/SoWhatsGit/trophy-clips/releases/latest):
   * **Windows** 10 or 11: `trophy-clips-setup-….exe`. Windows may warn you, because Trophy has no paid certificate: click
     "More info", then "Run anyway".
   * **Debian, Ubuntu, Fedora:** the `.deb` or `.rpm` for your release. [How to install it](docs/ADVANCED.md#installing-on-linux)
   * **Arch and others:** [build it](docs/BUILDING.md).
2. **Press "Start recording"** and play. You do not have to change any setting.
3. **Press Alt+F10** when something was worth keeping. Two rising notes tell you that Trophy has it, and a few minutes later the
   video is in `Videos/Clips`. You can go on playing.

To send a clip to somebody, press **"Trim and share"**: cut out the best part, and get a link.

## Instant or Efficient?

That is the first setting, "Saving". **If you are not sure, leave it on Efficient.**

Think of packing a suitcase. *Instant* throws everything in: done at once, but you need a big suitcase.
*Efficient* folds every shirt: it takes a while, but the same things fit into a much smaller one.

| | Instant | Efficient |
|---|---|---|
| Who does the work | your graphics card, while you play | your processor, after you save |
| Your clip is ready | after about a second | after a few minutes, while you go on playing |
| One minute takes about | 300 MB | 150 MB |
| In a file of the same size it looks | worse | **better** |
| Good for | a quick look, slow computers | sending, keeping, editing |

<sub>Sizes without a limit, for a fast shooter at 1440p and 60 fps. Calm games take less with Efficient.</sub>

With Efficient you also choose **how hard Trophy works on a clip**, the "Processing level". That does not make the file larger or smaller: it
decides how good it looks, and how long you wait.

| Level | Looks | Ready after, for a clip of one minute |
|---|---|---|
| High | best | up to about 6 minutes |
| Medium | very good | up to about 2½ minutes |
| Low | good | up to about 1½ minutes |

**How large a clip may get** is up to one setting alone, "Keep files under". Without it, a clip takes what it needs to look very good.

## Just tell me what to choose

| I want… | Set this |
|---|---|
| it to just work | nothing, it is ready |
| to send clips in a chat | "Keep files under": the limit of the chat, such as 10 MB. Or press "Trim and share" for a link |
| clips to edit later | Processing level: High |
| small files that look good | Saved codec: AV1, and a limit under "Keep files under" |
| clips to be ready at once | Saving: Instant |
| it to run on an old computer | Clip length: 30 seconds, Frame rate: 30, Saving: Instant |

[Every setting, explained](docs/SETTINGS.md)

## Questions

**Does it slow down my game?** It is made not to. Your graphics card has a separate part for recording video, and saving
takes only a small part of your processor and gives way to the game. If you do notice it on an older computer, take Instant.
Do not run a second recorder next to it, such as OBS or ShadowPlay: both would share that part of the graphics card.

**Why does it use so much memory?** Because the last minute has to be somewhere, and memory does not wear out like a drive. Normally Trophy
stays within a sixteenth of your computer's memory, plus 1 to 3 GB while it compresses a clip. At 1080p and 60 fps the
recording takes about 0.6 GB, and does not grow while you play. ["Memory limit"](docs/SETTINGS.md#memory) changes that.

**What if the power goes off, or I close Trophy too early?** Clips you saved are safe. They are finished in the
background when you close Trophy, and the next time you open it if the computer went off.

**Can I edit the clips?** Yes, they are made for that. The game, your microphone and anything you add have a sound track each, so
that you can take out a song or a friend later. Clips saved one after the other fit together without a gap.

**Does it update itself?** On Windows, yes: it asks GitHub once a day, and installs a new version the next time you open Trophy. Never while you
record. You can turn that off. On Linux, install the newer package.

**What does it send?** Nothing, except:

* on Windows, that daily question to GitHub, which says nothing about you but your version of Trophy;
* a clip, if you press "Get a link". It goes to [Catbox](https://catbox.moe/faq.php), without its name, and **anyone with the link can
  watch it**. [More about links](docs/ADVANCED.md#trimming-and-sharing)

**Something is wrong. What do I do?** Press **"Share log"** in Trophy's window, and
[tell us](https://github.com/SoWhatsGit/trophy-clips/issues/new/choose) what happened, with the file it makes. Your name and the folder for
clips are left out of it, but the names of games and clips are in it, so have a look first.

## Where it works

Trophy is young. What has been tried so far:

| | NVIDIA | AMD | Intel |
|---|---|---|---|
| **Windows** 10 (version 2004) and 11 | works | works | not tried |
| **Linux** (PipeWire) | works | works | not tried |

Without a graphics card that can record, the processor does it. If you have something that nobody has tried, we would like to
[hear how it went](https://github.com/SoWhatsGit/trophy-clips/issues/new/choose).

## More

* [Every setting](docs/SETTINGS.md)
* [How it works](HOW-IT-WORKS.md), step by step, in pictures
* [Command line, sound tracks, file names, Linux details](docs/ADVANCED.md)
* [Building it](docs/BUILDING.md)
* [What changed](CHANGELOG.md) · [Security](SECURITY.md)

## License

Copyright (C) 2026 SoWhatsGit. Trophy is free software under the [GNU General Public License](LICENSE), version 3 or, at your
option, any later one. It comes without any warranty. The Windows version comes with FFmpeg, Qt and the LLVM runtime, which
have licences of their own: see its folder `licenses`, or [data/licenses](data/licenses).
