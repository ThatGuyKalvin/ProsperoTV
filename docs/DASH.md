# Native MPEG-DASH playback

Open a clear `.mpd` URL directly or use it as the channel URL in an M3U
playlist. Query strings are supported. A response without an MPD suffix
can also be recognized from its opening XML.

## Media path

The player uses the existing HTTP client. Credentials stay on the original
HTTP origin.
The effective URL after redirects supplies the document base. A manifest
can name a refresh location and several media bases. Media requests try
those bases in order. Index and media ranges require an exact HTTP 206
response with a known object length.

Expat reads the MPD with namespace-aware callbacks. The reader retains
the timing and addressing information needed for playback. Representations
can share a timeline. Repeated segments stay in runs and URL expansion
happens at lookup. Keeping integer ticks through lookup preserves large
`$Time$` values and separates the media address from Period clipping.

| Addressing | Coverage |
| --- | --- |
| SegmentTemplate | Duration, SegmentTimeline, negative repeats, Pattern, end numbers, numbered parts and formatted substitutions |
| SegmentList | Explicit URLs or inclusive byte ranges, with durations or a timeline |
| SegmentBase | Single-file initialization and a flat version 0 or 1 SIDX |

The in-memory MOV demuxer reads a cached initialization together with
a complete media fragment or CMAF chunk. It cannot open additional
resources. The player feeds
H.264 or HEVC in decode order to the video backend and optional AAC,
AC-3 or E-AC-3 to the audio pipeline. Both use a common presentation clock.
The player reuses a compatible decoder across Periods and reopens it when
the selected format changes.

## Progressive CMAF delivery

For clear audio and video, `availabilityTimeComplete="false"` enables
playback while a segment is still downloading. No menu setting is needed.
The player accounts for each BaseURL's `availabilityTimeOffset` when deciding
when to start a request. The live position and the startup buffer still
use the presentation clock. Fixed byte ranges retain the exact 206 check.

The player opens eligible audio and video responses on the shared HTTP
session. It recognizes complete `moof` and `mdat` pairs across arbitrary
network reads. It checks the track structure, relative sample offsets,
sample count and decode timeline. Reordered pictures wait for the missing
presentation intervals to arrive. Only contiguous audio and video count
toward startup. A response opened before the segment's nominal end does
not contribute a throughput measurement to Auto.

If a transfer fails before usable samples arrive, the next media base can
supply the segment. Once samples enter playback, the player retries the
same URL up to twice. It checks the accepted prefix byte for byte and
delivers only new samples. If that prefix changes or retries run out, the
player keeps buffered media and looks for the next independent video
segment with matching audio. The missing interval may be skipped.

The reader supports one track per response, finite box sizes, up to 512
chunks and 4,096 top-level boxes within a 32 MiB response. This includes
packaging with one frame per chunk.

### Separately addressed parts

A media template containing `$SubNumber$` gives each part its own URL.
The player reads the part count from `SegmentTemplate@k` or the current
`SegmentTimeline` row's `S@k`. A row can override the inherited count.
The count is limited to 512 parts per parent. A template without the
placeholder continues to request the ordinary segment URL.

```xml
<SegmentTemplate timescale="1000" duration="6000" k="4"
    initialization="init.mp4" media="s-$Number$-$SubNumber%02d$.m4s"/>
```

For parent 7 the example requests `s-7-00.m4s` through `s-7-03.m4s`.
The next request is `s-8-00.m4s`. Both `$Number$` and `$Time$` describe
the parent throughout. The player calculates each part's nominal boundaries
on the original clock before clipping them to a Period. Actual media
timestamps determine how much sound and video are ready.

Audio and video may use different counts. The reader retains decode order
across URLs and retries only the affected part. The first part is the
default video entry point. A supported `SegmentSequenceProperties`
cadence can advertise more entry points. The player also checks the first
decoded access unit when joining or recovering.

On HTTP/2 and HTTP/3, each track can queue one more part while reading
the current one. The next part must already be available on the same
origin and belong to the same parent segment. Retries, redirects and
responses still paced by the encoder skip this optimization. HTTP/1.x
continues to request parts in order.

## Quality and audio controls

The playback menu offers the same **Best available**, manual resolution
and bitrate choices, and **Auto (reduce on buffering)** option as HLS.
The player checks the codec and decoder limits before listing a rendition.
It revalidates the selected bitrate, dimensions and codec on refresh.
If the exact selection disappears, a fallback must fit the requested
bitrate and dimensions.

Auto uses the [HLS reduction policy](AUTOMATIC_HLS_QUALITY.md). DASH measures
completed video segment downloads against the declared video bitrate.
Manifest refreshes, index reads, initialization, audio transfers and
decoder waits stay outside this measurement. A sustained deficit and
playback starvation must coincide before Auto requests a lower quality.
Auto never steps back up. The regular quality restart returns live channels
to the live window and resumes on-demand content from the saved position,
subject to the decoder's keyframe and preroll limits.

