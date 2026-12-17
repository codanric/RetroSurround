# RetroSurround

A VST3 plugin that decodes matrix-encoded stereo (Dolby Surround / Pro
Logic / Pro Logic II style content) into discrete multichannel audio in
real time — for using an always-on surround decoder system-wide (e.g.
via Equalizer APO) rather than only inside a DAW.

Built on [FreeSurround](https://github.com/rndusr/freesurround-fork)
(originally `foo_dsp_fsurround`), a GPL v2-licensed decoder by Christian
Kothe. See [CREDITS.md](CREDITS.md) for full attribution.

## Features

- Real-time stereo-to-multichannel decoding: 2.1 through 7.1, several
  channel layouts per speaker count (see BUILD_INSTRUCTIONS.md)
- 2.1 and 4.1 on a 5.1 or 7.1 output keep the full 5.1/7.1 bus, with
  the speakers they don't use left silent, so every channel reaches its
  own speaker even in hosts that place plug-in outputs by channel index
- Dedicated time-domain bass crossover, replacing FreeSurround's
  original FFT-bin-based bass redirection
- FFT Size: 4096 (default) decodes like the foobar2000 FreeSurround
  component, with about 127 ms of delay at 48 kHz. 2048 and 1024 cut the
  delay for video and games, but the coarser frequency bins make the
  surrounds sound grainier, like low-bitrate audio. 1024 is sized to a
  multiple of the host block when it can (960 for Windows' 480-frame
  blocks), which brings its delay down to 20 ms. Higher sample rates
  scale the size, so the sound stays the same.
- Auto: Keep Real Surround (off by default): stereo is upmixed, real
  surround plays unchanged. With a multichannel input, any sound outside
  the front pair switches to pass-through (with a 20 ms fade); stereo in
  a multichannel stream (browsers, many games leave the extra channels
  silent) is still decoded, 2 seconds after the surround stops. Best in
  Equalizer APO's pre-mix stage, where every app's stream is processed on
  its own:

      Stage: pre-mix
      VSTPlugin: Library "...\RetroSurround.vst3" ...

  In the post-mix stage it sees the mix of all apps, so a stereo app is
  not upmixed while a surround app plays.
- Auto Hold: "2 s (music, video)" decodes again 2 seconds after the
  surround channels go quiet. "Whole stream (games)" is for games, which
  often leave the rear channels silent for a long time: once a stream has
  carried real surround, it stays passed through until all its channels
  have been silent for 10 seconds (the app stopped playing). While held,
  it also drops the decoder's delay, so a game's real surround plays
  without it. Measured in Equalizer APO at 48 kHz with 480-frame blocks:

  | Setting | Stereo upmix | Real surround |
  |---|---|---|
  | FFT 4096, 2 s hold | 137 ms | 137 ms |
  | FFT 4096, whole stream | 137 ms | 10 ms |
  | FFT 1024, whole stream | 30 ms | 10 ms |
  | FFT 1024, whole stream, Zero latency (hybrid) module | 20 ms | 0 ms |

  The 10 ms is Equalizer APO's buffered VST transport, which its Zero
  latency (hybrid) module option removes.
- Casio F91W-inspired GUI: amber-on-black, self-drawn parameter
  displays with min/max descriptive labels, one-click Reset

## Recommended Equalizer APO Setup

Install Equalizer APO in the **pre-mix** stage of the surround device
(Device Selector, "Troubleshooting options"), so every app's stream is
processed on its own. Then:

| Use | RetroSurround settings | Equalizer APO module |
|---|---|---|
| Music and video | Your speaker layout, Auto on, Auto hold 2 s, FFT 4096 | Default (buffered) |
| Games | Your speaker layout, Auto on, Auto hold Whole stream, FFT 1024 | Zero latency (hybrid) ticked |

With a subwoofer, also turn on Bass Redirect. Apps in exclusive mode and
Windows Spatial Sound bypass Equalizer APO. If a game starts in a stereo
menu, the menu is upmixed until the first sound from the rear speakers.

## Changelog

### 08/12/2026

Changes from [Equalizer APO issue #12](https://github.com/Mixomo/EqAPO64_with_VST3_support/issues/12),
confirmed by the reporter on a surround setup.

- Fixed 2.1 and 4.1 on a 5.1 or 7.1 device: the rear right speaker
  stayed silent and the other channels were shifted. The plug-in now
  keeps the device's full 5.1/7.1 output and leaves the unused speakers
  silent.
- Fixed 7.1 in Equalizer APO: the rear speakers played a copy of the side
  channels and lost their own signal (JUCE names the rear pair of a VST3
  7.1 bus differently).
- New FFT Size selector (1024, 2048, 4096; 4096 by default, as in
  foobar2000's FreeSurround). The old fixed 1024 made the surrounds sound
  grainier than foobar2000. The 1024 choice is aligned to the host block
  for 20 ms of delay.
- Fixed short clicks when playback starts with host blocks that do not
  divide the FFT size (480 frames at 48 kHz); the plug-in now reports its
  latency to the host.
- New Auto: Keep Real Surround switch and Auto Hold setting (2 s, or the
  whole stream for games, which also drops the decoder's delay while it
  holds). The input now accepts as many channels as the output.
- Saved states from earlier versions open with the previous behavior
  (FFT 4096, Auto off, 2 s hold), and earlier versions can still read the
  new state.

## Building

See [BUILD_INSTRUCTIONS.md](BUILD_INSTRUCTIONS.md).

## License

GPL v2 — see [LICENSE](LICENSE). This project directly incorporates
Christian Kothe's GPL-licensed FreeSurround code, so the combined work
is subject to GPL v2's terms: if you distribute this plugin (including
a compiled build) to others, the GPL requires making the corresponding
source available to them under GPL-compatible terms. Also bundles KISS
FFT (BSD-3-Clause) by Mark Borgerding — see `Source/COPYING`.
