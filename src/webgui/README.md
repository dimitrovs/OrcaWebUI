# OrcaWebUI Web Interface

**OrcaWebUI is an unofficial Web UI fork of OrcaSlicer, not affiliated with
SoftFever or the OrcaSlicer project.** It was forked from
[OrcaSlicer](https://github.com/OrcaSlicer/OrcaSlicer) version `2.6.0-dev` at
upstream commit `f4873bcfff671581c1da22ff502a668c2d535aea`. See the
[project README](../../README.md#upstream-fork-point) for attribution and fork
details.

This directory contains the Wt implementation of the application frame and
the top-level workspaces. It can be built on its own while the rest of the GUI
is migrated:

```sh
cmake -S src/webgui -B build-web -DCMAKE_PREFIX_PATH=/path/to/wt
cmake --build build-web --target OrcaSlicerWeb
./build-web/OrcaSlicerWeb
```

The process listens on all interfaces on port 8080 by default. Pass Wt's
normal server options to change the address or port, for example
`./build-web/OrcaSlicerWeb --http-address=127.0.0.1 --http-port=9000`.

The web target is also part of the full build when `ORCA_WEB_GUI` is enabled.
It requires Wt 4 with its HTTP connector. The original wxWidgets
target remains controlled by `SLIC3R_GUI` and is not required by this target.

### Container image

The repository root contains a multi-stage `Dockerfile` that builds the pinned
OrcaSlicer dependencies, `libslic3r`, Wt 4.15.1, and the real-engine
`OrcaSlicerWeb` executable. The runtime image exposes the same web ports and
configuration volume expected by `lscr.io/linuxserver/orcaslicer:latest`:

- `3000/tcp` serves the Wt application over HTTP.
- `3001/tcp` serves the same application through self-signed HTTPS.
- `/config` persists recovery backups, generated certificates, and runtime
  settings; `/config/orcaslicer-web` is the web data directory.
- `PUID`, `PGID`, `TZ`, and `UMASK` match the LinuxServer user/group/time model.
- Setting both `CUSTOM_USER` and `PASSWORD` enables Nginx HTTP basic auth.
- `ORCA_WEB_THREADS` controls the number of Wt server threads (default `2`).
- `ORCA_MCP_ENABLED` enables the built-in MCP server (default `1`). Nginx
  exposes it at `http://<host>:3000/mcp` and `https://<host>:3001/mcp`
  (bypassing HTTP Basic Auth in favor of MCP Bearer token authentication).
  The Bearer token is read from `ORCA_MCP_TOKEN` or persisted owner-only
  (`0600`) at `/config/orcaslicer-web/mcp/token` (with discovery metadata in
  `/config/orcaslicer-web/mcp/server.json`). Pass `--mcp` / `--mcp-port=N`
  for standalone builds.

Build and run it directly:

```sh
docker build --build-arg BUILD_JOBS="$(nproc)" -t orcawebui:latest .
docker run -d \
  --name orcawebui \
  -e PUID=1000 -e PGID=1000 -e TZ=Etc/UTC \
  -p 3000:3000 -p 3001:3001 \
  -v /path/to/config:/config \
  orcawebui:latest
```

`BUILD_JOBS` controls the number of parallel compiler jobs used by the
dependency, Wt, and application builds. It defaults to `2` to avoid exhausting
memory during the large dependency build.

To replace the LinuxServer image in an existing Compose service, keep the
existing `PUID`, `PGID`, `TZ`, `3000`/`3001` port mappings, and `/config` volume,
then replace `image: lscr.io/linuxserver/orcaslicer:latest` with the locally
built image or `build: .`. The self-signed certificate is generated on first
start under `/config/ssl`. Browser-side WebGL means no `/dev/dri` device is
needed by the server; printer communication still runs entirely in the
backend.

The Calibration workspace runs temperature-tower, maximum-volumetric-speed,
pressure-advance line, tower and pattern, flow-ratio coarse/fine/YOLO,
retraction-tower, VFA, cornering, and input-shaping frequency and damping tests
through the real `libslic3r` print pipeline. It
loads the same bundled DRC/3MF assets as the desktop calibrations and uses the
native `CalibPressureAdvancePattern` generator for PA pattern handles, applies
their native printer, print and per-object overrides,
uses `calib_default_params()` and `check_calib_params()` for defaults and range
validation, and passes the selected parameters to `Print::set_calib_params()` so
OrcaSlicer's own G-code calibration injection produces each test. Generation
runs on a cancellable background worker. The resulting G-code is stored in the
browser session and can be downloaded, opened immediately in the Wt toolpath
Preview, or handed to the server-backed Device panel for upload.
Input-shaping tests expose independent X/Y frequencies where the firmware
supports them, damping, and the same firmware-specific shaper list as the
desktop dialogs. VFA tests expose nozzle scaling and optional automatic speed
fitting against compatible process layer heights and the selected filament's
volumetric limit through libslic3r's native `fit_vfa_speed()` rules.
After a test is generated, the result panel accepts the measured value and
applies the corresponding temperature, flow, volumetric limit, pressure
advance, retraction, outer-wall speed, cornering or input-shaping result as an
undoable project override persisted with the browser profile state.
Belt-printer selections use the native sectioned temperature layout or
counter-rotated upright test geometry with support wedges and belt row spacing;
PA line and PA pattern remain gated to flat-bed printers, matching OrcaSlicer's
current native validation.

When configured as part of the full OrcaSlicer build, the web target links
`libslic3r` and slices uploaded models in a background job. The Preview panel
reports progress, supports cancellation, and serves the resulting G-code for
download. Vendor, printer, process and filament choices come from the bundled
profile families; each vendor is loaded and cached independently, then resolved
through `PresetBundle` before slicing. Set `ORCA_WEB_PROFILE_DIR` to override
the profile directory baked in by CMake. A standalone frontend build reports
that the slicing engine is unavailable.

When the profile catalog is available, a new browser profile opens the Wt setup
wizard as a modal. Its Welcome, Printer and process, Filaments and Review pages
read the same native `ProfileCatalog`, preserve an already-valid profile
selection, clear incompatible per-slot overrides when the profile family
changes, and allow an ordered set of up to 64 compatible filaments. Finishing
commits one normal profile-history step and stores the same HttpOnly cookies as
Prepare so the selected printer, process and filament slots survive reloads and
projects. `orca_setup_complete` suppresses automatic reopening; Preferences
provides an **Open setup wizard** action for later changes. This local setup
flow replaces the native guide's printer/process/filament pages; Orca Cloud,
region privacy, proprietary network-plugin and stealth-mode pages are not yet
implemented in Wt. A standalone frontend without profiles reports that the
wizard catalog is unavailable.

Preferences exposes all shipped OrcaSlicer interface languages. The selected
language is stored in the HttpOnly `orca_language` preference cookie and reloads
the Wt application with the matching upstream
`localization/i18n/<language>/OrcaSlicer_<language>.po` catalog, which Wt serves
through a build-time `docroot/i18n` link. A browser-side parser applies exact
non-context translations to visible text, placeholders, tooltips and
accessibility labels, and a MutationObserver repeats translation after Wt
replaces DOM regions asynchronously. The language selector is populated from
the catalogs present in the build; installed builds resolve
`share/orcaslicer-web/i18n`. Format placeholders, plural selection, context-only
msgids and strings introduced solely by the Wt frontend are not yet translated
server-side and remain English where no exact upstream msgid exists.

The frame owns the active slice job, progress and completed result. Preview is
a live view of that state: switching to another workspace no longer cancels a
slice, and returning to Preview shows the current progress or the completed,
downloadable toolpath result. Results and callbacks carry a generation token so
an old job cannot overwrite a new or cleared project.

The Prepare page can override layer and first-layer height, wall loops, shell
counts, sparse-infill density, support generation and angle, wall/infill/travel
speeds, and brim type/width without changing system presets. These values are
validated before entering the session snapshot, applied after the selected
profiles resolve, and retained in project archives.
Filament overrides cover nozzle and first-layer temperature, flow ratio, and
maximum volumetric speed through that same path.
Cooling and retraction overrides cover fan bounds, disabled-fan/full-fan layer
thresholds, slow-down layer time, retraction length, and retraction speed.
Machine overrides cover nozzle diameters, printable height, Z offset, G-code
flavor, relative extrusion and firmware retraction, config-block output, and
the per-axis speed, acceleration and jerk limits. Native list-valued machine
settings retain Orca's comma-separated serialization and accept one normal or
two silent/normal values where the profile defines both.
Profile and override changes have their own 50-step undo/redo history, separate
from model-file history, so selection changes and applied settings can be
reversed without disturbing geometry.
Validated override maps can also be stored under named setting sets. Sets live
with the browser profile state, survive project resets and page reloads, and
can be applied or removed without modifying bundled system profiles.

The filament selector supports up to 64 ordered filament slots. Each slot
records a compatible filament profile and a 1-based extruder assignment; an
explicit map is applied with `filament_map_mode = fmmManual`, while a single
automatic slot leaves Orca's derived mapping in control. Shared filament
overrides apply to every selected slot, including multi-variant printer
columns, while machine vector overrides retain their existing comma-separated
semantics. Each filament slot can also override nozzle and plate temperatures,
flow settings and cooling controls independently; blank slot values inherit the
shared override or selected filament profile. The slot list, extruder map and
per-slot overrides survive browser reloads and are written to native
`filament_settings_id`, `filament_map` and per-filament configuration vectors in
projects. Project inspection reconstructs slot-specific values instead of
treating the resolved vector as one shared override. When more than one
filament is selected, object and part editors expose the native
feature-filament selectors, allowing per-object or modifier regions to use
different filament slots.

The Prepare page also generates an additional-settings editor directly from
OrcaSlicer's `print_config_def`. It exposes roughly 285 compatible scalar
boolean, integer, floating-point, percentage, string and enum settings beyond
the 277 explicitly modeled portable overrides, using the native labels,
categories, tooltips, units, defaults, ranges and enum choices. Read-only,
multiline, plugin-backed, developer and command-line-suppressed options are
excluded, along with selected-plate state, height-range modifiers,
project-wide filament-slot routing and printer identity settings. Search covers every generated
setting; category and changed-only filters narrow the list; and the editor
renders at most 32 rows at a time. Applying the editor canonicalizes and
validates the complete native override map in one profile resolution before
committing it, and the values are written into native 3MF configuration and
recovered from non-default project values on inspection.

Current print overrides and up to 64 named setting sets are persisted with the
selected system presets in bounded, chunked HttpOnly browser cookies. The
binary profile-state payload uses the `OWP3` format for portable overrides,
additional native overrides and per-filament slot overrides, while still reading
`OWP1` and `OWP2` state. It has size limits, and every portable and per-slot
override is revalidated through the same parser when restored. Additional native
values are revalidated when the selected profiles resolve. State that exceeds
the browser persistence limit remains active for the current session, clears
the persisted copy so old settings cannot reappear, and reports the situation.

The Project panel writes the current models and resolved settings through
`store_3mf`. Uploading a compatible `.3mf` project inspects its embedded
printer, process, filament-slot and extruder-map identifiers and restores them
when the matching web profile selection is available. Archive work runs on the same kind of
background job as slicing, so downloads and session cleanup preserve file
lifetime.
The frame owns project-save progress and the completed archive result. Leaving
Project does not cancel an active save; completion is announced globally and
the download link is rendered when Project is reopened.
Web saves also embed a bounded metadata sidecar with original source files,
editable names and separate transform records. Native OrcaSlicer still reads the
standard 3MF geometry normally; reopening a web-saved project in OrcaWebUI
replaces the archive entry with independently editable models again. Projects
whose original sources exceed the sidecar budget remain valid native 3MF files.
Each listed model can also be downloaded exactly as uploaded. In a full build,
the same row can export transformed geometry as a binary STL on a background
worker; the transformed preview, slice and export all use the same validated
model transform.

With the native project adapter available, project edits also trigger a
debounced automatic backup through the same 3MF archive writer. The archive is
stored outside the disposable Wt session directory under
`ORCA_WEB_BACKUP_DIR`, or a per-host temporary backup directory when that
variable is unset, and is associated with the browser through a validated
HttpOnly recovery token. Each completed backup is installed by renaming a
unique working archive over the previous one. Reloading, closing the browser,
or restarting the web server therefore presents the native
"Previously unsaved items have been detected" restore prompt. Restoring
prefers the editable source models and sidecar state, while projects whose
sources exceeded the sidecar budget fall back to the native 3MF geometry.
Explicit project save, New Project, and choosing not to restore remove the
automatic backup and browser token.

Projects can contain up to 64 named build plates. The Prepare workspace shows
plate tabs with per-plate model counts, allows the active plate to be renamed
or deleted, and moves selected models between plates as one undoable action.
Adding models and pasting models always target the active plate, while the
model list, selection, 3D preview and slicing apply to that plate only. A
completed slice retains its originating plate and G-code download, and Preview
switches to that plate's retained result instead of showing another plate's
toolpath. Undo and redo restore plate membership, names and the active plate
together.

Each build plate can override the profile's bed type, layer/object print
sequence and spiral-vase mode, or inherit each value from the selected profile.
It can also set a skirt start angle, order first-layer filaments with a
comma-separated list of 1-based filament numbers, define non-overlapping
other-layer filament orders such as `2-4:1,2; 5-:2,1`, and lock the plate
against deletion and automatic arrangement. The active values are applied to the
native slicing configuration and written to both the native 3MF `PlateData`
configuration and the web project sidecar. Undo and redo restore per-plate
settings with the rest of the plate state.

When the native project adapter is available, web saves write plate names and
object/instance membership into the native OrcaSlicer 3MF plate metadata and
also retain the plate list in the optional web source sidecar. Native
OrcaSlicer can therefore reopen the archive with the same plate arrangement;
OrcaWebUI restores the named plates together with the editable source
models. The current `OWM10` sidecar also retains the object/part/instance state,
object and part native configurations, object variable layer height profiles,
primitive volume geometry, and each plate's independent print settings; older
`OWM1` through `OWM9`
sidecars remain readable and use the previously implemented defaults.

In a full build, uploaded models are converted from their arranged
`ModelObject` meshes into bounded triangle and normal buffers. The Prepare page
renders those buffers with WebGL through Wt's `WGLWidget`; orbit and zoom camera
updates then run entirely in the browser. Models above the interactive preview
triangle limit remain sliceable but display a clear preview-size message.
Clicking or tapping a rendered model selects it in the model list and updates
the focused-model summary without resetting the current camera. Ctrl- or
Command-click toggles a model in the batch selection, and clicking empty space
clears the selection. The browser sends the live client-side camera matrix with
each click; C++ casts the ray through the preview triangles and tests visible
modifier overlays before the underlying model. Hidden objects, parts and
instances are excluded because their triangles are absent from the preview.
The Move tool in the viewport toolbar moves every selected model across the
build plane. Dragging updates a client-side translation matrix so the selected
meshes follow the pointer before any server round trip; holding Shift locks the
delta to the dominant X or Y axis, and Alt-drag still orbits the camera. Touch
drag performs the same move. Releasing commits one atomic transform update,
which participates in the 50-step undo history, and the preview refresh keeps
the camera pose that was active during the drag. A rejected move restores the
client-side preview to its original position.
The Rotate tool turns selected models around the vertical axis through the
center of their combined bounds, with Shift snapping to 15-degree increments.
The Scale tool performs uniform scaling around that same center, with Shift
snapping the ratio to five-percent steps. Both tools preview through the same
client-side matrix, commit one undoable transform on release, and preserve the
camera while the native preview refreshes. Alt-drag continues to orbit in every
transform mode, and one-finger touch drags perform the active transform.
The Measure tool places points on two visible surfaces. It reports the
Euclidean distance, X/Y/Z deltas and angle between the two surface normals,
while drawing unlit crosshairs and a connecting line over the WebGL scene.
Dragging still orbits, clicking empty space clears the points, and the same
flow works with touch taps. Geometry changes clear measurements so stale
coordinates cannot be shown against a transformed model.
Prepare and Preview both expose a Section view toggle and height slider. The
model-viewport shader clips fragments above the chosen Z plane and draws an
unlit contour where visible model triangles intersect it; the toolpath shader
applies the same clipping plane to every extrusion and travel segment. The
section setting survives camera changes and is re-applied when a preview is
rebuilt.
The Lay on face tool uses the world-space normal from a visible model triangle
to compute the shortest rotation that turns that face downward. It updates the
model's native ZYX orientation, rotates its origin around the model bounds
center and lowers the resulting geometry until its minimum Z is zero. The
operation ignores modifier overlays and commits one atomic transform step, so
it participates in undo and preserves the active viewport camera while the
preview refreshes. Mouse clicks and touch taps select the face.
Auto-orient selected runs in a background worker. Full builds use OrcaSlicer's
native `orientation::orient` solver; frontend-only builds use a bounded
face-normal height and contact-area fallback. Each returned world rotation is
applied around the model bounds center, lowered onto the bed, and committed as
one undoable batch. The result is discarded if selected models or their
preview geometry change before the worker completes.
Model and toolpath viewports share named camera controls and the native `Ctrl+0`
through `Ctrl+7` shortcuts for default, top, bottom, front, rear, left, right
and current-plate views. Commands act on the active 3D workspace; from a
non-visual workspace they open Prepare. Each view updates Wt's client-side
camera matrix while retaining browser-side orbit and zoom from the new
viewpoint.

Each uploaded model can carry validated X/Y/Z translation, X/Y/Z rotation,
axis mirroring and uniform scale. Models can also be duplicated, deleted or
returned to automatic arrangement by clearing their transforms. The same
transform is applied before preview extraction,
slicing and 3MF archival. A project with explicit transforms skips automatic
arrangement so the requested placement is preserved.

The native preview adapter reports each model's `ModelObject` and `ModelVolume`
structure to the Wt model cards. Object and part names can be edited and are
applied before preview, slicing, STL export and native 3MF save. Visibility is
originally a viewport concern: hiding an object, model part or rendered
modifier removes its triangles from the web model preview while leaving it in the printable file
data. Multi-instance objects expose individual instance rows with independent
visibility and Printable flags. Object-level toggles update every instance;
the flags then map to native `ModelInstance` values, so excluded copies are
omitted by slicing and saved in native project build items. The sidecar
persists both kinds of state and the
50-step history restores them with the rest of the session model. On
multi-volume models, editable normal, negative, parameter-modifier,
support-enforcer and support-blocker types can be switched without replacing
the geometry, while each object must retain at least one normal model part.
The conversion is applied to the native `ModelVolume::type`, participates in
undo and slice freshness, and round-trips through native 3MF and `OWM10`.
Negative volumes render as red overlays, parameter modifiers in purple,
support blockers in amber and support enforcers in green. Imported seam-paint
types remain read-only in the web type selector.

Each object can also create editable cube, cylinder, sphere, cone and torus
volumes as model parts, negative cuts, parameter modifiers, support enforcers
or support blockers. Dimensions, object-local offsets and rotations are
validated, undoable and applied before file transforms, so primitives follow
moving, rotating or scaling the uploaded model. Native `ModelVolume` geometry is
created before preview, slicing, STL export and native 3MF save; reopening a web
project reconstructs the primitive from its bounded `OWM10` descriptor. Removed
primitives participate in undo, and an object must retain at least one model
part.

The Build plate card can also create a native text object. The background
worker turns UTF-8 text into glyph outlines with OrcaSlicer's `text2vshapes()`
and `union_with_delta()`, extrudes them with `polygons2model()`, and attaches
the editable `TextConfiguration` and `EmbossShape` metadata before writing a
standard BBS 3MF. Six bundled Latin, Korean and Simplified Chinese fonts are
selectable, along with text height, extrusion depth and Z rotation. The new
object is centered on the active printer's printable area, added as one
undoable project step, and then follows the ordinary preview, transform,
slicing, export and project-save paths. When one model is selected, the same
form can enter a viewport placement mode: clicking a visible face attaches
raised text as a native `MODEL_PART`, or engraving as a `NEGATIVE_VOLUME`, using
OrcaSlicer's surface-normal transformation. The modified object is replaced as
one derived 3MF source and remains undoable. Text is projected onto the clicked
plane rather than wrapped or cut to curved underlying geometry. Installed builds
place the fonts under `share/orcaslicer-web/fonts`; `ORCA_WEB_FONT_DIR` overrides
that location.

Plane cutting runs through the native `Slic3r::Cut` engine on a background
worker. The object controls offer an X, Y or Z cutting plane positioned from 0
to 100 percent between the selected object's minimum and maximum bounds, with
independent Keep upper and Keep lower flags. Separate pieces become independent
editable models, while Keep halves as parts preserves both halves inside one
model object for multi-part handling. The initial implementation accepts model
files containing one object; preview, slicing, STL export and native 3MF save
then use the generated `.3mf` sources. A cut is one undoable session step, the
source file remains available for undo and redo, and a completed result is
discarded if the active plate or model changes while the worker runs. The
standalone frontend reports that native plane-cut support is unavailable.

Model parts can also be simplified with OrcaSlicer's native quadric
edge-collapse implementation. The part controls accept a triangle reduction
ratio strictly below 100 percent, run on the background worker, and preserve
existing native paint mappings before writing the simplified volume into the
model. The resulting `.3mf` replaces the source model as one atomic undoable
step, retains the source for undo and redo, and feeds the same preview, slicing,
STL export and project archive paths. A stale result is discarded if the active
plate or model changes during calculation. The standalone frontend reports that
mesh simplification is unavailable.

Object and part controls also expose native mesh repair through
`ModelVolume::repair`. Repair runs on the background worker and can rebuild all
mesh volumes of an object or one selected part into closed, consistently
oriented solids while retaining painted facets. The result reports welded
vertices, removed triangles, reversed and removed shells, filled holes and
fixed self-intersections. A clean mesh reports that no changes were needed and
leaves the project untouched. Modified geometry is written as one `.3mf`, enters
session history as one undoable source replacement, and is discarded if the
model or plate changes before completion. The standalone frontend reports that
native mesh repair is unavailable.

Every model part also offers **Replace part with file**. The selected 3D file
must contain one object with one model part. Replacement runs on the background
worker using OrcaSlicer's native volume replacement semantics: the new part is
centered and placed on the bed, then receives the old part's transformation,
configuration, volume type, material and source-unit conversion. Existing paint
is remapped onto the replacement mesh, the old part is removed, and the object
is re-dropped and sorted as native OrcaSlicer does. The resulting complete
`.3mf` replaces the source model as one undoable step and refreshes the
preview, slicing, STL export and project archive paths. The uploaded spool file
is copied into the browser session before the worker starts and removed when
the worker finishes. The standalone frontend omits this control because native
model replacement is unavailable.

Two selected models can be combined with native mesh union, difference or
intersection. Each model is first reduced in world coordinates to its printed
solid: normal parts are united and negative volumes are subtracted across the
model's instances. The requested boolean then runs through OrcaSlicer's
multi-mesh `MeshBoolean::ops` implementation on a background worker. The first
selected model supplies the result object name and settings; the result replaces
both inputs as one atomic undoable model and feeds preview, slicing, STL export
and project archives. This initial object-level implementation deliberately
treats each selected model file as one solid; support blockers, parameter
modifiers and painted-facet remapping into the new result are not yet carried
over. The standalone frontend reports that mesh boolean support is unavailable.

Each model object also exposes a background Split tool. Separate objects mode
uses `ModelObject::split` to turn disconnected shells or independent solid parts
into individually movable model cards; Separate parts mode uses
`ModelVolume::split` to expand one part into editable model parts while keeping
the object. Native splitting preserves applicable object and part settings,
instances and remappable painted facets. Up to 64 object outputs are written as
self-contained `.3mf` files and replace the source as one undoable action;
split-part output remains one model file. Preview, slicing, export and project
archives consume the generated sources, and results are discarded if the model
or plate changes while the worker runs. The standalone frontend reports that
native splitting is unavailable.

The Prepare viewport also exposes a Brim ears tool. Clicking a visible surface
on the single selected model places a custom first-layer brim ear at that X/Y
location, with an editable radius from 0.1 to 100 mm. The preview worker reports
each object instance's forward and inverse matrix, so browser-space picks are
stored in object-local coordinates and the green WebGL pin follows later model
transformations. Ears are validated, bounded, undoable and included in the
slicing fingerprint so changing them stales prior G-code. Each object's ear
list can be edited, cleared, and switched to the Painted brim type from the
same panel. Native saves write the points through `ModelObject::brim_points`,
while the web project sidecar upgrades to `OWM11` and keeps `OWM8` through
`OWM10` readable. Dragging existing ears or resolving them against an up-to-date
first-layer contour is not implemented in the web tool yet.

The viewport also offers a **Paint facets** tool for the single selected model.
Smart fill performs an OrcaSlicer `TriangleSelector` connected fill bounded by
the chosen facet-angle threshold. Planar fill uses the upstream coplanar
selection, with an offset from the clicked plane and an optional connection
restriction, and persists the native facet state for
support enforcers/blockers, seam enforcers/blockers, fuzzy skin or a numbered
filament slot. Erase actions paint the native `NONE` state. The preview worker
emits separate paint overlay ranges for every annotation, so support, seam,
fuzzy-skin and filament paint remain visible after the native 3MF reloads. Each
modified paint state is written with `store_bbs_3mf` as one undoable derived
model replacement and feeds preview, slicing, export and project archives. The
single-volume BBS 3MF loader now also restores fuzzy-skin and painted-modifier
facets. The Paint tool supports smart fill, planar fill and 0.4–8 mm spherical
brush strokes; a drag samples rays every few screen pixels and commits one
native 3MF replacement. Consecutive brush samples use the upstream capsule
cursor, so the stroke interpolates between samples instead of leaving separate
circular paint patches. Fill-angle, planar offset, connection and overhang-only
filters with an adjustable threshold are available across the paint operations.
Gap fill and section-clipped painting are not yet exposed in Wt.
Painted fuzzy skin and support facets still follow the selected profile's
`fuzzy_skin` and support-generation settings when slicing.

Object and part settings are edited inline with the same searchable, batched
native-settings control used for project-wide settings. The native preview
adapter captures bounded object and volume configuration maps so existing 3MF
overrides are retained even when a key is not editable in the web interface.
Editable scalar choices come from the intersection of `PrintObjectConfig` and
`PrintRegionConfig` for objects, and `PrintRegionConfig` for parts. Values
inherit the current global profile and its applied overrides; blank fields
remove only the corresponding object or part settings, preserving unsupported
native entries. Validated maps are assigned to `ModelObject::config` and
`ModelVolume::config` before preview, slicing, export and native 3MF save, are
stored in the `OWM10` sidecar, participate in the 50-step history, and stale
affected slice results through the session fingerprint.

Each object also exposes variable layer height controls. Adaptive generation
runs OrcaSlicer's native `layer_height_profile_adaptive` algorithm with a
quality factor from 0 to 1; smoothing uses the native Gaussian profile
smoother with radius 1 to 10 and an optional keep-minimum setting; and Reset
returns the object to its selected layer height. The background calculation
uses the same transformed geometry, resolved profiles, plate settings and
object configurations as slicing. The resulting bounded `(z, layer_height)`
pairs are assigned to `ModelObject::layer_height_profile` before preview,
slicing, STL export and native 3MF save. Profiles participate in the 50-step
undo history, invalidate affected slice results through the session
fingerprint, survive native 3MF project round-trips, and are retained in the
`OWM10` sidecar. A reset clears any imported native profile as well as a web
profile.

The upload card accepts files through Wt's multi-file picker and through native
browser drag-and-drop. The frame's Add model button, import command and Open
project command reuse the same picker; Open project narrows the browser filter
to 3MF while 3MF archive inspection still detects project profiles. Dropped or
selected files are spooled through the ordinary `WFileUpload` path before the
session store adopts them.

Model additions, transforms, duplication, deletion and auto-arrangement share
a bounded 50-step undo/redo history. The object list can select several models
and duplicate, cut, copy, paste, delete, center, drop, fit, rotate or reset them
as one atomic history step. `Ctrl+K` clones the current model selection; the
clipboard also follows the native `Ctrl+X`, `Ctrl+C` and `Ctrl+V` chords and
survives switching workspaces within the browser session. Arrow keys move the
selected models in 10 mm steps, and Page Up/Page Down rotate them around Z in
45 degree steps; these placement shortcuts repeat while held and are ignored in
text fields.
The batch transform panel applies relative XYZ movement and rotation, uniform
scale, and axis mirroring to the complete selection as one validated undo step.
Files referenced only by deleted or undone states remain in the session
directory until the project is cleared.

**Fill bed with copies** repeats the first printable instance of the single
selected model across the free space of the active plate. OrcaSlicer's native
arrangement engine keeps every existing printable instance on the plate fixed,
packs up to 1024 additional copies, and returns their exact offsets and Z
rotations. The appended instances enter model history as one undo step, feed
preview, slicing, export and project state, and stale affected slice results
through the normal fingerprint. The selected model and active plate must remain
unchanged while the background worker runs, and locked plates reject the
operation.

The application frame translates the native global and object-list keyboard
shortcuts through a browser key handler and a server-side command dispatcher.
It handles project save, slicing, workspace switching, preferences, setting
search, model selection, undo/redo, deletion and auto-arrangement while leaving
text editing and browser defaults untouched where a command does not apply.
Pressing `Shift+?` or using Preferences opens the shortcut reference from any
non-editing view.

A frame-level status bar remains visible across workspaces. It reports the model
and selected-profile summary, live or completed background slicing state, and
provides a direct action back to Preview when a slice is running or has a result.
All asynchronous producers share one session push counter, so overlapping model
preview, project inspection/export, slicing, project-save and device requests
cannot disable each other's Wt updates.

Slice state and generated G-code are retained independently for every build
plate. Preview can slice the active plate or queue every populated plate with
"Slice all plates"; the frame schedules one native worker at a time, waits for
the previous worker to become idle, reports overall progress and keeps each
completed plate's result and download available when the user switches plates.
Canceling the batch stops the active worker and clears pending plates. The
latest successful plate also remains available to the Device workspace for
printing. Each result records a fingerprint of the plate's slicing inputs and
the selected profile/settings revision; geometry, printable state, names,
plate overrides, profile choices or undo/redo can stale only the affected
plate. Stale G-code is withheld from Preview and cleared from Device instead of
being presented as current. View-only visibility changes do not stale a slice.

Preview can also open an existing `.gcode` file through OrcaSlicer's native
`GCodeProcessor`. The 256 MiB ceiling is checked before parsing; the file is
retained in the browser session, parsed on a background worker, and converted
to the same color, layer and feature buffers used by sliced output. The opened
file supports cancellation, G-code download, layer/feature filters and the
Device workspace print action. Parsing and visualization share the same
toolpath builder as the slicing pipeline so imported and sliced files expose
the same filter and shader behavior. The Wt request ceiling accommodates the
application's 1 GiB model-upload validation and multipart framing.

Completed slices carry a second viewport buffer built directly from
`GCodeProcessorResult` moves. Extrusions become top-surface ribbon triangles
using the parsed bead width and height, while travel moves remain colored line
segments. Vertices record role colour, layer identifier and path kind. The
Preview slider and travel toggle update browser shader uniforms without
reloading the model or reparsing the G-code. Independent first and last layer
sliders filter the complete ribbon and travel buffers to a selected range.
Each extrusion carries a feature category for walls, infill, support material,
and skirt/brim geometry. The browser can hide or reveal those categories
independently while retaining layer and travel filters. The viewport can color
paths by detailed role, broad feature category, or monochrome without changing
buffers.
The selector also provides normalized height, acceleration, temperature,
layer-time, print-speed, and volumetric-flow ramps from values already attached
to each toolpath vertex. A compact legend reports the active numeric range.

The Device panel connects to Moonraker/Klipper HTTP endpoints. Connection
credentials remain in the Wt session, are sent as `X-Api-Key`, and are never
written to projects or displayed in status text. Connection checks and G-code
uploads run OrcaSlicer's upstream `PrintHost` implementations for Moonraker and
OctoPrint instead of duplicating their request formats. The synchronous host
clients run on a background worker, and progress plus completion are marshalled
back to the Wt session; printer traffic never runs from browser JavaScript or
exposes the API key to the browser. A successful slice becomes the current
printable G-code, and the Device panel can also accept a local `.gcode` file.
Uploads request start-on-upload, followed by pause, resume, and cancel controls.
Server uploads are capped at 64 MiB.
Status refreshes, Moonraker queue/history/webcam operations, and direct printer
controls continue to use Wt's asynchronous server-side HTTP client. OctoPrint
status uses `/api/printer` with nozzle/bed temperatures, and `/api/job`
commands handle pause, resume and cancel. Moonraker's
queue, history, webcam, console and motion panels are hidden while OctoPrint is
selected because those controls use Moonraker-specific APIs.
The host selector also offers PrusaLink and PrusaConnect. Connection checks and
G-code uploads run through OrcaSlicer's upstream `PrusaLink` and `PrusaConnect`
client classes, including capability-driven PUT versus form uploads, API-key
authentication and start-after-upload requests. Live status, pause, resume and
cancel controls remain limited to Moonraker and OctoPrint because the web panel
does not yet implement the PrusaLink monitoring API. Both newer host choices
persist in the bounded HttpOnly connection preference cookie.
Duet, AstroBox, ESP3D and FlashAir connections use their upstream `PrintHost`
clients for testing and uploads as well. Duet accepts its password through the
API-key field, AstroBox uses an API key, and ESP3D strips the canonical URL
scheme before handing its host to the client (which requires an HTTP endpoint).
Uploads to Duet, AstroBox and ESP3D request start-after-upload, while FlashAir
stores the G-code on its SD card without claiming that a print started. Their
selected host values survive browser reloads in the same HttpOnly cookie; live
monitoring and direct pause/resume/cancel controls remain limited to the host
types whose monitoring APIs have been ported to Wt.
Flashforge connections use the upstream `Flashforge` client. Supplying both a
serial number and access code selects its local HTTP API on printer port 8898
for connection tests and start-after-upload requests. Without that pair, the
client falls back to Flashforge's serial TCP protocol on port 8899. The serial
number and access code remain in the Wt session and are never sent from browser
JavaScript or written to project files.
The Device panel can run the upstream UDP LAN discovery on the server and
populate the endpoint and serial number from a discovered printer. The browser
never sends discovery traffic; the user still enters the local API access code
before testing or using authenticated local API operations.
For local API uploads, the Device panel can read the printer's IFS material
slots through the same upstream `fetch_material_slots()` implementation used by
the desktop send dialog. It resolves the selected printer and filament profiles
through `libslic3r`, limits the mapping to filament tools present in the current
G-code, then maps each tool to a loaded slot with the same material family and
closest color. The user can review or change each mapping
before uploading. Leveling, time-lapse, material-station, flow-calibration and
mapping selections are sent as server-side `extended_info` headers by
`Flashforge::upload()`; browser JavaScript never contacts the printer. The
leveling, time-lapse, IFS and flow-calibration choices persist in the bounded
HttpOnly connection preference cookies.
For authenticated local API connections, the Device panel reads live status
through `Flashforge::fetch_status()`: printer state, filename, nozzle and bed
temperatures and targets, part-fan speed, elapsed time, progress, layer count
and firmware error code. Status can be refreshed on demand or every three
seconds. The same server-side `Flashforge` client handles pause, resume,
cancel, nozzle and bed temperature targets, and part-fan speed; command results
are marshalled back to Wt, and browsers never send requests to the printer.
The print queue can be refreshed, started, and edited by removing a selected
job through Moonraker's queue endpoints. Recent job history can be refreshed
through Moonraker's history API. Discovered webcam snapshots are fetched by the
server with the session API key and republished as browser resources, avoiding
credential-bearing image URLs. When Moonraker exposes several cameras, the
Device page lets the user select which snapshot to refresh. An optional
three-second timer refreshes the selected snapshot without disabling other job
controls or replacing the visible status for background requests.

`SessionStore` copies an upload out of Wt's temporary spool directory into a
directory owned by that browser session. Removing the project or ending the
session removes those files.
