# Every setting

You do not have to change any of them. [What to choose](../README.md#just-tell-me-what-to-choose) has the short version.
Most changes apply the next time you start recording.

## Video

| Setting | What it does | Normally |
|---|---|---|
| **Saving** | *Efficient* compresses a clip well after you save it, which takes a few minutes. *Instant* keeps what the graphics card recorded: done in a second, but larger or less good. [More about that](../README.md#instant-or-efficient) | Efficient |
| **Clip length** | How far back a clip goes. Longer takes more memory. | 60 seconds |
| **Frame rate** | How smooth the video is. Most videos have 60. 120 is good for slow motion. | 60 |
| **Lighter** | Only there if no graphics card can record. Takes less of your processor, for a slightly softer image. | off |
| **Buffer codec** | The format of the recording in memory. The saved file does not depend on it. Automatic takes the best your graphics card has. With Instant it is called **Codec**, and is the format of the file too. | Automatic |
| **Saved codec** (Efficient) | The format of the file. *H.265* is small and opens in video editors. *AV1* is smallest, but some editors cannot open it, Premiere Pro among them. *H.264* opens everywhere, and is the largest. | H.265 |
| **Processing level** (Efficient) | How hard Trophy works on a clip. More work looks better in a file of the same size, and takes longer: High up to about 6 times the length of the clip, Medium 2.5 times, Low 1.5 times. Slow computers may need more. | Medium |
| **Keep files under** | No clip gets larger than this. The longer the clip, the worse it looks at the same size. | No limit |
| **Memory limit** | See [below](#memory). | Automatic |
| **Record without CUDA** | Only on Windows with an NVIDIA card. See [below](#nvidia-record-without-cuda). | off |

**One thing to avoid:** Instant together with a small "Keep files under", such as 10 MB. Instant cannot make a clip smaller
afterwards, so everything has to be recorded in poor quality from the start. For small files, take Efficient.

### Memory

![Memory that Trophy takes, on a computer with 16 GB](../data/how/memory.svg)

"Memory limit" is the most that Trophy should take. *Automatic* is a sixteenth of your computer's memory, and a number may be up to a
quarter.

* **With Efficient**, the recording gets what it needs to look almost lossless, up to half of the limit. Clips you saved wait in memory while there is
  room, and otherwise on your drive. The one being compressed stays in memory and needs another 1 to 3 GB until it is done.
* **With Instant**, all of it is for the recording, which becomes the file. With a number, clips look as good as fits, and files are larger.

A larger number helps with clips of more than a minute, at 1440p and 120 fps, or if you have only 8 GB. The settings tell what would be enough.
Want it to take less? Choose a shorter clip or a smaller number.

### NVIDIA: record without CUDA

An experiment. Normally Trophy fetches each frame from your NVIDIA card into memory and hands it back through CUDA, which can cost a game
some of its frames when the card is busy. With this option frames stay on the card all the way, with Direct3D 11. (If your screen is
connected to another graphics card, as in many laptops, they still go through memory, but without CUDA.) After ten seconds Trophy checks its own video. If something is wrong with it, it starts again
the usual way by itself, and the settings tell you.

**If you try it, you can help:** play the same game for a while with the option on, and for a while with it off, on two days each if you can. Then
press "Share log" and [send us the file](https://github.com/SoWhatsGit/trophy-clips/issues/new/choose). It says how many frames your
games showed either way.

## Audio tracks

*Single track* is everything you hear and your microphone in one. *Separate tracks* also keeps them apart, for editing:

1. **Mix**: everything together. Video players only play this one.
2. **Game**: the programs you add to the list. While the list is empty, it is everything except chats, browsers and players.
3. **Microphone**.
4. Whatever you add, such as Discord or your music.

## Files and shortcut

| Setting | What it does | Normally |
|---|---|---|
| **Folder** | Where your clips go. Those that are not done yet wait there too, in the hidden folder `.trophy-queue`, so choose a drive with some room. | `Videos/Clips` |
| **File names** | What clips are called. | game, date, time |
| **Subfolders** | Puts the clips of each game in a folder of their own. | one per game |
| **Save with** | The keys that save a clip. | Alt+F10 |
| **Play a sound when a clip is saved** | Two rising notes: you have the clip. The same, but out of tune: you have it, but with a little less quality, because so many clips are waiting. Two falling ones: that did not work, for example because the drive is full. | on |
| **Start recording when I log in** | Trophy starts with your computer, so that you cannot forget it. Turn off ShadowPlay and other instant replay software then. | on Windows as you chose when installing, else off |
| **Update Trophy automatically** (Windows) | Asks GitHub once a day for a new version, downloads it while you are not playing, and installs it the next time Trophy opens. Never while you record. | on |
