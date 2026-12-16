# recorder8 MIDI contract

Program Change messages select or invoke modes:

- `0..7`: select track 1..8
- `8`: play all populated tracks
- `9`: stop recording and playback on all tracks
- `10`: record the selected track
- `11`: overdub the selected track
- `12`: enable looping on all tracks

Control Change messages expose continuous and toggle controls:

- `CC20`: select track (`0..15` = track 1, through `112..127` = track 8)
- `CC21`: selected-track playhead
- `CC22`: selected-track playback
- `CC23`: selected-track recording
- `CC24`: selected-track overdubbing
- `CC25`: selected-track looping
- `CC26`: delete selected track at values `64..127`
- `CC27`: trim start
- `CC28`: trim end

Houston uses recorder8's local OSC surface for appliance control. In addition
to the original per-track commands, recorder8 accepts:

- `/recorder8/capture-toggle track`: immediately record an empty selected track
  or overdub an occupied one while starting playback of the other populated
  tracks; in Loop mode, a new track shares the earliest completed loop's period
  and current phase, and further passes add into that period; a second toggle
  stops capture and starts/continues playback without resetting a layer's phase
- `/recorder8/capture-stop track continuePlaying`: stop recording/overdubbing
  immediately without extending the clip or shared loop period; stop playback
  too if `continuePlaying` is 0
- `/recorder8/loop-all enabled`: switch every track between loop and one-shot
- `/recorder8/play-all`: stop and seek every track to its trimmed beginning,
  then play immediately or after the enabled configurable one-to-four-bar count-in
- `/recorder8/play-toggle`: atomically stop the all-track transport, or restart
  every track from its trimmed beginning using the same optional count-in
- `/recorder8/time-signature numerator denominator`: use a numerator from 2 to
  128 and a power-of-two denominator from 2 to 128
- `/recorder8/count-in-bars bars`: use one to four bars for enabled count-ins
- `/recorder8/grid-align track offsetSeconds`: rebase a dragged grid phase by
  padding the selected stereo take with silence; existing samples are retained
- `/recorder8/input-monitor enabled`: include live input in the standalone
  output when enabled; Houston disables it so Guitarix can keep its direct JACK
  path while recorder8 contributes loop playback as an independent mixer source

Capture never waits for a count-in or a beat/bar boundary. Count-in applies to
playback commands only. MIDI capture changes honour their offsets within an
audio block; OSC capture changes take effect between audio blocks. Tempo
discovery runs after capture and does not resize the clip. With Loop enabled,
new empty-track recordings use the established loop period and accumulate
successive passes in place. With Loop disabled, take lengths are independent.
Clear retains Loop mode; clearing all content resets the reference period.

When `RECORDER8_STATE_FILE` is set, the standalone also publishes an atomic
eight-track transport snapshot and a 256-point stereo envelope for the selected
track. Groovebox does not set this variable, so its existing runtime and local
storage behavior are unchanged.
