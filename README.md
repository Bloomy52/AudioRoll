# AudioRoll
Because apparently listening to music wasn't enough.

<!-- Add a screenshot here later. One good screenshot explains this app faster than any paragraph.
     Example: ![AudioRoll showing a falling piano roll](docs/screenshot.png) -->

## Why this exists

I love watching a piano roll just as much as everybody else does. The way the notes fall in perfect alignment provides endless entertainment wherever you are. It really is just a magical thing if you ask me. But what do you do with a normal audio file? Well, AudioRoll is here to save the day. We use special algorithms that (mostly) guess what notes were played when they were rendered. Obviously, the best way to enjoy the app is to have your own MIDI file, but watching the algorithms do their thing (somewhat) flawlessly is a marvel in sound reconstruction technology. 

## Features

- **Audio, video, and MIDI:** open a single file, drag and drop, or browse a whole folder as a library.
- **Falling piano roll:** notes fall to a keyboard during playback. Scroll to zoom, drag to scrub, and repeat a loop.
- **Three ways to read audio:** Fast shows spectrum energy, Detailed estimates the notes being played, and AER (acoustic event reconstruction) follows partials through time and rebuilds the events behind them.
- **Lead vocal mode (build from source):** with Basic Pitch built in, a vocal toggle traces one lead-vocal melody line instead of the full mix. Pick a typical, low, or high singer voice, mark the sung range with "Sung from / until here," and AudioRoll remembers both for that file.
- **Exact notes when you have them:** open a MIDI file directly, or attach a MIDI sidecar to an audio file instead of estimating notes.
- **Video export:** film the roll with its audio through FFmpeg, in MP4, MKV, or MOV, up to 3840 × 2160 and 120 fps.
- **WAV export:** export stereo 16-bit WAV, preserving loop markers where they exist.
- **Spatial audio (macOS):** drag MIDI tracks or audio channels around a 3D stage, pick a room, and render binaural audio to WAV or video.
- **Loop-aware playback:** loop points in a file are shown and respected during playback, including WAV `smpl` loops, AIFF/AIFF-C sustain and release loops, and `LOOPSTART`/`LOOPEND` tags — a `LOOPSTART` on its own loops to the end of the file.
- **Auto volume:** levels playback without changing the audio you export.

## Getting started

AudioRoll is macOS-only for now. Windows support is coming soon.

