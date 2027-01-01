# OrcaWebUI

**OrcaWebUI is an unofficial Web UI fork of OrcaSlicer, not affiliated with SoftFever or the OrcaSlicer project.**

OrcaWebUI replaces OrcaSlicer's wxWidgets desktop interface with a Wt web
application while retaining the native `libslic3r` slicing engine and upstream
printer-host implementations. Model processing, slicing and printer
communication run on the server; browsers provide the interface and use WebGL
for model and toolpath previews.

## Upstream fork point

- **Upstream project:** [OrcaSlicer](https://github.com/OrcaSlicer/OrcaSlicer)
- **Upstream version:** `2.6.0-dev` (`SLIC3R_VERSION` `02.08.01.55`)
- **Fork commit:** [`f4873bcfff671581c1da22ff502a668c2d535aea`](https://github.com/OrcaSlicer/OrcaSlicer/commit/f4873bcfff671581c1da22ff502a668c2d535aea)
- **Upstream commit date:** 2026-12-30

That commit is the parent of the first OrcaWebUI-specific commit,
`46af3162c3633c9391b5a4659011912618da8990`.

This fork is independently maintained. SoftFever and the OrcaSlicer project do
not endorse, sponsor or support OrcaWebUI. OrcaWebUI uses its own project name
and web presentation and does not use the upstream logo or website to suggest
endorsement.

## Features in this fork

- A Wt-based browser interface with Prepare, Preview, Device, Project and
  Preferences workspaces.
- Server-side slicing and native project, profile, model and toolpath
  operations through `libslic3r`.
- Native OrcaSlicer printers, processes and filament profiles, including
  multi-filament mappings and per-object settings.
- Native temperature, volumetric-speed, pressure-advance line/tower/pattern,
  flow-ratio (coarse, fine and YOLO), retraction, VFA, cornering and input-shaping
  calibration generation, including VFA auto-adjust and multi-axis shaper
  controls, belt-printer geometry, measured-result application, direct preview
  and printer handoff.
- Server-side print-host integrations for FlashForge, including LAN printer
  discovery, IFS material mapping, local API print options, live status and
  temperature, fan and print-job controls, plus other upstream print hosts.
- Built-in Model Context Protocol (MCP) server exposed at `/mcp` over HTTP/HTTPS
  (ports `3000`/`3001`) with Bearer token authentication, headless slicing/model
  tools, and live browser session inspection/sync.
- A multi-stage Docker image with HTTP and HTTPS endpoints, persistent
  configuration and optional basic authentication.

The detailed web implementation and supported operations are documented in
[`src/webgui/README.md`](src/webgui/README.md).

## Run with Docker

Build the image with:

```sh
docker build --build-arg BUILD_JOBS="$(nproc)" -t orcawebui:latest .
```

Run it with a persistent configuration volume:

```sh
docker run -d \
  --name orcawebui \
  -e PUID=1000 -e PGID=1000 -e TZ=Etc/UTC \
  -p 3000:3000 -p 3001:3001 \
  -v /path/to/config:/config \
  orcawebui:latest
```

Open `http://localhost:3000/`. The image also serves self-signed HTTPS on
port `3001`; see the web UI README for authentication, thread count and
LinuxServer-style Compose replacement settings.

## Source builds

The Wt frontend can also be built on its own without the native slicing engine:

```sh
cmake -S src/webgui -B build-web -DCMAKE_PREFIX_PATH=/path/to/wt
cmake --build build-web --target OrcaSlicerWeb
./build-web/OrcaSlicerWeb
```

See [`src/webgui/README.md`](src/webgui/README.md) for the full-engine and
standalone build options.

## License and attribution

OrcaWebUI contains modified OrcaSlicer code and is distributed under the GNU
Affero General Public License, version 3. See [`LICENSE.txt`](LICENSE.txt) and
the upstream copyright notices. OrcaSlicer, SoftFever and other upstream names
remain the property of their respective owners.
