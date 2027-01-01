# How Trophy works

This page follows a clip from your screen to a link you can send. Each picture comes with a few
plain sentences; the *For the curious* parts have the details, and can be skipped.

## The whole idea

Trophy records all the time, but only into memory, and always throws away the oldest part.
When you press save, it keeps what is there and makes a file of it.

```mermaid
flowchart LR
    A["Your screen<br/>and sound"] --> B["Quick recording<br/>on the graphics card"]
    B --> C[("Memory:<br/>the last 2 minutes")]
    C -->|"too old"| D["Forgotten"]
    C -->|"you press save"| E{"How do you<br/>save?"}
    E -->|"Instant"| F["Keep it as<br/>it was recorded"]
    E -->|"Efficient"| G["Compress it again,<br/>slowly and well"]
    F --> H["Clip on<br/>your drive"]
    G --> H

    classDef you fill:#f6c945,stroke:#8a6d00,color:#1b1b1b
    classDef mem fill:#7cc4ff,stroke:#1f5f99,color:#1b1b1b
    classDef done fill:#8fdc9a,stroke:#2b7a38,color:#1b1b1b
    class E you
    class C mem
    class H done
```

Nothing is written to your drive until you save. For how much memory that takes, see
[the settings](docs/SETTINGS.md#memory). How long the memory reaches back is up to you
("Clip length").

## 1. Recording

Video and sound take separate ways, and meet in memory. A video is a row of still images, the
*frames*: 60 or 120 of them a second, for example.

```mermaid
flowchart TD
    subgraph P["Video"]
        direction TB
        A["Take the finished frame<br/>from the main monitor"] --> B["Prepare its colours<br/>(HDR becomes normal, KDE's dimming is undone)"]
        B --> C["Give it its place in time,<br/>on an even grid"]
        C --> D{"Is every<br/>place filled?"}
        D -->|"yes"| F["Encode it on the<br/>graphics card, fast and<br/>with a lot of data"]
        D -->|"no, the screen<br/>stood still"| E["Repeat the last frame"]
        E --> F
        D -->|"no, the computer<br/>was too busy"| G["Leave a gap,<br/>filled when saving"]
    end
    subgraph S["Sound"]
        direction TB
        H["Listen to each program<br/>and the microphone"] --> I["Sort them into tracks:<br/>mix, game, mic, your own"]
        I --> J["Encode each track<br/>on its own"]
    end
    F --> K[("Memory")]
    J --> K
    K --> L{"Older than the clip length,<br/>or more than the memory allowed?"}
    L -->|"yes"| M["Drop the oldest seconds"]
    L -->|"no"| N["Keep"]

    classDef mem fill:#7cc4ff,stroke:#1f5f99,color:#1b1b1b
    class K mem
```

The recording is large on purpose. Memory is quick and gets used again and again, so Trophy can
record almost without loss, and that costs a game very little: the graphics card has a part
of its own for encoding video.

<details>
<summary><b>For the curious</b></summary>

* **Places in time.** Clips have a constant frame rate, because video editors expect one. (An Instant clip in which
  frames are missing keeps the gaps: the frame before is shown for longer.) Each
  frame goes to the slot its time belongs to. If two fall into one slot, one is enough.
* **Keyframes.** Most encoded frames only say what changed since the one before. Every two
  seconds there is a *keyframe*, which is complete on its own. A clip can only start at one, so
  the memory always drops everything up to the next keyframe.
* **Which encoder.** The first that works: NVIDIA's, AMD's or Intel's, else the processor (x264).
  For "Efficient" it is AV1 where the card has it, else H.265, else H.264: nobody sees that format, so the one that looks best
  at its size wins. For "Instant" it is H.265 first, because then the recording is the clip, and some editors cannot open AV1.
* **Peaks.** The encoder may take half more than its aim for a while, but only as much as the memory can hold for a whole clip.
* **With an NVIDIA card on Windows**, frames go through memory and reach the encoder through CUDA. An experiment in the settings leaves them
  on the card, with Direct3D 11 and without CUDA, which may cost games less. Trophy checks the first frame, decodes some of its own video
  after 10 seconds, and goes back if something is wrong.
* **The game track** takes the programs on your list and the games that Trophy [knows](data/programs.txt). While your list is empty, it is everything but
  chats, browsers, players and the like.
* **The mix** is track 1, since most players only play the first one. It is everything you hear
  and the microphone, recorded apart and then added up, so that what you hear does not change when a recording starts.
* **When the graphics card is busy**, frames wait for the encoder: half a second of them, and at most 256 MB, or less
  where they stay on a graphics card with little memory. Only
  what does not fit is left out. (With VAAPI, which AMD and Intel use on Linux, 6 frames.)
  When three quarters of that are taken, frames in which nothing changed are no longer encoded, until most are gone:
  a gap shows the frame before for longer, which looks the same. And clips that are being compressed leave the card
  alone for five minutes, see [below](#4-inside-efficient).
* **Other recorders** and streams use the same part of the graphics card. Trophy looks every two minutes who does, and its window
  says so if there is one.
* **Another resolution.** If a game changes the screen's, an encoder for the new size takes over.
  A clip from around then becomes two files, with nothing lost in between.

</details>

## 2. You press save

This takes a moment only. Recording goes on, and the next clip starts with the very next frame, so clips
saved in a row fit together without a seam.

```mermaid
flowchart TD
    A(["You press the shortcut"]) --> B{"Can the folder<br/>be written to?"}
    B -->|"no"| X["Say so. The footage<br/>stays in memory until<br/>it is too old"]
    B -->|"yes"| C["Make the cut:<br/>the next frame starts<br/>a new recording"]
    C --> D{"Are 16 clips<br/>waiting already, or are drive<br/>and memory full?"}
    D -->|"yes"| X
    D -->|"no"| E["Take everything<br/>before the cut<br/>out of the memory"]
    E --> F["Name it after the game in<br/>front, or the one left up<br/>to 30 seconds ago"]
    F --> G[/"Line of waiting clips"/]
    G --- S[("A copy on your drive<br/>until the clip is done")]
    G -->|"one at a time"| H["Save it: Instant or Efficient"]
    C -.->|"meanwhile"| R["Recording goes on, with a<br/>lower bitrate if the line<br/>takes too much room"]

    classDef you fill:#f6c945,stroke:#8a6d00,color:#1b1b1b
    classDef bad fill:#ff9d8a,stroke:#a33a24,color:#1b1b1b
    class A you
    class X bad
```

<details>
<summary><b>For the curious</b></summary>

* **The cut.** The encoder is told to make its next frame a keyframe. Everything before it belongs to
  this clip, everything from it on to the next. Sound is cut at the same time, to the sample.
* If the cut does not work out in time, the two clips overlap instead. Losing footage between them
  would be worse.
* **A sound** tells that the clip has been taken, or that it was not. As the mix has everything you hear, it is at the
  start of the next clip there, but on no other track.
* **Closing Trophy** ends the recording at once. The program that recorded goes on with the clips, without a window, and
  ends when they are done. You can record again meanwhile: only one clip is compressed at a time, whoever saved it.
* **The copy on the drive** is what was recorded, not compressed again. It is written 3 seconds after you save,
  if the clip is not done by then, at 500 MB a second at most, and deleted when the clip is done. If the power goes
  off, Trophy crashes or the computer is turned off, the next start finds it and goes on, whether you record then
  or not. Every piece has a checksum: if the last ones did not get onto the drive, the clip is a little shorter.
  It is in a hidden folder next to your clips, `.trophy-queue`, as that is the drive you chose for them. If there is no room, or the
  drive is unplugged, it goes to Trophy's own folder. If you choose another folder for clips, Trophy still finds those that wait in the old one.
* **Memory.** There is one limit, by default a sixteenth of the computer's memory. The recording gets what it needs, up to half.
  Every few seconds Trophy looks at how much it takes in all, compressing included. If that is more than the limit, waiting clips
  leave the memory, the newest first, and stay on the drive.
* **A long line** may take a quarter of the free space on your drive. When there is room for fewer than three more clips,
  the next one is recorded with 70% of the bitrate, and with 50% when it gets tighter, until the line is shorter. A
  second encoder is started for that while the first goes on, and takes over exactly at the cut, so nothing is missing between
  two clips. In a test with Apex Legends, 70% cost the finished clip half a point of 100 (VMAF). Such a clip has a sound of its own.
* **Does that wear out an SSD?** Hardly: 16 clips of an evening at 1440p and 120 fps, almost lossless, were 59 GB, and
  common drives of 1 TB are made for 600,000 GB. At 1080p and 60 fps a clip of a minute is 0.4 GB.
* A clip that made Trophy crash twice while it was compressed is saved as it was recorded. So is one during which it ended four
  times in another way, such as in the Task Manager or by a power cut.
* With `discard = 0` nothing is taken out, so clips may show the same moment twice.

</details>

Two clips saved in a row, put end to end in a video editor:

![Clip 2 starts with the frame right after the last one of clip 1, and the sound is cut at the same moment](data/how/seam.svg)

## 3. Instant or Efficient

The difference is **who does the final compressing, and when**.

```mermaid
flowchart TD
    A["A clip from the line"] --> B{"Your setting"}

    B -->|"Instant"| C{"Over the<br/>size limit?"}
    C -->|"no, as usual"| D["Take the recording as it is"]
    C -->|"yes"| E

    B -->|"Efficient"| E["Compress it again<br/>on the processor"]

    D --> F["Write the file"]
    E --> F
    F --> G{"Did that work?"}
    G -->|"yes"| H(["The clip is on your drive"])
    G -->|"no: drive full<br/>or unplugged"| I["Keep it in memory,<br/>try again later"]
    I --> F

    classDef done fill:#8fdc9a,stroke:#2b7a38,color:#1b1b1b
    classDef inst fill:#ffd9a0,stroke:#9a6200,color:#1b1b1b
    classDef eff fill:#cdb8ff,stroke:#5b3aa8,color:#1b1b1b
    class H done
    class D inst
    class E eff
```

| | Instant | Efficient |
|---|---|---|
| Final work done by | the graphics card, while you play | the processor, after you save |
| Time per frame | a few thousandths of a second | as long as it needs, within a limit |
| Ready after | about a second | minutes |
| For the same size | looks less good | looks clearly better |
| What is in memory | the clip itself, already at its final size | an almost lossless recording |

The graphics card has to finish every frame before the next one arrives, so it cannot look for
the best way to store it. The processor can, once there is no hurry. For a clip of 2 minutes:

![How long saving a clip of two minutes takes: Instant about a second, Efficient up to about 10, 6 or 2 minutes](data/how/time.svg)

## 4. Inside "Efficient"

The goal: the best quality that fits your size limit, in reasonable time.

```mermaid
flowchart TD
    A["Take 8 short pieces<br/>from all over the clip"] --> B["Compress only those"]
    B --> C{"Would the whole clip<br/>fit the size limit?"}
    C -->|"no"| D["Aim for a bit<br/>less quality"]
    D --> B
    C -->|"yes"| E{"Would it be done<br/>in time?"}
    E -->|"no"| F["Take a faster way<br/>to compress"]
    F --> B
    E -->|"yes"| G["Compress the whole clip,<br/>a few seconds at a time, and<br/>adjust to the room that is left"]
    G --> H{"Does it<br/>really fit?"}
    H -->|"no"| I["A bit less quality"]
    I --> G
    H -->|"yes, and it uses<br/>80% of the limit, or looks<br/>as good as you asked"| K["Done: write the file"]
    H -->|"yes, but there is<br/>much room left"| J{"Time for<br/>another try?"}
    J -->|"yes"| L["A bit more quality"]
    L --> G
    J -->|"no"| K

    classDef done fill:#8fdc9a,stroke:#2b7a38,color:#1b1b1b
    classDef test fill:#cdb8ff,stroke:#5b3aa8,color:#1b1b1b
    class K done
    class A,B test
```

The processing level is about the work, not about the size: all three aim for the same quality, and stop at the same size limit. With more work,
the same number of megabytes shows more.

| Processing level | Looks, at the same size | May take, for a clip of 2 minutes |
|---|---|---|
| High | best | 6 times its length: 12 minutes |
| Medium | very good | 2.5 times: 5 minutes |
| Low | good | 1.5 times: 3 minutes |

These are limits, not goals: a clip that is done sooner is done. The size limit is stronger than the
time, and a slow computer may need longer even in the fastest way. The resolution is never
lowered, and no frame is left out.

<details>
<summary><b>For the curious</b></summary>

* **Quality is a number**, the CRF: lower looks better and takes more space. Each format has its own
  scale. Every level begins at 19 for H.265, 18 for H.264 and 24 for AV1, and only goes up from there if
  the clip would not fit.
* **The guess.** 8 pieces of 96 frames, spread over the clip, tell how large it gets and which parts of it are hard: a fight takes
  many times what a menu does. Clips that are too short for this
  go straight to the first try. On a slow computer a look stops as soon as it is clear that this way takes too long.
* **Using the room.** A guess is never exact, so the clip is compressed in parts of 5 or 10 seconds. After each one,
  the next gets a little more or less quality, one step of the CRF at a time, so that the file comes out just under the limit.
  If it does not fit after all, the next try knows what every part took, and plans with that.
* **A faster way** is the encoder's preset: it tries fewer ideas for each frame. On a recording of
  Apex Legends, one step faster cost AV1 about 1 of 100 points of quality (VMAF) at the same size. High, Medium and Low begin with
  presets 6, 7 and 9 of AV1, and take faster ones where the time would not do. With High, AV1 also takes
  a slower one if there is time and the limit costs quality.
* **A game comes first.** This runs at the lowest priority, on a small part of the processor: one core of
  eight, or the half that games do not use where there are two with a cache each, or the small cores where there are some.
* **Reading the recording** is the graphics card's work, if it can. While it does not keep up with the recording that goes on, the
  processor does that too, from the next keyframe on. The frames are the same.
* **Gaps** from recording are filled here, by repeating frames, so the frame rate is constant.
* **Sound** stays as it was recorded, unless it would take more than a fifth of the size limit.
* If compressing fails altogether, the clip is saved as it was recorded.

</details>

## 5. Sharing a clip

This is a separate window, and nothing leaves your computer before you press "Get a link".

```mermaid
flowchart LR
    A["Choose the part<br/>and the sound"] --> B(["Get a link"])
    B --> C{"Shared exactly<br/>this before?"}
    C -->|"yes, and the link<br/>still works"| G["The same link again"]
    C -->|"no"| D["Make a copy of that part,<br/>under 200 MB"]
    D --> E["Upload it to Catbox,<br/>under a neutral name"]
    E --> F["A link for Discord,<br/>and a plain one"]

    classDef you fill:#f6c945,stroke:#8a6d00,color:#1b1b1b
    classDef done fill:#8fdc9a,stroke:#2b7a38,color:#1b1b1b
    class B you
    class F,G done
```

Your clip itself is never changed.

## 6. When something goes wrong

Trophy keeps a diary on your computer, all the time, because most problems happen once, in the middle of a
game, and nobody can say later what happened. Nothing of it is sent until you send it.

```mermaid
flowchart LR
    R["The recorder:<br/>every clip, encoder,<br/>lost frames, errors"] --> D[("The diary<br/>on the drive")]
    W["The windows:<br/>what was pressed,<br/>what failed"] --> D
    H["A look every 2 seconds:<br/>memory, processor, drive,<br/>is it still recording?"] --> D
    X["A crash:<br/>where in the program"] --> D
    D --> S(["Share log"])
    P["Your computer: processor,<br/>graphics cards, drivers,<br/>blue screens on Windows"] ---> S
    S --> F["One .log file<br/>in your Documents"]

    classDef you fill:#f6c945,stroke:#8a6d00,color:#1b1b1b
    classDef done fill:#8fdc9a,stroke:#2b7a38,color:#1b1b1b
    class S you
    class F done
```

If the computer goes off or Trophy is ended by force, the diary stops in the middle. The next start sees that and
notes when it was last heard of, and how much memory it had then.

<details>
<summary><b>For the curious</b></summary>

* **On the drive**, not only in the system's memory: it is written through within 2 seconds, so that a blue screen
  leaves the lines before it.
* **Memory and load** are written down every 10 minutes, every minute while clips are being saved, and at once
  when memory grows by a quarter and more than 1 GB.
* **Warnings** come when less than 7% of the computer's memory is free, when Trophy has more than 8 GB
  that its recordings do not explain, when less than 2 GB are free for clips, and when no frame was
  recorded for 5 seconds.
* **In the report** each clip is a line: when it was asked for, how many were before it, how long it waited and
  worked, how many tries it took, how large it became, and how it ended.
* **Left out** are your name, the folder for clips, links of shared clips, serial numbers, and titles of
  windows that are no games. The names of games and clips are in it.
* The diary takes 4 MB at most: two files, of which the older one is replaced.

</details>

## 7. A new version

On Windows, Trophy updates itself. What matters most: never while it records.

```mermaid
flowchart LR
    A["Once a day, while<br/>nobody plays: ask GitHub"] --> B{"Newer?"}
    B -->|"no"| Z["Nothing to do"]
    B -->|"yes"| C["Download the<br/>installer"]
    C --> D{"Signed<br/>by us?"}
    D -->|"no"| X["Throw it away"]
    D -->|"yes"| E["Keep it until Trophy<br/>is opened again, or you<br/>press Update now"]
    E --> F{"Recording, or<br/>clips not done?"}
    F -->|"yes"| E
    F -->|"no"| G["Install, and start<br/>the new version"]

    classDef bad fill:#ff9d8a,stroke:#a33a24,color:#1b1b1b
    classDef done fill:#8fdc9a,stroke:#2b7a38,color:#1b1b1b
    class X bad
    class G done
```

If it does not work once, Trophy does not try that version again by itself. Your settings, your clips, and those that wait on the drive stay as they are.

## Where this is in the code

| Step | Files in `src/` |
|---|---|
| Screen and sound | `platform/linux`, `platform/windows` |
| Recording, the cut, the line of clips | `core/recorder.c` |
| Encoders for recording | `core/venc.c`, `core/atrack.c` |
| Memory | `core/ring.c` |
| Efficient | `core/compress.c` |
| Writing files | `core/mux.c` |
| Names | `core/name.c` |
| Sharing | `share/` |
| Updates | `gui/update.cpp` |
| The diary and the report | `core/diary.c`, `core/health.c`, `gui/report.cpp` |
