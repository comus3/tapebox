"""demo_audio: the demo recording (tests/data/demo.opus) made from its transcript, for screenshots and the
README: speech-like sound, not speech. Each line becomes syllables in its speaker's voice (a pitch per
speaker, vowel-like formants, a breath of noise at each onset), so the waveform and the playback look and
sound like a conversation and nobody's real voice is in the repository.

    python3 -I tests/demo_audio.py tests/data/demo.transcript.json /tmp/demo.wav
    tapebox convert /tmp/demo.wav tests/data/demo.opus
"""

import json
import math
import random
import struct
import sys
import wave

RATE = 16000
PITCH = {"maya": 205.0, "daniel": 112.0, "priya": 232.0, "tom": 134.0}
# first and second formants of a few vowels (Hz)
VOWELS = [(730.0, 1090.0), (530.0, 1840.0), (270.0, 2290.0), (570.0, 840.0), (440.0, 1020.0), (660.0, 1720.0)]


def syllables(word: str) -> int:
    groups, last = 0, False
    for ch in word.lower():
        vowel = ch in "aeiouy"
        if vowel and not last:
            groups += 1
        last = vowel
    return max(1, groups)


def line(out: list[float], start: float, end: float, pitch: float, text: str, rnd: random.Random) -> None:
    words = text.split()
    units = [(syllables(w), w[-1] in ",.?!") for w in words]
    total = sum(n for n, _ in units) + 0.6 * sum(1 for _, p in units if p) + 0.25 * len(units)
    unit = (end - start) / total
    t = start
    for count, pause in units:
        for _ in range(count):
            dur = unit * rnd.uniform(0.8, 1.15)
            syllable(out, t, dur, pitch * (1.0 - 0.12 * (t - start) / max(end - start, 0.1)), rnd)
            t += dur
        t += unit * (0.25 + (0.6 if pause else 0.0))


def syllable(out: list[float], t0: float, dur: float, f0: float, rnd: random.Random) -> None:
    f1, f2 = rnd.choice(VOWELS)
    f0 *= rnd.uniform(0.93, 1.08)
    loud = rnd.uniform(0.45, 1.0)
    first, n = int(t0 * RATE), int(dur * RATE)
    phase = 0.0
    for i in range(n):
        x = i / n
        env = math.sin(math.pi * x) ** 1.6 * loud
        f = f0 * (1.0 + 0.04 * math.sin(2.0 * math.pi * 5.0 * i / RATE))
        phase += 2.0 * math.pi * f / RATE
        s = 0.0
        for k in range(1, 14):
            fk = f * k
            if fk > RATE / 2:
                break
            # harmonics near the formants are louder: that is what makes it sound like a vowel
            gain = math.exp(-((fk - f1) / 160.0) ** 2) + 0.6 * math.exp(-((fk - f2) / 220.0) ** 2) + 0.08 / k
            s += gain * math.sin(k * phase)
        if x < 0.12:  # the consonant before the vowel
            s += rnd.uniform(-1.0, 1.0) * 0.5 * (1.0 - x / 0.12)
        j = first + i
        if j < len(out):
            out[j] += 0.22 * env * s


def main() -> None:
    with open(sys.argv[1], encoding="utf-8") as f:
        tr = json.load(f)
    rnd = random.Random(7)
    out = [0.0] * int(tr["seconds"] * RATE)
    for ln in tr["lines"]:
        line(out, ln["start"], ln["end"], PITCH.get(ln["speaker"], 160.0), ln["text"], rnd)
    for i in range(len(out)):  # a quiet room under it
        out[i] += rnd.gauss(0.0, 0.004)
    with wave.open(sys.argv[2], "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(b"".join(struct.pack("<h", max(-32767, min(32767, int(v * 32767)))) for v in out))


if __name__ == "__main__":
    main()
