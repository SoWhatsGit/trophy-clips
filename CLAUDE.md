# Trophy

Replay buffer for Windows and Linux: keeps the screen in memory, saves a clip on
demand. README.md is for everybody, docs/ has the details, HOW-IT-WORKS.md the design; this is what else to know.

The philosophy comes from years of making videos: a clip must be good material in
an editor later. A song or a call in the background must not ruin it, and clips
saved in a row must fit together. Decide open questions by that.

## Next

Take out what is done.

1. Recording stalls. An evening on Windows (0.1.5, 28 December 2026, 7950X3D, RX 9070 XT, 1440p120, AMF) lost
   4394 frames in 2.5 hours, a third of them while no clip was being saved, and without a word in the diary: the encoder
   took 30 to 110 ms for a frame, a few times 770 to 930, and only 6 frames could wait for it. Since then half a
   second can (`q_most` in `recorder.c`), and it is logged. See with the next diary whether that is enough. It is still 6
   where VAAPI gets its frames through memory (`direct = 0`, or that did not work).
   It was not enough: 0.1.6 on 29 December lost 235 frames in 26 minutes of Apex Legends and 3043 in 21 of Rainbow Six,
   with frames on the card (`direct`), nearly all between 17:22 and 17:26, up to 998 ms for one frame, at 10 frames a
   second for 12 seconds. None of them in a clip that was saved. While behind, frames that only repeat one were encoded
   too (`in_a_hurry` in `recorder.c` ends that: an encoder at 75 a second, with 60 new ones, lost 581 before and 0 now).
   Why it stalls is not known: perhaps the game has the card (hence `ask_priority` in `video.c`, never tried on a real
   card), perhaps its memory is full (the diary says so next to lost frames now). By the diary it was hardly a match: minutes after the last clip, the screen's mode had
   changed twice, new frames and the processor's load were down, and Steam's browser had just made a sound. The diary
   tells now when a game is in front.
   The evening of 29 December with `07071e4` (AV1 at 40 Mbit/s kept as it is, 4 hours, mostly Apex Legends): 336 lost, none in a clip, and all of them
   within 26 s of switching to or from the game, or with no game in front. `ask_priority` was granted, and still single frames took up to
   985 ms. The card's memory was not it (Trophy had 0.3 GB, Windows would have given 16). Not comparable with the day before: another codec, a
   lower bitrate and the priority at once.
   0.2.0 on Windows, 30 December 2026, 2 hours, Apex Legends at 1440p120, AMF: 397 lost, none in a clip. 6 of them with the game in front for longer (one
   frame took 939 ms); the others before the game had started, 20 to 50 s after leaving it, with nothing in front, and as Call of Duty started. 200 Mbit/s
   in AV1 for 25 minutes of it: none lost, the slowest 1 ms in a match, 0.19 of a thread. So the bitrate is not why it stalls. The card's memory is not either
   (0.3 of 16 GB). All three clips were Instant: "Efficient", its queue on the drive, High and the leaner recording have still not run on Windows with 0.2.0.
   The cut takes about 230 ms there, at times 620, and 26 to 100 on Linux; it was so before 0.2.0, and nothing is lost by it.
   Linux, 30 December 2026, R5 Reloaded at 1440p120 with a Discord stream "felt like 30 fps": gpu-screen-recorder was running, too, started by the
   desktop. One video engine (RX 9070 XT) for all: Trophy 66% of it, gpu-screen-recorder 27%, Discord 9%, and then a clip was decoded there as
   well. 89 and 46 frames lost, and about 92 different frames a second in the clip instead of 110. Without that recorder, the same evening: 120 new
   ones a second, none lost. Since then clips are decoded on the processor for 5 minutes when the encoder is behind (`cb_decoder_spare`), told to the program that
   finishes older clips as well (`spare` in `ipc.h`'s other channel), and `usage.c` tells who uses that engine. Its Windows half (the Task Manager's counters)
   never ran on real Windows: see in the next diary "the graphics card's part for video".
   0.2.2 on Windows, 31 December 2026, nearly 5 hours, Apex Legends at 1440p120, AV1 at 200 Mbit/s, 18 clips with Efficient and High: 14256 lost, about
   14000 of them with no game in front (18:08 to 18:32, 21:21 to 21:24), when the encoder made 10 frames a second, each about 104 ms, with only 20% asked of the
   card's part for video. 9 with the game in front for longer than a minute, and none in a clip. Why is not known; 104 ms each time looks like something waits, not
   like work. A clip of 2 minutes took 10 to 11 minutes with High (preset 6), so a line of eight does not get shorter while somebody saves one every 6 minutes.
