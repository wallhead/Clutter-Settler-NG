# Clutter Settler NG

Clutter Settler NG is an SKSE plugin for Skyrim Special Edition and Anniversary Edition. It waits for interiors to finish loading, lets Havok settle for a short delay, then moves clearly scattered loose clutter back to its editor placement.

The goal is not to sweep every object or continuously rewrite a cell. Auto-clean is intentionally conservative: it ignores tiny physics drift, skips protected references, and only restores loose objects that are far enough from their original position to look genuinely misplaced.

## Features

- Auto-cleans loaded interior clutter after a configurable delay.
- Uses a stricter auto-clean threshold so normal Havok settling is ignored.
- Adds a manual `Shift + Numpad 1` clean pass for smaller messes.
- Skips generated references, quest/alias references, quest objects, and keyframed Havok objects.
- Moves only displaced refs to reduce save/changeform churn.
- Supports Skyrim SE 1.5.97 and AE 1.6.x through CommonLibSSE NG.

## Installation

Install the release archive with a mod manager, or place the files manually:

```text
Data/SKSE/Plugins/ClutterSettlerNG.dll
Data/SKSE/Plugins/ClutterSettlerNG.ini
```

Requires SKSE64 and Address Library-compatible runtime support through CommonLibSSE NG.

## Configuration

`ClutterSettlerNG.ini`:

```ini
[Hotkey]
KeyDXScanCode=79
LeftShiftDXScanCode=42
RightShiftDXScanCode=54

[Clean]
Radius=10000
MoveTolerance=8

[AutoClean]
Enabled=1
DelayMs=1000
RetryMs=500
MaxRetries=6
CooldownMs=1500
MoveTolerance=25

[Debug]
VerboseMovedRefs=0
```

`[Clean] MoveTolerance` is used by the manual hotkey. `[AutoClean] MoveTolerance` is deliberately higher, so automatic load cleanup only fixes clearly scattered objects.

Enable `VerboseMovedRefs=1` only while testing saves. It logs exact moved reference IDs for comparison in tools like ReSaver.

## Building

Clone with submodules:

```powershell
git clone --recurse-submodules https://github.com/wallhead/Clutter-Settler-NG.git
cd Clutter-Settler-NG
xmake f -m release --skyrim_se=y --skyrim_ae=y --skyrim_vr=n --tests=n
xmake -y ClutterSettlerNG
```

The plugin DLL is written under:

```text
build/windows/x64/release/ClutterSettlerNG.dll
```

## Version 1.0

Initial release:

- Delayed auto-clean after interior load.
- Far-object-only auto-clean threshold.
- Manual hotkey clean pass.
- Sweep-style protected-reference filters.
- Debug moved-ref logging for save comparison.

## Version 1.0.1

Hardening release:

- Replaced detached per-load delay threads with one bounded auto-clean worker.
- Auto-clean retries briefly if the game is still in a loading/menu state after the delay.
- Manual hotkey triggers once per press instead of repeating while held.
- INI numeric values are parsed explicitly and clamped to sane ranges.
