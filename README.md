# Music Playlist Manager (C++17)

A menu-driven Music Playlist Manager using a doubly linked list to manage songs and
[miniaudio](https://miniaud.io/) for audio playback.

## Features

- Register and log in during the current program session
- Create, open, list, and delete playlists
- Add and remove songs
- Play, stop, skip to the next song, and return to the previous song
- Repeat one song or the entire playlist
- Shuffle songs
- Search by song title or artist
- Sort by title, artist, or duration using Merge Sort
- Undo and redo playlist changes
- View recently played songs
- Validate menu input and song duration

## Files

```text
DSA-Project/
├── main.cpp
├── miniaudio.h
├── README.md
├── .gitignore
└── .gitattributes
```

`main.cpp` is the program source. `miniaudio.h` is the single-header audio library
required by the `#include "miniaudio.h"` line in the source.

## Requirements

- A C++17-compatible compiler
- `miniaudio.h` in the same folder as `main.cpp`
- Audio files in a location accessible to the program

## Build and run

Example for Linux:

```bash
g++ -std=c++17 main.cpp -o playlist -ldl -lpthread -lm
./playlist
```

On Windows, compile with a C++17-compatible compiler and the appropriate audio
system libraries/settings for that compiler.

## Adding songs

When adding a song, enter its title, artist, duration, and audio file path.
For example, you may keep your own audio files in a `Songs/` folder and enter
paths such as `Songs/song1.mp3`.

The program checks that the specified file can be opened. Supported formats
depend on the miniaudio build and available decoders.

## Current limitations

- User accounts, playlists, and recently played history are held in memory.
  They are not saved after the program exits.
- The program does not include audio tracks. Add your own legally obtained
  audio files locally; do not commit copyrighted music to a public repository.
- The `miniaudio.h` header must be present when compiling.

## Initial baseline

This README documents the shortened replacement implementation as the project's
current baseline. Later commits should describe real changes made after this version.