2. The mouse felt off in Quake Champions with 7 or 8 clips waiting, not with 2 or 3. Clips that wait no longer fill
   the memory (`park.c`; it was 34 GB, and 21.5 on that evening), and `spare_part` came with 0.1.4. Not tried
   with a game yet: measure the worst 1% of a thread like a game's main one, as averages do not show it.
3. NVIDIA cards on Windows without CUDA (`nvidia = d3d11`): a checkbox in the settings, marked experimental, instead of the test version
   there was up to 0.1.5. `trial.h` keeps the check of its own video after 10 seconds, notes whether it works, and measures games with either
   way for the report (section "NVIDIA WITHOUT CUDA"). First report, 0.1.5 on an RTX 5070 Ti at 3440x1440 and 120 fps, 30 December 2026: 4 of 4 starts
   worked, H.264 and H.265, 0 frames lost, the slowest 24 ms; 3 minutes of games, so nothing about their frame rate yet. If more reports say
   the same and nobody complains, it becomes the normal way, with CUDA to fall back on. Linux stays with CUDA: Vulkan would be another
   encoder, with a quality of its own, and was never tried.
   Up to 0.2.1 frames went through memory with it, and that is what the report above is about. Since then they stay on the card, as AMD's do
   (`may_share` in `video.c`, `reads` in `venc.c`; the user, 31 December 2026: one checkbox, CUDA or this, and no test version). It falls back to memory
   (a screen on another card, or a first frame that is off), then to CUDA. **Never ran on an NVIDIA card before it was released**, only its pool of
   textures in Wine. See in the logs of people with one: "NVENC gets its frames ...", what the first frame was off by, frames lost, and the section
   "NVIDIA WITHOUT CUDA", which counts minutes the old way apart. Above all when a leaner recording takes over (`standby`): two NVENC sessions know the
   same textures then, which nobody has tried.
   The same report: an i7-12700K (4 small cores) needed about 40 times the length of a clip for AV1 with preset 6 and 2 threads, the first sample
   alone took the whole time limit, and five clips were lost as Trophy was ended (0.1.5 did not keep them). Hence `ETIMEDOUT` in `sample`
   (`compress.c`) and `cb_saving_threads`. What 4 threads on small cores cost a game was not measured. And NVENC's H.265 took 61 Mbit/s where 40 were
   asked for, over a whole clip, hence `cb_config_peak_kbps`.
   A smaller queue, built on 29 December 2026 and not tried on Windows yet: the recording is 200 Mbit/s at 1440p120, scaled by pixels
   and frame rate (`PLENTY` in `config.c`), at most what fits into half of the memory limit (`cb_config_ring_mb`), and leaner while the line of clips
   takes too much room (`right_percent` in `recorder.c`), for which a second encoder takes over at the cut (`standby`). See in the
   next diary: "an encoder for 70% of the bitrate was ready after N ms", with AMF above all, which has two of them open for a moment then.
4. Frames on the graphics card:
   * Frames stay on the graphics card all the way to the encoder, no copy to memory and back (`direct`, a `card.c` for each
     system). On Linux
     (VAAPI) it ran on the Radeon 610M in the 7950X3D and on the RX 9070 XT with a made-up screen, H.264, H.265 and (9070)
     AV1: every frame right, and at 1440p120 on the 9070 1.9% of a core, not 8.5. The user has recorded Apex Legends
     that way, and it looked good. On 29 December Windows used it on the real 9070, too. Never on Intel. See in the next diary, of Windows above all:
     "reads frames in the graphics card's memory", what the first frame was off by, and frames lost. Then measure
     again, also a game's average and worst 1% of frames with Trophy off and on. NVIDIA: see 3.
