# recorder8

[Contributing](CONTRIBUTING.md) · [Software licence and exceptions](COPYING/COMMUNITY.md)

`recorder8` is the eight-track stereo recorder for Groovebox. It builds as a
JUCE Standalone application (the JACK client is named `recorder8`), LV2, and
VST3. The DSP core supports independent playback, recording, looping,
overdubbing, deletion, trimming, and seeking for all eight tracks, plus
all-track transport operations and the MIDI contract in `docs/MIDI.md`.

## Live capture

Capture starts immediately and ends at the stop command. The first take defines
its own length, without rounding to tempo or adding a silent tail. OSC controls
take effect between audio blocks; MIDI controls honour their sample offsets
within a block. Count-in applies to playback only.

With Loop enabled, recording into another empty track creates a circular layer
with exactly the first established loop's audible (trimmed) period. Capture
joins the backing loop's current sample position, including when Record is
pressed halfway through a cycle. Further passes add to that same buffer and
play back the earlier passes. Stopping capture leaves playback at the shared
position instead of restarting the new track. Unrecorded portions of a partial
layer remain silent within the shared period; no stop-time padding, stretching,
or tempo estimation is used to make tracks fit.

The earliest surviving completed loop supplies the period, regardless of track
number. A stopped layer of the same period rejoins the running loop's phase
when resumed. Clearing a track preserves Loop mode; clearing all tracks lets a
new first take establish a new period. With Loop disabled, new takes remain
independent recordings of exactly the captured duration. Manually editing trim
or grid alignment can change an individual track's period; edit the reference
before recording layers when they should share its new length.

Loop playback uses short fades inside the captured/trimmed boundaries. Circular
capture also smooths entry/exit within the loop, preserving earlier passes.
Every repeat retains the full period; smoothing never skips samples at wrap.
Layers allocate one period at capture start and do not grow during recording
or on stop. The configured record limit also bounds how long input capture can
remain active; a new layer cannot start if one full period exceeds that limit.
Seeking or trimming a layer during its initial circular capture ends capture
before changing the write position. Saved/exported layers retain their shared
period and phase through their sample placement, without additional metadata.

A fixed-size amplitude envelope is maintained during capture. Once capture
finishes, tempo discovery runs on an owned copy on a background worker, outside
the audio engine lock and the OSC message thread. Analysis is bounded to about
one minute of envelope data and never changes the captured audio or its length.
Results from cleared, replaced, or newly overdubbed tracks are discarded.
Dragging the beat grid remains an explicit editing operation that can add
padding; recording and automatic tempo discovery do not invoke it.

## Build

```sh
JUCE_SOURCE_DIR=/path/to/JUCE ./build.sh native
```

If `JUCE_SOURCE_DIR` is omitted, CMake downloads JUCE 7.0.12. Cross-compile for
the Debian ARM64 target with an `aarch64-linux-gnu` toolchain and a synced
device sysroot:

```sh
GROOVEBOX_ARM64_SYSROOT=/path/to/debian-arm64-sysroot ./build.sh arm64
```

The target build is compiled but not executed on the development host.

Houston launches the same standalone with `RECORDER8_STATE_FILE` set. In that
mode recorder8 publishes an atomic eight-track state file with the selected
track's stereo waveform envelope and accepts the appliance-oriented OSC
commands documented in `docs/MIDI.md`. Without that environment variable,
including in Groovebox, the added telemetry timer is disabled.
Houston also sets `RECORDER8_ALLOW_MULTIPLE_INSTANCES=1`; the default remains
single-instance so Groovebox's launch behavior does not change.
Houston sends `/recorder8/input-monitor 0` and keeps Guitarix's direct playback
path, using recorder8 as a loop-only parallel mixer source. Capture still reads
the stereo inputs; loop-only playback skips the otherwise unnecessary input
copy. Houston also requests FIFO 78 for this short callback, below JACK's FIFO
80 driver and above the heavier FIFO-75 effect clients. Other hosts retain the
default monitored-input insert behavior and JACK-assigned priority.

For a fast core-only test build:

```sh
cmake -S . -B build-tests -G Ninja -DRECORDER8_BUILD_PLUGIN=OFF
cmake --build build-tests
ctest --test-dir build-tests --output-on-failure
```

After building on the development machine, also check the standalone with JACK:

- With count-in both off and on, record a take ending between beats; verify
  immediate capture and that toggling Record or pressing Stop retains its length.
- Enable Loop, record a first take, then start another track halfway through it.
  Stop the new capture before a cycle finishes; verify that both tracks keep the
  same period and phase, with silence only in the layer's unrecorded slots.
- Hold Record across several cycles on a new track; verify that successive
  passes accumulate, earlier passes are audible, and the buffer never grows.
- Loop an untrimmed and a trimmed reference over many repeats with additional
  layers; check shared phase, restart/resume behaviour, and smooth boundaries.
- Save and reload the session; verify that the layers still align on playback.
- Stop a rhythmic take while another track loops; verify uninterrupted backing
  playback while tempo discovery completes, and compare JACK XRUNs/CPU usage.
- Send MIDI CC23 start and stop at different offsets in one audio block; verify
  that only the samples between those offsets are captured.

## Licence and acknowledgements

[Licence, credits and third-party terms](COPYING/README.md)
