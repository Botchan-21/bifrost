# Player guide

You do not need to know what Vulkan 1.1 or 1.3 means. Three modes:

| Mode | Meaning |
|---|---|
| Stable | The game must open without crashes or artifacts; lower render scale, approximated features off |
| Balanced (default) | The tested compromise for that game |
| Quality | As much emulation/transcoding as possible; more heat, battery, stutter risk |

Every profile carries a test label: which device, which Bifröst build, and
when it was verified. A profile without that label is untested and is never
the default. The one-line summary (`bifrost report`) says **supported**,
**maybe** (with the number of approximated features), or **not supported**
(with the reason) for your GPU.

Honest limit: Bifröst cannot be installed globally for arbitrary third-party
games without root or a debuggable app — Android only loads layers from the
app's own library directory. It works inside ports and emulators that embed
it. A future manager app will manage profiles and reports for those
compatible ports/emulators; it will not promise to fix every game.

Since 1.2.0, games that need timeline semaphores (a synchronization
feature many PC ports require) can run on Mali drivers that lack them:
Bifröst emulates them with a helper thread. That path is proven by host
tests; the on-device gate has not been run yet, so profiles do not claim
device testing for it.

Since 1.3.0, games that need dynamic rendering or extended dynamic
state (newer Vulkan rendering features many PC ports require) can also
run on Mali drivers that lack them: Bifröst translates them to the older
render-pass form the driver understands. That path is likewise proven by
host tests only; the on-device gate has not been run yet.

Reports contain no personal data: no user name, device serial, IP, location,
installed-app list, or file paths. The validator rejects those fields.
Telemetry stays on the device unless you explicitly send a report.

Since 1.5.0, ports that embed Bifröst can offer three fidelity modes:
**Stabil** (steady frame rate first), **Seimbang** (balanced, the
default), and **Kualitas** (sharpest image, accepts frame drops). The
governor watches frame times and heat and advises the port to lower or
raise render scale; the port applies it, because Bifröst alone cannot
change a game's resolution. Benchmark claims follow a fixed protocol
(three conditions, five runs each, medians) that also reports when
Bifröst is slower. Those on-device numbers have not been measured yet.
