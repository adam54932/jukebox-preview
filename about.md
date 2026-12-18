# Jukebox Preview

Adds a **Preview** button right next to the download/select buttons inside **Jukebox** (`fleym.nongd`).

## Features
- **Listen without entering a level**: Streams the local song file straight from disk via FMOD (very low RAM usage).
- **Interactive seek bar**: Scrub anywhere in the track with live `MM:SS / MM:SS` timestamps and `-10s` / `+10s` skip buttons.
- **Jump to Drop**:
  - Automatically scans the track in the background to estimate the loudest energy jump (drop) and places a gold marker on the bar.
  - Lets you jump to an exact timestamp (`MM:SS` or seconds) and **Set Drop** to save your custom drop timestamp per song.
- **Auto-pauses menu music** while previewing and resumes it when you close the popup.