5. Later, wished for by the user:
   * macOS, perhaps v0.3.0, rather sooner than later: ScreenCaptureKit for the screen and the sound of
     programs, VideoToolbox to encode. Building it needs a Mac or a cloud one.
   * Perhaps: clips put on the drive back to front (the user, 1 January 2027: a good idea, but not needed for now). After a power cut soon after the
     shortcut only the beginning of a clip is left, and the end is often why people clip. Not always, says the user: with a buffer of 5 minutes it may be
     what happened at its beginning. What helps whichever part matters is to be done sooner, so begin with the wait (`SOON_NS`). A clip of 2 minutes at 200 Mbit/s took 25 to 30 s to get onto a hard
     drive. So in `park.c`: the groups of frames from one keyframe to the next, last one first, and no `SOON_NS` with Efficient. Older versions
     delete files they cannot read, and Windows and Linux may share the folder: give the new files another name than `.waiting-*`, and go on reading the old ones.
6. Never seen on real hardware: a real desktop's shared screen (`capture = portal`), HDR, and the
   Windows code since 0.1.3. On other computers than the 7950X3D: how long saving takes.

Numbers to compare with, all on the 7950X3D with an RX 9070:

* Recording Counter-Strike 2 at 1440p60 on a 240 Hz screen: deathmatch 9% of one core, menu 7%, no
  frame lost, the encoder 29 to 33% busy. To measure again (`tests/stress.sh 30`), Trophy must not be
  running, and `setcap` is needed after every build (the user has to type the password).
* "Efficient" H.265 clips of 31 s of that, 700 MB in memory (VMAF, worst 1%): high 79 MB (97.3, 92.7),
  medium 44 MB (94.0, 87.7), low 21 MB (86.4, 76.5); high within 66 MB: 95.9, within 33 MB: 91.5.
* How low the recording's bitrate may be: 21 s of Apex Legends at 1440p120, recorded with x264 at 322, 213, 144, 95 and 57 Mbit/s, then
  AV1 of 24 MB: VMAF 94.1, 93.9, 93.6, 93.0, 91.5 (worst 1%: 87.2, 87.0, 86.5, 85.8, 83.5). The footage was a clip of 42 Mbit/s
  itself, so fresh footage may need a little more.
* How the recording's bitrate grows at equal quality (x264 with a fixed QP, two busy stretches of 8 s of Apex Legends, from a clip of
  50 Mbit/s): 30 to 60 fps 1.68 times, 60 to 120 fps 1.51, 720p to 1080p 2.1, 1080p to 1440p 1.4. So `PLENTY`, which grows in a straight
  line from 1440p120, is low for slower screens (1080p60 would take 80 to 90 Mbit/s, not 56) and high for faster ones (4K240 perhaps
  600, not 900). The user's decision: at most 200, and 400 from 3840x1080 pixels on (32:9 at 1080p, 21:9 at 1440p, 4K, where
  120 fps would take about 380), whatever is set (`cb_config_most_kbps`).
* The encoder of the RX 9070 (VAAPI, on two busy stretches of 8 s of Apex Legends at 1440p120, shifted by some pixels, as the footage was AV1
  of that card): AV1 takes about 30% less than H.264 for the same PSNR, H.265 hardly less. AV1 at 78 / 107 / 157 Mbit/s: 40.5, 42.7, 45.6 dB, H.264
  at 82 / 114 / 165: 38.8, 40.8, 43.4. The user keeps the most at 200 for AV1, too.
* Saving an AV1 clip of 121 s at 1440p120, under 100 MB: High 404 s, Medium 244 s, Low 104 s. The
  samples were off by 5 to 6%.

## Decided

* C17 for the core and the CLI; C++ only for Qt (Widgets) and where an API needs it.
* No overlays: never draw anything on the screen being recorded.
* Whole desktop, primary monitor, its own resolution. Never scale. If that changes while
  recording, as old games in full screen do on Windows and X11, an encoder for the new
  size takes over (`take_over` in `recorder.c`), and a clip from around then is one file
  for each size (`cb_snapshot_split`), with nothing lost in between.
* A screen in HDR is brought down to normal colours (`nv12.c`, `picture.c`): HDR clips look washed out
  in chats, browsers and most editors.
* Recording must cost close to nothing, on old and slow machines too; quality and small
  files are paid for when saving. Measure changes to it with a moving picture: a still
  desktop hides most of the cost.
* Two notes on a marimba (`data/sounds`) tell that a clip was taken, or was not: in a game nobody sees the window. At once,
  not when it is compressed. That the mix has them too, at the start of the next clip, is fine; no other track does.
* Track 1 is the mix, because players only play the first track. Then game, mic,
  and what the user adds.