An unavailable video segment has a separate recovery path. After retries
the player can continue on a lower rendition at the same presentation
time if that segment starts with an independent picture. Buffered pictures
keep their original quality information until playback reaches the switch.

**Audio** lists languages, provider labels, codecs and accessibility roles,
and includes **Off**. Multiple bitrates for the same sound track share a
menu row. The player verifies replacement audio against the presentation
clock and keeps the queued video. If the selected track cannot be opened,
the previous track remains available. The player matches language and role
when track identifiers change across Periods.

## Subtitles

Press **Options** during playback and open **Subtitles**. Choose a language
or **Off**. The same controls for text size and color apply to HLS and
DASH. The list shows provider labels and marks forced and hearing-impaired
tracks when the manifest supplies those roles.

The reader accepts standalone files, segments, and subtitles in fragmented MP4.

| Format | Standalone or segmented | MP4 sample entry |
| --- | --- | --- |
| WebVTT | `text/vtt` | `wvtt` |
| TTML and IMSC | `application/ttml+xml` | `stpp`, including IMSC profile suffixes |

The player fetches only the selected subtitle track.
A separate reader handles subtitle requests so
subtitle delays and failures do not block video or count toward automatic
quality decisions.

The presentation clock determines when a cue appears and when the menu
changes Periods. Cue times include the Period start and presentation time
offset. For plain segments with a local clock, the player uses the segment
start when all cues fit inside that segment and the normal clock places
them outside it. On a Period change the player clears old cues and
remembers the language, title and accessibility roles through a break
with no subtitles.

The TTML reader accepts XML and gzip-compressed documents. It supports
media time, including fractional frame rates,
subframes, ticks, nested intervals, sequential timing and timed spans.
It clips packed cues to the MP4 sample interval. The player renders text
using the viewer's size and color settings. It preserves line breaks
and whitespace controls but does not implement the full TTML styling,
animation or text region layout model. Wall-clock and SMPTE time bases
are unsupported.

IMSC image tracks use the bitmap renderer. The reader accepts embedded
Base64 PNGs, PNG subsamples in MP4 and image references on the subtitle
document's HTTP origin. It resolves relative references against the final
document URL. Image placement uses the declared canvas and region.
The text controls cannot change lettering baked into an image.

The reader limits a subtitle file or fragment to 2 MiB and queues up to
15 seconds of upcoming text. It decodes images within four seconds of
presentation. DTDs and external XML entities are disabled.

## Live behavior

The first join honors the Period or MPD latency target, then the suggested
presentation delay, with a four-second default. Within the available
window the player can look up to 12 seconds earlier for independent video
with overlapping audio. It matches tracks by presentation time. Audio
and video segment numbers can differ.

The reader works ahead while decoder submissions block. Only contiguous,
validated sample coverage in the current Period counts toward startup.
The player targets a delivery interval plus 750 ms, with a 2.25 second
minimum. It allows up to 200 ms of additional fill after reaching that
minimum. A completed short Period can drain immediately. The native backend
keeps its own startup and refill checks.

Live refresh timing uses a monotonic clock. Explicit index advances supply
a rolling estimate of publication spacing. An unchanged index can get one
earlier recheck at low reserve. A failed or stale refresh leaves the last
accepted snapshot available. Wall-clock segment availability currently
uses the system clock.

## Live timeshifting

With the menus closed, press **Cross** to pause or resume, **Left** or
**Right** to skip 30 seconds, or **R2** to return to live playback. The
on-screen timeline shows how much of the current session is available.

The player keeps up to five minutes or 512 MiB of compressed audio and
video in memory, whichever fills first. The index also limits the memory
used by very small parts and large manifest snapshots. If the system
cannot allocate the ring, live playback continues without replay.
Changing channels or reopening the stream starts a new history. Earlier
content from the provider's DVR is outside this window.

The DASH reader keeps refreshing the MPD and receiving media while paused.
Resume continues from the paused picture. If that position has expired,
the player displays a warning and resumes at the oldest retained keyframe.
Seeking resumes playback. Go Live chooses a recent keyframe with about
2.25 seconds of common audio and video available when possible.

Replay preserves decode order, the Period's presentation timestamps and
the format of each batch. A seek resets both decoders and repositions the
subtitle reader. The original video and recorded audio are local. Selecting
different audio or loading subtitles can still require the provider to
serve earlier segments. If alternate audio is unavailable, the recorded
track can continue playing.

## Scope and tests

Protected tracks and hierarchical SIDX remain outside this implementation.

Run `bash tools/run-player-tests.sh --gtest_filter='*Dash*'` for the parser,
buffer policy and loopback playback tests. The host harness runs the
application's player and HTTP code with a stand-in console. It checks
sample delivery before response completion, interrupted transfers, subtitle
timing, track changes, live rewind across Periods, pause expiry, resource
cleanup and cancellation. On a PS5, check startup, picture and sound during
Period changes, and sustained playback after returning to live. See the
[validation status](STATUS.md#mpeg-dash) for the scope of console testing.
