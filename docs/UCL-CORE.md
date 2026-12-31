# The PS5 port on the base of UCL's Xbox 360 core

The eboot this repository releases has its emulator core on commit `d2cf527aa` of the netplay
branch of Xenia Canary. [UCL](https://github.com/grzegorz2047/ucl) carries the same emulator for
Windows on a newer base: current Xenia Canary with the netplay branch, at the revisions its
`cores/x360/pins.env` names. This page describes a **test build** that has the PS5 port and every
fix of this repository on that newer base, so the two can be compared on the same console.

**The shipped core is still the old one.** Nothing changes unless a build asks for the other core,
and a release build refuses it (`assemble.py`, `resolve_core`). No game has been run on a console
with the new core yet.

## Building it

```
python3 -I tools/source-1.0.2/assemble.py --out build/src102 --core ucl
bash tools/source-1.0.2/build.sh build/src102 build/ucl
```

In GitHub Actions, run `build-source-1.0.2.yml` on the branch with `core` set to `ucl`, and with
`image` on to get the `PPSA83600.ffpkg` for the console as an artifact as well. The version
on the home screen ends in `+ucl`, so two test builds cannot be taken for each other. `SOURCES.json`
names the UCL commit, the revisions of Xenia Canary and netplay, and the files that needed a
resolution.

## How it is made

`assemble.py` first makes the usual tree, with every fix. `tools/source-1.0.2/ucl_core.py` then lets
git merge two lines of work over the commit they share, `d2cf527aa`:

| Side | What it is |
|---|---|
| `ps5` | the assembled core: the author's port and this repository's fixes |
| `ucl` | the base UCL puts its own patches on, made by UCL's `build.py` at the commit in `ucl-core/pins.env` |

UCL's own patches are for Windows and Direct3D 12 and were ported from the fixes here, so they are
not taken: the originals are already on the `ps5` side.

- `ucl-core/resolution.patch` says what stands where both sides changed the same lines. It is a patch
  against the merge with its conflict markers in place.
- `ucl-core/title.patch` is what the title needs for this core only: Dear ImGui 1.92 names some flags
  differently and swaps the last two arguments of `AddRect` and `AddPolyline`.

A new fix in `fixes/` is merged like the others and needs nothing here, unless it changes a line the
resolution also changes. The build then stops and says so.

## Renewing the patches

After a new pin, or a fix that touches a resolved line:

```
python3 -I tools/source-1.0.2/assemble.py --out build/new --core ucl --unresolved
python3 -I tools/source-1.0.2/assemble.py --out build/old
```

Resolve the conflicts in `build/new/.deps/xenia-canary` (`SOURCES.json` lists the files under
`core.conflicts`; `git apply --reject` of the old resolution does most of it), make the title changes
in `build/new`, then:

```
python3 -I tools/source-1.0.2/ucl_core.py save build/new build/old
```

`tools/check-ucl-core.py` checks the mechanism on small repositories, and
`source-fix-checks.yml` runs every host check of the fixes on both cores. Where a check reads source
text the two cores write differently, it accepts either form and says which one is UCL's.

## What is different on the new core

Where upstream has since solved the same problem as one of the fixes, its solution is used:

| Subject | Here | On the new core |
|---|---|---|
| `lwarx` / `stwcx.` (fix 01 and the later ones) | a bit held per block | a generation number per granule; nothing is held, so nothing is left behind |
| `longjmp` over host frames (fixes 191, 221) | the stack helper searches for the frame | `ResolveFunction` finds the frame, the helper only goes there |
| Close procedures of a title's own object types (fix 174) | a registry beside the object table | the object table counts the title's open handles |
| Control points of tessellated draws (fix 224b) | `tessellation_control_points.h` | `UsesPerCornerControlPoints` |
| Sockets (fix 28) | calls in `xsocket.cc` | a host transport of its own, with the PS5's differences moved there |
| Delete-on-close files (fix 139) | deleted when the first handle closes | deleted when the last one closes, as on the console |
| Picking a device for a path (fix 101) | the first mount that matches | the longest one |
| `lswx`, `stswx` | not implemented | implemented |

Kept from the PS5 side, not taken from upstream:

- the readback of resolved render targets (fixes 91, 142i, 157): upstream's new one is for Direct3D 12;
- the 255 limit of a thread's suspend count and the credit for an early resume (fixes 71, 151);
- windows, controllers and sound, which have no part of SDL3 in this build.

**The first start of each game stutters.** The two cores store shaders in different versions of the
format, so a game's cached pipelines are thrown away and built again whenever the console goes from
one core to the other.

## What to compare on a console

Start the same game on both builds, from the same settings:

1. A Kinect title: the player is found, tracked and followed in the menus and in a game.
2. A title that was known to run well: picture, sound, speed after the second start.
3. A saved game made on the old core loads on the new one, and the other way round. Copy the saves first.
4. A title with DLC or a title update, and one with two discs.
5. The guide, the on-screen keyboard and the message boxes, which draw through the new Dear ImGui.
6. System Link or online play, because the sockets go through new code.