* The app is "Trophy"; programs, package and folders are `trophy-clips`
  (`trophy` is taken on the AUR). The C prefix `cb_` is internal and stays.
* "Efficient" (processor) is the default way to save, "Instant" (GPU) the other.
  A size limit always holds, whichever is used.
* The settings show only what goes with the way to save: Instant has codec, size limit and memory limit; Efficient buffer codec, saved
  codec, processing level, size limit and memory limit.
* 1440p at 120 fps is the high end to design and measure for (the user, 30 December 2026). Faster screens work as well as they do: 4K at 240 fps
  would perhaps be too much for the encoder, too.
* One memory limit (`memory_mb`, automatic: a sixteenth of the computer's, the user's choice "for now", with a number up to a quarter; `cb_config_most_mb`), and never a
  second value in the file: what goes where follows from the way to save. Instant has no queue, so all of it is for the recording.
  With Efficient the recording gets what almost lossless takes, up to half (`cb_config_ring_mb`), because the clip at work stays in
  memory and may be as large. Waiting clips have no share of their own: they leave the memory when the whole program, compressing
  included, takes more than the limit (`let_go` in `recorder.c`). The clip at work and its 1 to 3 GB may exceed it, and the window
  says so. `max_mb` and `queue_mb` of older versions are read, never written.