Requires macOS 15 or newer (Apple silicon). `ffmpeg` and `ffprobe` are also required for video export and audio decoding. `ffmpeg` and `ffprobe` are not bundled with AudioRoll. You can install them with [Homebrew](https://www.brew.sh) with the following command:

```bash
brew install ffmpeg
```

### Downloads via GitHub Releases (recommended)

Download the macOS arm64 ZIP from [GitHub Releases](https://github.com/Bloomy52/AudioRoll/releases/latest), unzip it, and open AudioRoll.app.

> [!WARNING]
> macOS builds are not notarized by Apple, so macOS will block the app the first time. To open AudioRoll, try to open it, then go to System Settings > Privacy & Security, scroll down and click "Open Anyway".

**GitHub Attestations**: This app has been attested by GitHub. You can verify the attestation by using the following command:
```bash
gh attestation verify <artifact-path> --owner Bloomy52
```
**macOS Users**: macOS sometimes likes to automatically decompress ZIP files downloaded from Safari. As such, running the attestation command may fail. Just a heads-up.

### Building from source

Building requires Qt 6.8 or newer, CMake 3.21 or newer, and a C++20 compiler.

```bash
cmake --preset default
cmake --build --preset app
```

On macOS, the build leaves a runnable `AudioRoll.app` in `out/`. The `package` preset builds a redistributable zip with Qt bundled:

```bash
cmake --build --preset package
```

#### Basic Pitch (optional, build from source only)

The Basic Pitch analysis mode, including lead vocal mode, is not part of the downloads. To build it in on macOS, turn on the `AUDIOROLL_BASIC_PITCH` option:

```bash
cmake --preset default -DAUDIOROLL_BASIC_PITCH=ON
cmake --build --preset app
```

Without the option, the Basic Pitch mode and vocal controls do not appear in the app.

## Usage

1. Open an audio, video, or MIDI file, or open a folder to browse it as a library.
2. Pick a track.
3. Choose how the roll is read: Fast, Detailed, AER, or a MIDI sidecar. (Built Basic Pitch in from source? The lead vocal toggle shows up here too.)
4. Play, seek, zoom, and loop.
5. Export a video or WAV if you want a file out.

Supported files in the open dialog include WAV, MP3, FLAC, Ogg Vorbis, Opus, M4A, AAC, AIFF, WMA, WavPack, MKA, CAF, AC3, and DTS audio; MP4, MOV, MKV, and other common video containers (the audio track is used); and MIDI (`.mid`, `.midi`).

## Sidecar files

AudioRoll can read two kinds of sidecar file placed next to an audio file.

A MIDI sidecar (same name, `.mid` extension) provides the exact notes for the roll instead of estimating them from the audio.

A `.roll` hints file adjusts how Detailed mode tracks notes in specific stretches. The audio still decides where each note starts and stops.

```text
# A real note, not an overtone: draw it while its pitch is clearly heard.
real    G3 D3   1:13.0-1:15.0

# Accept clear pitches down to the held floor here.
quiet           1:10-1:20

# Join this note's bars and keep its bar going while its pitch is still heard.
sustain E4 B4   0:00-0:06

# Never draw this key here.
ghost   E5      0:00-0:06
```

Keys are note names (`C4` is middle C; sharps and flats work) or MIDI numbers, and spans of keys can be written as `LOW..HIGH`. Times are seconds or `m:ss`, written as `FROM-TO`. No keys means every key, and no time means the whole file. Fast mode ignores hints.


If your MIDI file is offset by a certain amount of time, you can use `midi offset <s>` where `<s>` is the number of seconds the MIDI should be offset by. This means that AudioRoll will wait for the stated amount of seconds before beginning to show the sequence on the MIDI file.

## Behavior notes

- Analysis covers C1 to B7. The roll shows whole octaves around the music, at least three of them.
- Percussion is shown as low, middle, and high activity. It is not labeled by drum instrument.
- Detailed and AER analysis take longer than Fast, but they don't take terribly long when I have run it on my laptop. 
- A loop that runs to the end of the audio is heard to wrap during analysis, the same way it does during playback.
- Auto volume only affects playback. Exports keep their original levels.
- Video frames are timed exactly to the audio, even when rendering is slower or faster than playback.
- If `ffmpeg` or `ffprobe` is not on your `PATH`, point AudioRoll at them with the `AUDIOROLL_FFMPEG` and `AUDIOROLL_FFPROBE` environment variables.

- Opus decodes at 48 kHz, so loop tags written in 44.1 kHz samples can land slightly off. M4A only carries loop tags when they are written as `mdta` / iTunes freeform atoms.

## Limits

- macOS only for now. Windows has not been validated yet.
- Spatial audio requires macOS.
- Estimated notes can be wrong, especially in dense mixes. Use a MIDI sidecar when exact notes matter.
- The built-in MIDI synth is lightweight, but is not an actual synthesizer. If you give it a MIDI (not as a sidecar), it will attempt to play it with a basic SoundFont library. At the moment, there is no support planned for adding in a specialized SoundFont Library to allow actual MIDI/SF2 playback. 
- `ffmpeg` and `ffprobe` are external tools and are not bundled.

## Testing

```bash
ctest --test-dir build
```

The tests cover the spectrogram and AER analysis, roll hints, MIDI reading, loudness, GUI models, FFmpeg decoding, spatial audio, and video export.

## Contributing

If you want to contribute to AudioRoll, please fork the project on GitHub, make your changes on a new branch, and then open a PR when you are done with your changes.

## License

AudioRoll is licensed under the [GNU General Public License v3.0](LICENSE).

The bundled Figtree and Bricolage Grotesque fonts are licensed under the SIL Open Font License. Their license files are included in the repository.
