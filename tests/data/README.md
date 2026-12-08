Speech for `tests/scribe.sh`: three passages of public-domain LibriVox recordings (LibriVox puts its
recordings in the public domain), cut, mono, 48 kHz Ogg Opus:

- `voice-a1.opus`, `voice-a2.opus`: "Annabel Lee" (Edgar Allan Poe), from LibriVox's Short Poetry
  Collection 170, one reader (two passages: the same voice twice).
- `voice-b.opus`: "Amaryllis" (Edwin Arlington Robinson), same collection, another reader.

The demo (screenshots of the shared page, the README): `demo.transcript.json`, a made-up one-minute
conversation of four people (Maya, Daniel, Priya, Tom, with two overlaps), and `demo.opus`, speech-like
sound made from it by `tests/demo_audio.py` (synthetic voices, no recording of anybody). Not used by the
security tests: those use `share/talk.transcript.json`, whose hostile lines belong there only.