* The processing level (High, Medium, Low; `balanced` and `small` in the file) is how hard Trophy tries, and nothing else: all three aim for the same
  CRF, and the size limit alone decides the size (the user's goal from the start; until 0.2.0 each had a CRF of its own, wrongly). They begin with AV1
  presets 6, 7 and 9 (`level` in `compress.c`). `save_effort` and `save_passes`
  are only in the file and the CLI.
* Saving with "Efficient" may take 6 times as long as the clip with High, 2.5 times with Medium, 1.5 times
  with Low, so that AV1 at 1440p120 gets presets 5, 7 and 9 on the 7950X3D. These are limits, not goals. If it would
  take longer, a faster preset, chosen before it starts, never fewer pictures or pixels. The
  size limit wins over the time. If the fastest preset is too slow, it takes what it takes.
* Updates (Windows, `gui/update.cpp`) are automatic, but **never installed while something is recorded** or clips are being finished: only when Trophy
  opens, before it records, or with "Update now", which is off meanwhile. The installer looks once more (`--idle`) and gives up rather than stop
  anything. Nothing is downloaded while a game is in front. Linux has packages.
* `data/programs.txt` says which programs are games and which are not (the user, 31 December 2026). It is built in, so no names in the code: add what turns up in
  logs, but never whose. Known games are on the game track whatever is in the pool. They are never put into the pool: that would no longer be empty, and
  games nobody knows would lose their track.
* While the pool `games` is empty, the game track takes everything but chats, browsers and players (`cb_name_no_game`): a call must not end up in it.
* Clips are compressed right when they are saved, never put off until the game ends.
* The recording never takes more than an eighth of the computer's memory (a quarter for Instant with a number), and a 32nd without a number. The bitrate for almost
  lossless is the other limit, on every computer.
* Rather clips with a bit less quality than a refused one: when many wait, the next is recorded with a lower bitrate, has a
  sound of its own (the rising notes out of tune, `leaner.wav`) and a line in the diary. No extra pass on the processor
  to make waiting clips smaller: slow computers have no time for that.
* Stopping or quitting ends the recording at once; the clips go on without a window or a terminal. The recorder's own
  program does it (`finish_clips` in `main.c`), so that nothing starts over, on a channel of its own (`ipc.h`), and
  a new recorder may run meanwhile. Only one program compresses at a time (`take_turn`). It ends early only if the
  computer goes off (SIGTERM) or for the installer (`leave`): the clips are on the drive.
* The queue is in `.trophy-queue` in the clips' folder (the user, 30 December 2026): people choose a drive with room for clips, and cleaning programs empty
  caches. The cache folder is only for when that does not work. `queues` in there lists the folders that had one, for when somebody chooses another.
* Every saved clip is on the drive until it is done (`park.c`), to survive a power cut, a crash or being killed; opening
  Trophy goes on with them at once (`trophy-clips finish`, `finishOld`). That comes before sparing the SSD. The memory
  limit only decides how many of them are in memory as well.
* With "Efficient" and `codec = auto`, the recording is AV1, else H.265, else H.264 (the user, 30 December 2026): no editor ever opens it.
  AMD's RX 7000 encodes AV1 only in blocks of 64x16, and 1080p with 1082 lines (never seen here; an RX 9070 makes 1080). Compressing cuts
  that off (`drain_decoder` in `compress.c`); an instant clip has it in the video, and the file says what to leave out (`real_size` in
  `mux.c`), which FFmpeg follows and mpv 0.42 does not, in MP4.
* Clips are H.265 by default, both ways: Premiere Pro cannot open AV1, and H.264 is
  larger. AV1 is a choice.
* Clips are named after games only, never a browser or other programs. A game is what
  is in the pool `games`, is known as one, or fills the screen and is not known as something else (`data/programs.txt`). Its
  name is the window's title: `hl.exe` and `hl2.exe` are many games.
* Clips saved in a row have no seam: saving makes the encoder start afresh with the
  next frame (`cut` in `recorder.c`), and sound is cut to the sample (`mux.c`). If
  that fails they must overlap: lost footage between two clips is the worst case.
* Sharing: only Catbox, no account. Every copy is made to fit its 200 MB
  (`kLargestUpload`), and the window says when that would show (`suffers`).
  The real file name is never sent. Copies stay in
  `/tmp/trophy-clips-UID` (or `%TEMP%\trophy-clips`) until the last of Trophy's
  windows and the tray icon are gone (`copies.h`); the trim and its link are
  remembered.
* The link people get is for Discord, through x266.mov (`discordLink`); in a browser
  that page shows no video, so the plain link has its own button. Remember and
  check only the plain one.

* Clips have a constant frame rate, for video editors; no option for a variable one.
  What the recorder had to skip is filled when compressing, so with "Efficient". "Instant" is instant (the user, 31 December 2026): it never compresses because of
  gaps, however large, but shows the frame before for longer. Until 0.2.0 one missing frame sent the whole clip to the processor, for minutes. Only a size limit
  still does. Who wants the most presentable footage takes "Efficient".
* What somebody ends by force stays off until they start it or log in again (the user, 31 December 2026), and only saved clips are finished:
  `cb_ended_by_force`, by the exit code on Windows (1 is the Task Manager's, so a recorder that fails while recording returns 4). Not tried with the real Task Manager yet.
* The window starts a recorder that crashed again (`recorderGone`), and tells by a dot on
  the tray icon, never a pop-up. The recorder's log has the line "stopped" if it was meant
  to end.

## Build and test

    cmake -B build-rel -DCMAKE_BUILD_TYPE=RelWithDebInfo && cmake --build build-rel -j2
    ctest --test-dir build-rel
    cmake -B build -DTROPHY_SANITIZE=ON     # the same tests, memory-checked

* `core`, `nv12` (`picture` on Windows), `compress`, `pipeline`, `stall`, `seam`, `finish`, `share` and `gui`; about three
  minutes in all. `finish` runs the real recorder with drawn frames (`tests/drawn.c`) and stops and kills it; for trying
  things by hand, that program needs no screen. `pipeline`, `stall` and `seam` run in real time: a busy machine makes them fail.
* `test_seam DIR key=value ...` puts two clips end to end and checks every frame and
  the sound. Try other codecs and containers with it after changing how clips are cut
  or written.
* `tests/stress.sh` records a game that somebody plays and tells what that cost, and how
  large and how good "Efficient" clips of it are. Not for the laptop's GPU, see below.
* With the sanitizer set `LSAN_OPTIONS=exitcode=0`: drivers and Qt leak.
* `share` needs the `ffmpeg` program. `SHOTS=DIR` makes `share` and `gui` keep
  pictures of the windows. Look at them after changing a window.
* Windows is cross-built, see docs/BUILDING.md. In Wine, `test_gui` needs a display (a
  virtual one will do), or closed dialogs count as visible.

People may be using the computer meanwhile:

* Run one job at a time, with low priority and a limit on CPU and memory.
  SVT-AV1 with `lp=6` needs many gigabytes.
* Tests make no sound (`sounds = 0` for a recorder started by hand, also in Wine) and do not record other programs. For audio work, start a
  separate PipeWire with its own `XDG_RUNTIME_DIR`, `XDG_STATE_HOME` and
  `XDG_CONFIG_HOME`: without the last two, WirePlumber saves the test's devices
  as the user's defaults. That PipeWire still finds the real sound card and plays to it, unless
  WirePlumber's profile has `monitor.alsa = disabled` (and `v4l2`, `libcamera`, `bluez`).
* VAAPI tests on the GPU that drives the screen can end the desktop: a small clip hung an AMD encoder and reset it once.
  The user is fine with them on both GPUs, for more data (29 December 2026), but say so before, as a game or work may be
  open. Nothing smaller than 1280x720, one short run first, and look at the kernel's log after each. What runs
  by itself stays away from it: tests set `TROPHY_DECODER=cuda` for this reason; keep that, also in scripts of your own.
* `test_pipeline` and `test_seam` take the first encoder that works, so by hand give them
  `encoder=software` too, as `ctest` does.
* Never upload to the real hosts in tests. `TROPHY_UPLOAD_URL` points elsewhere.

## Style

Say "frame", not "picture", for one image of a video: in the windows, the documents, the CLI and new
comments. Users may be a bit technical. (Older comments and notes still say picture.)

Curly brackets go on lines of their own; `.clang-format` knows the rest. Run
`clang-format -i` on what you change (llvm-mingw has one: `.win/llvm/bin`). Lists that
it would tear apart are between `clang-format off` and `on`.

## Easy to get wrong

* Catbox's sister Litterbox takes 1 GB, but answers 403 to programs it does not know,
  by their User-Agent (December 2026). Do not pretend to be another program.
* Windows threads do not inherit priorities: `cb_background_workers` around whatever
  starts threads for saving. x265 takes every core unless told otherwise.
* Low priority does not protect a game from the encoder; sharing its cache and cores costs
  the frames. So saving stays on the part of the processor that Linux likes less (on
  Windows, or if it likes both, the one with the smaller L3 cache) where there are two, else on an eighth of the cores (`cb_thread_background`), and on Linux gets
  only time nobody wants (`SCHED_IDLE`). It never asks whether a game runs. Measured on a
  7950X3D: the worst 1% of frames fell by 93% with every core, by 40% with 8 threads, and by
  next to nothing with those 8 on the other part. On a 5800HS, with a made-up game of 6 / 16
  threads: 29% / 32% fewer frames with 4 low-priority threads, 22% / 16% with one core.
  Runs differ a lot: take the median of several, alternating.
  That takes twice as long, so with more clips waiting it takes the 4 threads.
* `reader.c` fetches pictures from the GPU for both ways of capturing on Linux. The copy
  out of its memory needs `av_image_copy_uc_from`: 0.6 ms for 1080p, not 1.0. Having no copy
  of our own at all would save only 0.1 to 0.15 more, and leave the encoder with memory
  that belongs to the driver.
* The same buffer on the screen (`fb_id`) is not the same picture. Skipping those looked
  free, but a game at 240 Hz goes through its few buffers in step with 60 looks a second:
  a deathmatch came out at 11 new pictures a second, with "0 lost".
* An encoder may put every packet into a buffer that would hold its largest one: SVT-AV1 does,
  through FFmpeg, and 160 MB of video took 15 GB. Whatever keeps packets has to call
  `cb_packet_fit`. Sizes do not show it, only the memory of the process.
* Packets in the ring live in blocks of 4 MB of their own (`room` in `ring.c`), given back with their last packet. With malloc, freed ones stayed between
  others: 4 GB with nothing recorded for two hours, on Linux on 30 December 2026 (3.15 GB in a replay of that, 0.08 since). `malloc_trim` helps too, but holds up
  the recorder meanwhile (up to 280 ms). Limiting it with `M_MMAP_THRESHOLD` could run out of mappings: one for each packet.
* One PipeWire stream that is linked to two devices ties them together: one clock leads (the microphone's, by its priority) and the other
  device follows, resampled, at the leader's rate. People hear that as a hitch and a change of pitch whenever a recording starts or stops (the user, 1
  January 2027, with a Scarlett and a USB microphone). So the mix has two streams, and `on_timer` in `pw_audio.c` adds them up. To see who
  leads: `pw-top`, where followers have a `+`. Programs on different devices on one track would still do it.
* A graphics card's recording has the same bitrate for a menu and a fight, so the sizes of its packets do not say where a clip is hard. The samples do
  (`relief` in `compress.c`), and after a try that did not fit, what each leg took (`pace_learn`). Until 0.2.2 eight tries in a row
  failed in the same place (65 minutes for a clip of 2, on 31 December 2026). `test_compress fights` is that.
* An encoder's `extradata` may be wrong: on an RX 9070 Mesa corrects FFmpeg's H.265 settings
  and says so only in the first picture, and MP4 (`hvc1`) drops that. `cb_venc_real_headers`
  takes them from there. No error shows while recording: decode a clip to know.
* KDE puts its brightness setting into the picture for monitors it cannot tell, so what the
  graphics driver shows is dark (188 of 255 for white at 50%). `white.c` asks the desktop how
  bright white is, over Wayland. Layers whose plane has a colour pipeline are not dark: there
  the graphics card does it. Never seen running yet: that case, and HDR with a brightness.
* `HEAD` on Catbox says 200 for files that do not exist. Ask for one byte. It may also give a link to an empty file, while
  its status page says that all is well (29 December 2026), so `verify` in `upload.cpp` compares the size. It knows files
  by their content and gives the old link for one it has seen, dead or not: `makeUnique` sees to that.
* "Failed setup for format d3d11: hwaccel initialisation returned error" comes once for each decoder on Windows and
  means nothing: decoding on the graphics card works after it.
* With `direct` on Linux, OpenGL draws on VAAPI's own surfaces (`av_hwframe_map` to dmabufs). FFmpeg never gives those
  back while the encoder lives: after it stood still, up to 256 MB (`cb_config_card_queue`) stay taken.
* With `direct` on Windows, encoder and capture share one Direct3D device and one pool of textures. FFmpeg ends the program (an assert) if
  AMD's encoder gets a frame of another pool, hence `cb_venc_fits`, and `video.c` keeps the device when the screen is
  lost for a moment, as a new encoder cuts a clip in two. It frees a frame only when its packet has come out, so drain
  before closing (`reset` in `venc.c`), but not if the device is gone: that may never end.
* FFmpeg's NVENC registers every texture and knows it by its address only, until the encoder is closed. A texture given back and another made in its place
  would be taken for the old one, without an error. So for NVIDIA `card.c` keeps all of them as long as anybody has the frames' context (`keep_all`).
* Wine's own Direct3D cannot draw NV12 textures; `test_picture` needs DXVK's `d3d11.dll` and `dxgi.dll` next to it for that part, and `.win/ffmpeg/bin`
  before Qt's folder in `WINEPATH`: Qt's FFmpeg has no encoders.
  Desktop Duplication does not work in Wine at all.
* The "video activity" in AMD's `gpu_metrics` is about 90% whatever the encoder does, as the card lowers its clock. The time for each program in
  `/proc/PID/fdinfo` is right, but counts waiting too: together more than 100% means that they wait for each other.
* `TROPHY_DECODER=pretend` decodes on the processor and hands the frames out as a GPU would, to test switching without one.
* A GPU decoder may fail at any picture; every use must be able to go on with
  the processor without losing or repeating one (`src/core/decoder.h`).
* On a busy NVIDIA GPU a program that uses CUDA, as NVENC does through FFmpeg, costs the
  game 6 to 10% of its frames (RTX 3060 Laptop at its power limit), whatever the preset,
  AQ, picture size or frame rate, and even without encoding. So cheaper encoder settings
  gain nothing there; a way to NVENC without CUDA might.
* The setting `nvidia` says how NVENC gets its frames. `d3d11` starts no CUDA (FFmpeg only loads its library), and with `direct = 0` frames go through memory.
* `QCoreApplication::quit()` asks every window to close, and ours only hides: `exit()` ends the program.
* Updates are signed with a key outside the repository (`packaging/windows/sign.sh`). Without it, nobody who has Trophy ever gets an update again.
  To rehearse one: `TROPHY_UPDATE_URL` leads to a file like GitHub's answer, on a server of one's own; `TROPHY_HOME`, `TROPHY_SOCKET`, a new
  `WINEPREFIX`, `QT_QPA_PLATFORM=offscreen` with Qt's plugins, and `drawn.exe` as `TROPHY_RECORDER`. An installer for a higher version comes from a copy of the tree.
* With several GPUs take the graphics card, not the processor's (`gpu.c`).
* The GUI does not link FFmpeg or PipeWire. Sharing is a separate program.
* No signals that must be blocked, such as with `signalfd`: PipeWire and NVIDIA start
  threads before us, and one that lets the signal through ends the program without a
  word. That was the save shortcut's fate.
* `trophy-clips-kms` needs `cap_sys_admin` again after every build. It is
  installed in `/usr/lib/trophy-clips`, not `/usr/bin`: nobody runs it by hand.
* Never look into other programs' memory or modules on Windows, for instance to see
  which graphics API they use: anti-cheat software takes it badly.
* To test `focus.c`, run `kwin_wayland --virtual --xwayland` in a sandbox with its own
  D-Bus without services to start, or the desktop's portals crash in there.
* The installer (`packaging/windows`) never ends Trophy by force: `trophy-clips-gui
  --quit` asks it to, and clips wait on the drive for the new version, which has to be able to read them (`park.c`). Wine is always
  administrator, so what happens without those rights shows only on Windows.
  For a release, raise the version in `CMakeLists.txt`; the installer takes it.
* On Wayland `QScreen::devicePixelRatio` is a whole number: 2 for 125%. Only a window that is shown has the real one (`screenPixels` in `settings.cpp`).
* D-Bus tokens allow no hyphens: `trophy`, not `trophy-clips`.
* A new config key goes into `config.c` (set, write, defaults), the CLI's help
  and option list, and `test_core.c`. The GUI shows only what people choose.

* `diary.log` is what people send ("Share log", `report.cpp`), as most bugs cannot be reproduced here: what one
  would ask them has to be in it. So a new feature gets its `LOGN` lines: what it was asked, what it chose and why,
  how long it took, how it ended. `LOGN` is only for the diary, `LOGD` only for the terminal with `--verbose`. Never in there:
  titles of windows that are no games, links of shared clips, names of other files, serial numbers.
* `report.cpp` makes tables of the lines "clip N: ..." (`recorder.c`, `compress.c`), "going on with them as" (`main.c`) and "memory: ", "work: "
  (`health.c`): change both, and the test `report` in `test_gui.cpp`.
* Tests must not write the user's diary: give them their own `XDG_STATE_HOME`, which has to be absolute.
  Nor finish or damage the user's clips: their own `XDG_CACHE_HOME` (absolute, or it does not count: `test_core` used the real one until 30 December 2026) and a `dir` of their own, as the queue is in there.
* A crash in a report on Windows is "trophy-clips.exe+0x1234": look it up with the files that `build.sh` keeps in
  `build-win/symbols-VERSION`.

## Packages

* `.deb` and `.rpm` are built inside the distribution they are for, each release of it on
  its own: `packaging/linux/build.sh` in a container. FFmpeg's libraries differ.
* The code has to build with FFmpeg 7.1 and Qt 6.8, which Debian 13 has.
* Any encoder may be missing. Fedora has no x264 or x265, nor H.264 and H.265 in its AMD
  drivers. `cb_venc_open`, `choose` in `compress.c` and the list in `clip.c` go on with
  another.

## Keeping HOW-IT-WORKS.md right

It shows what happens from the screen to a shared link, for people who know nothing about it and for
those who do. Mostly flowcharts, and two drawings (`data/how`), but any kind of visual is welcome: take what shows the idea best
(timelines, bars, drawings), as long as GitHub shows it: Mermaid, or an SVG in the repository. A change to a step, a number or an order
in there belongs into the same commit. The same goes for `docs/SETTINGS.md` and `docs/ADVANCED.md`. The README stays short: what somebody needs who never
heard of Trophy. What the operating systems do differently stays out.

## Releases

* The pictures in the README (`data/screenshots`) show a drawn landscape and made-up
  numbers. Never use real footage or anybody's settings, which show their folders.
* What users notice goes into `CHANGELOG.md` with the commit that does it, under
  "Unreleased", in words for them. Not refactoring or tests.
* For a release: give that section the version and date, raise the version in
  `CMakeLists.txt`, which the packages take it from, commit, tag `vX.Y.Z`, and use the
  section as the release's text.
* For Windows it needs both `trophy-clips-setup-X.Y.Z.exe` and what `sign.sh` makes of it, `….exe.sig`, or nobody gets the update. Publish it as a draft
  first, with all files, as Trophys look once a day. A test version is a "pre-release": no Trophy takes it.

## Git

Use the identity in the repository's git config; no personal e-mail addresses in
commits or packages. Commit when asked, and push only when asked.
