# Poulygon

A compact Rust engine for flat-shaded 3D on the Sony VAIO P, using Poulsback
directly at the inherited panel resolution (1600×768 on the VAIO P). It needs no X,
Wayland, OpenGL or Mesa runtime. The original cube and an automatic workload
explorer share the same native display backend.

The demos transform geometry and calculate diffuse face colors in Rust. Native
applications can also retain geometry in GPU memory and transform it with the
Poulsback vertex compiler. The GPU clips and rasterizes triangles, handles depth
and writes scanout buffers. Two buffers alternate through KMS page flips.
Lighting remains on the CPU. There are no textures or runtime crate dependencies.

## Run

Extract the release into its own directory, then run `./poulygon` from a local
terminal. This starts the explorer. `./poulygon cube` selects the original cube.
The launcher opens a spare Linux VT with sudo. Q, Escape or Ctrl-C exits;
switching VTs also exits. The launcher returns to the original console.

Each launch creates a directory under `~/.local/state/poulygon/runs/` (or
`$XDG_STATE_HOME/poulygon/runs/`). It prints the path before switching consoles:

- `events.jsonl`: scene parameters, measurement windows, decisions and errors.
- `summary.md`: the latest steady-window result and passing levels by family.
- `native.log`: native backend errors and readable progress.

An idle inhibitor prevents automatic battery suspend while the application runs.
It does not override lid-close or manual suspend. Close the application before
lid sleep; concurrent suspend has not been qualified. The private i386 loader
and shared libraries leave the host runtime and fbterm installation intact.

## Cybersphere

`./poulygon cybersphere` opens an animated communication sphere inspired by
Cyber Jobe's cyberspace in *The Lawnmower Man*. A faceted gold figure moves its
arms and fingers inside a blue honeycomb shell, with illuminated panels and traveling signal pulses. The camera orbits inside the shell and periodically eases into a frontal
close-up. The character glances toward the viewer during these shots. The figure turns its body and face toward
successive panels, reaches out and sends a signal as each selected panel lights
up. The shell uses thin outlines, with filled panels for active signals.
Frustum clipping removes geometry outside the camera view before submission. Geometry and colors are generated locally; no film images,
textures, neural models or additional runtime dependencies are included.

This is a fixed artistic scene, separate from the workload explorer. It uses the
same display lifecycle, native resolution, quit keys and measurement logs.
The honeycomb uses 42 cells to leave more rendering budget for the figure.
The head and torso have shaped contours, with eye sockets, a nose, lips and ears.
Blinking, breathing and head turns accompany the reaching gestures. Two-bone
joint constraints keep the arms and legs at fixed lengths. Alternating steps
include knee bends and heel lifts, while the torso shifts weight and leans. Bright lines
are thin triangles, and metallic highlights are calculated per face on the CPU.
There is no bloom or reflective-material pass.

