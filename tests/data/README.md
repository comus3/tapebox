Speech for `tests/scribe.sh`: three passages of public-domain LibriVox recordings, cut, mono, 48 kHz Ogg
Opus. Both readings come from LibriVox's Short Poetry Collection 170 (2017),
https://archive.org/details/spc170_1708_librivox, which carries the Public Domain Mark 1.0. LibriVox
readers give their recordings to the public domain (https://librivox.org/pages/public-domain/), and both
poems are out of copyright.

- `voice-a1.opus`, `voice-a2.opus`: "Annabel Lee" (Edgar Allan Poe, 1849), track 2,
  `spc170_annabellee_lof`, one reader (two passages: the same voice twice).
- `voice-b.opus`: "Amaryllis" (Edwin Arlington Robinson, 1916), track 1, `spc170_amaryllis_wt`, another reader.

The demo (screenshots of the shared page, the README): `demo.transcript.json`, a made-up one-minute
conversation of four people (Maya, Daniel, Priya, Tom, with two overlaps), and `demo.opus`, speech-like
sound made from it by `tests/demo_audio.py` (synthetic voices, no recording of anybody). Not used by the
security tests: those use `share/talk.transcript.json`, whose hostile lines belong there only.
