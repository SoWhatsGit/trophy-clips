#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Drafts of Trophy's sounds: soft wooden notes, like a small marimba.

    python3 data/sounds/make.py

Also writes the notes as .mid files, to try them with real instruments:

    fluidsynth -ni -F saved.wav FONT.sf2 saved.mid
"""
import math
import os
import struct
import wave

RATE = 48000


def note(out, at, hz, level, length):
    """One bar struck with a soft mallet. Its overtones die away much sooner."""
    first = int(at * RATE)
    for i in range(int(length * RATE)):
        t = i / RATE
        attack = 0.5 - 0.5 * math.cos(math.pi * min(t / 0.004, 1))
        body = math.sin(2 * math.pi * hz * t) * math.exp(-t / (length * 0.2))
        wood = 0.16 * math.sin(2 * math.pi * hz * 3.93 * t) * math.exp(-t / 0.022)
        click = 0.05 * math.sin(2 * math.pi * hz * 9.2 * t) * math.exp(-t / 0.006)
        end = min((length - t) / 0.03, 1)
        if first + i < len(out):
            out[first + i] += level * attack * end * (body + wood + click)


def write(name, seconds, notes, peak_db):
    out = [0.0] * int(seconds * RATE)
    for n in notes:
        note(out, *n)
    gain = 10 ** (peak_db / 20) / max(abs(x) for x in out)
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), name)
    with wave.open(path, "wb") as f:
        f.setnchannels(2)
        f.setsampwidth(2)
        f.setframerate(RATE)
        f.writeframes(b"".join(struct.pack("<hh", *[round(x * gain * 32767)] * 2) for x in out))


def write_midi(name, notes, program=12):  # 12: marimba, counted from 0
    """One tick is a millisecond."""
    events = [(0, bytes([0xC0, program]))]
    for at, hz, level, length in notes:
        key = round(69 + 12 * math.log2(hz / 440))
        events.append((round(at * 1000), bytes([0x90, key, round(100 * level)])))
        events.append((round((at + length) * 1000), bytes([0x80, key, 0])))
    events.sort(key=lambda e: e[0])
    track, now = b"\x00\xff\x51\x03" + (500000).to_bytes(3, "big"), 0
    for at, message in events:
        wait, now = at - now, at
        track += (bytes([0x80 | wait >> 7]) if wait > 127 else b"") + bytes([wait & 127]) + message
    track += b"\x00\xff\x2f\x00"
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), name)
    with open(path, "wb") as f:
        f.write(b"MThd" + struct.pack(">IHHH", 6, 0, 1, 500))
        f.write(b"MTrk" + struct.pack(">I", len(track)) + track)


SOUNDS = {  # length and peak in dB; then for each note its start, pitch, level and length
    "saved": (0.50, -15, [(0, 783.99, 0.75, 0.30), (0.085, 1174.66, 1, 0.41)]),  # G5, D6
    "saved-minimal": (0.25, -17, [(0, 987.77, 1, 0.25)]),  # B5
    "failed": (0.60, -14, [(0, 392.00, 1, 0.32), (0.13, 311.13, 1, 0.47)]),  # G4, E flat 4
}
for name, (seconds, peak, notes) in SOUNDS.items():
    write(name + ".wav", seconds, notes, peak)
    write_midi(name + ".mid", notes)