Visual reference: [Cyber Jobe and the honeycomb environment](https://3dvf.com/actualite-19623-nostalgie-retour-sur-origines-film-cobaye-1992-html/).
The original film's character and imagery belong to their respective owners.

## Automatic explorer

The explorer runs until you quit. There are no tuning controls. It increases one
workload at a time, backs down after a failure, then refines the interval between
the last passing and failing levels. Two passing ten-second windows are required
before increasing a level. Each scene change gets two seconds to settle.

A passing window needs at least 29.5 FPS and a presentation-interval p99 of at most
35 ms. A one-second interval below 27 FPS, or with more than 20% of frames above
35 ms, triggers an early reduction. Those partial intervals are logged separately.
Scene setup and settling do not contribute to steady-window statistics.

| Family | What changes |
|---|---|
| Panel corridor | Growing floor/wall panel and solid counts, with faster forward travel |
| Object field | More cubes, octahedra and low-poly spheres along a moving path |
| Polygon city | Larger solids beside a clear central path, with corridor panels |
| Geometry | Subdivisions of one rotating flat-shaded sphere |
| Coverage | Projected size, through 16 size levels |
| Overlap, front/back | Number of overlapping objects, in each submission order |
| CPU lights | Number of moving diffuse lights evaluated per visible face |
| Simulation | Active spring-driven objects, within a fixed 128-object scene |
| Combined | Object count, using geometry and lighting levels from prior observations |

The three fly-through scenes run first. Each level increases object counts and
travel speed. Speed ramps smoothly, and motion continues between fly-through
levels. The scene wraps ahead of the camera to sustain travel without building
an unbounded world. Later rounds also vary the speed and mixed scene. The run is repeatable from its recorded
parameters, but it is not a claim of cross-machine floating-point determinism.
Capacity admission uses the full unculled vertex count. It is deliberately
conservative: a scene must fit even when rotation exposes different faces.
Current storage allows 32,766 expanded vertices, batched into at most 4,095
vertices per draw. Capacity refusal is recorded separately from a missed frame
budget. It does not imply that the GPU has reached its performance limit.

Logs include actual submitted vertices, triangles and draw counts; frame interval
percentiles; CPU simulation, geometry/lighting, frame construction, submission,
completion wait and presentation wait; process CPU use and resident memory;
plane counts, target and actual travel speed; and available thermal, clock and
power readings. Completion wait includes driver
and scheduling time, so it is not an isolated GPU timing measurement. Missing
system readings are empty strings. Run metadata includes source and driver versions.

## Engine layout

- `engine.rs`: vectors, camera, meshes, rotations and a numbered 120 Hz simulation clock.
- `platform.rs` / `native.c`: narrow Rust/C boundary, GPU resources and VT ownership.
- `cube.rs` / `scene.rs`: application geometry and simulation.
- `explorer.rs`: workload selection and boundary refinement.
- `telemetry.rs`: measurement windows and run records.
- `main.rs`: application loop and lifecycle.

Simulation executes fixed steps independently of rendering. Scenes share the
camera, mesh and display code, and reuse vertex storage during rendering. Future
exploration, racing or music scenes can replace scene logic without duplicating
DRM setup. There is no editor, plugin system, network transport or physics framework.

## Embedding the engine

The Cargo library exposes retained colored quads and a reusable frame buffer.
`geometry::Frame::append` accepts a local-to-clip matrix, rejects geometry wholly
outside the view, and expands visible quads into the existing native vertex
format. An overflowing mesh is refused without changing earlier frame contents.
The default library needs no native driver or desktop graphics dependencies.
Enable `native` to use `platform::Display` on x86 Linux. Its C build uses the same
source list and compiler flags as the standalone demos.

`Display::mesh` uploads packed positions and colors into shared GPU storage.
`Frame::mesh` selects quad ranges by index, and `Display::scene` applies a shared
local-to-clip matrix on the GPU alongside dynamic clip-space triangles. Each
quad uses four 16-byte vertices and six 16-bit indices. Mesh and frame ownership
keep allocations alive through presentation. The arena grows to 128 MiB; index
windows keep the existing vertex-fetch path within its 16-bit range. Capacity
refusals happen before submission. Unknown GPU outcomes still stop rendering.

Use a nearby common origin for retained meshes and the camera matrix. Applications
that cover large worlds must rebase that origin to preserve float precision.

## Native integration

`src/native.c` owns DRM buffers, completion fences, the display and the terminal.
Rust calls that narrow C interface. The native frame writer and command/compiler
libraries are pinned from Section-9-Workflows/poulsback at the revision recorded
in `vendor/poulsback/REVISION`, with original licenses and source hashes retained.
They are compiled without the Gallium frontend or Mesa NIR adapters. The frame
writer resides in upstream's Gallium directory but its interface is standalone.

Every submitted frame is drained before its command storage is reused. Fence
errors and uncertain completion stop the application without retrying or resetting
the GPU. The kernel retains resources still reachable by the device. A driver
fault can still require a reboot; this application cannot repair a lost engine.

## Build

Pushes to `main` and the manual GitHub Actions workflow build the pinned i386
container on Depot. GitHub coordinates the job; compilation runs on Depot's
AMD64 builder. The workflow uses OIDC, with no stored Depot credential. Public
fork pull requests cannot use this project's build credentials.

Depot keeps the build cache and the finished artifact image. The workflow
summary links the build and records its source revision. It does not upload
GitHub Actions artifacts. The image contains `poulygon-i686.tar.gz`, source,
compiler details and `SHA256SUMS`.

To build and export those files from a machine with an authenticated Depot CLI:

```
depot build --build-platform linux/amd64 --platform linux/386 \
  --file tools/Dockerfile --build-arg SOURCE_REVISION="$(git rev-parse HEAD)" \
  --save --output type=local,dest=artifacts .
```

Rust uses Bonnell tuning, optimization level 3, whole-program LTO, one codegen
unit and abort-on-panic. C uses Bonnell tuning, level 3, LTO and section elimination.
Floating-point correctness and the driver's ownership checks are preserved.
The artifact includes source, compiler/package versions and checksums.

Compilation does not establish GPU behavior. Native frame rate, visual output,
console restoration and power use need actual VAIO P validation. These settings
are a performance baseline, not proof of the fastest implementation.

## Application input

The native library leaves key bindings to its caller. `Display::read_input`
returns console text using the active Linux keymap. The demo executable still
handles Q, Escape and Ctrl-C as exit commands. A game can instead use those keys
for its menus and chat.

`input::Device` exposes Linux keyboard and pointer events, including key release
and repeat. It reads existing input-device permissions and does not grab devices.
The caller must stop reading when its console loses focus. Queue overflow clears
held keys until the kernel supplies a fresh state. Text entry remains separate
from physical gameplay controls.

Display ownership is limited to one instance per process. Closing it restores
application signal handlers. An uncertain GPU outcome prevents another display
attempt in that process. These changes have compiled remotely; console input and
return-to-console behavior require validation on the target VAIO P for each
release. This branch is experimental; compilation alone does not qualify it.

## Windows preview

The `native` feature also supports `x86_64-win7-windows-gnu`. The Windows backend
uses a borderless fullscreen window, raw mouse input and hardware OpenGL vertex buffers. Scene and
geometry APIs are shared with the Linux backend.

`tools/Dockerfile.windows` builds the executable and its Rust standard library
on a Linux build host. Run `poulygon.exe cube --run-dir <new-log-directory>`.
Q, Escape or Alt+F4 exits. The desktop cursor is hidden over the game.
The backend requests 4× multisampling, then 2×, and uses the ordinary hardware
format when neither is available. Startup logs report the selected sample count.
Retained meshes use flat face normals for directional lighting over their existing
colors. This is fixed warm sunlight with cool fill; it has no cast shadows or
time-of-day cycle. Screen-space geometry keeps its original colors. A software
OpenGL driver is refused.

The rotating cube has been observed on a Samsung R580/R590 with Windows 7 SP1
64-bit and a GeForce 310M. This does not establish compatibility with every
Windows graphics driver or validate the Minecraft client.
