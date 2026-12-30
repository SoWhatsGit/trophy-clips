#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Trophy's sounds: two notes on a marimba, up when a clip is saved, down when that failed. Up, but out of tune,
when a clip is saved that was recorded with less quality, as too many were waiting.

    python3 data/sounds/make.py [FluidR3_GM.sf2]

Needs fluidsynth and the soundfont Fluid R3, whose licence is in data/licenses/FluidR3.txt. Take no
other without looking at its licence: gm.dls, for one, is Roland's.
"""
import os
import struct
import subprocess
import sys
import tempfile
import wave

FONT = sys.argv[1] if len(sys.argv) > 1 else "/usr/share/soundfonts/FluidR3_GM.sf2"
RATE, SECONDS, FADE, PEAK_DB = 48000, 0.65, 0.2, -12
MARIMBA = 12  # counted from 0
SOUNDS = {  # for each note its start in ms, key and velocity, and how many hundredths of a semitone it is off
    "saved": [(0, 72, 95), (95, 79, 100)],  # C5, G5
    "leaner": [(0, 72, 95), (95, 79, 80, -45), (95, 79, 80, 12)],  # the second one beats
    "failed": [(0, 67, 95), (130, 63, 95)],  # G4, E flat 4
}


def number(n):
    out = [n & 127]
    while n := n >> 7:
        out.append(n & 127 | 128)
    return bytes(reversed(out))


def midi(notes):
    """One tick is a millisecond."""
    end = round(SECONDS * 1000)
    events = []
    for channel, (at, key, velocity, *off) in enumerate(notes):  # each has its own, for the bend
        bend = 8192 + round((off[0] if off else 0) / 200 * 8192)
        events += [(0, bytes([0xB0 | channel, 91, 0])), (0, bytes([0xB0 | channel, 93, 0])), (0, bytes([0xC0 | channel, MARIMBA])),
                   (0, bytes([0xE0 | channel, bend & 127, bend >> 7]))]
        events += [(at + 20, bytes([0x90 | channel, key, velocity])), (end - 60, bytes([0x80 | channel, key, 0]))]
    events.sort(key=lambda e: e[0])
    track, now = b"\0\xff\x51\x03" + (1000000).to_bytes(3, "big"), 0
    for at, message in events:
        track += number(at - now) + message
        now = at
    track += number(400) + b"\xff\x2f\0"
    return b"MThd" + struct.pack(">IHHH", 6, 0, 1, 1000) + b"MTrk" + struct.pack(">I", len(track)) + track


here = os.path.dirname(os.path.abspath(__file__))
for name, notes in SOUNDS.items():
    with tempfile.TemporaryDirectory() as tmp:
        song, raw = os.path.join(tmp, "song.mid"), os.path.join(tmp, "raw.wav")
        with open(song, "wb") as f:
            f.write(midi(notes))
        subprocess.run(["fluidsynth", "-niq", "-R", "0", "-C", "0", "-r", str(RATE), "-g", "0.8", "-F", raw, FONT, song],
                       check=True, stdout=subprocess.DEVNULL)
        with wave.open(raw) as f:
            pcm = list(struct.unpack("<%dh" % (f.getnframes() * 2), f.readframes(f.getnframes())))
    first = next(i for i in range(0, len(pcm), 2) if abs(pcm[i]) + abs(pcm[i + 1]) > 60)
    pcm = pcm[first:first + 2 * round(RATE * SECONDS)]
    fade = 2 * round(RATE * FADE)
    for i in range(fade):
        pcm[len(pcm) - fade + i] *= (1 - i / fade) ** 2
    gain = 10 ** (PEAK_DB / 20) * 32767 / max(map(abs, pcm))
    with wave.open(os.path.join(here, name + ".wav"), "wb") as f:
        f.setnchannels(2)
        f.setsampwidth(2)
        f.setframerate(RATE)
        f.writeframes(struct.pack("<%dh" % len(pcm), *(int(x * gain) for x in pcm)))
