

# RTT Engine — 3D Engine

![C++](https://img.shields.io/badge/C%2B%2B-17-blue)
![OpenGL](https://img.shields.io/badge/OpenGL-4.5-orange)
![Vulkan](https://img.shields.io/badge/Vulkan-1.0-purple)
![FSR3](https://img.shields.io/badge/FSR3-EASU%2BRCAS-orange)
![Platform](https://img.shields.io/badge/Platform-Linux-6f42c1)
![Tests](https://img.shields.io/badge/Tests-905%20passing%20across%20143%20suites-brightgreen)
![License](https://img.shields.io/badge/License-MIT-green)

**lightweight 3D engine core** built for scalability and high-performance
systems: real-time rendering, animation, motion matching, physics and geospatial
simulation and scientific experimentation — written in **C++17** on a **dual-backend RHI** (OpenGL 4.5 for
low/optimized machines, Vulkan for high-quality rendering) with a **Dear ImGui**
editor. Pick the backend at launch with `--graphics opengl|vulkan` (persisted to
`graphics_api.cfg`). The OpenGL backend drives the full renderer; the Vulkan
backend initializes the device + swapchain and renders the 3D scene (with the
editor UI composited on top) — the two backends render identical scenes to
identical pixels, verified headless via offscreen readback.

The repository ships as a single make target: `make` builds `bin/test_runner`
**and** `bin/engine`. `make run` first runs the **entire test suite (905 tests /
143 suites) as a self-check**, then boots the full engine (renderer, terrain world,
physics, play-mode character with motion matching, follow camera, demo recorder,
GPU profiler and GPS simulation) and runs its main loop.

---
## 🆕 What's New

- **Full test suite green** — 905 tests across 143 suites pass (`make test`); the engine self-check gate runs the same suite before boot.
- **Config-driven engine** — `engine_config.json` drives the character, NPC roster, terrain (chunk size, resolution, height scale, heightmap), terrain material layers, terrain splat PBR (POM / normals / tessellation), vegetation densities, physics, render settings, atmosphere and world objects. `config/world_objects.json` stays in sync with the `world_objects` section (enforced by a test).
- **GL ↔ Vulkan parity** — OpenGL and Vulkan render the same scenes to identical pixels (verified headless via offscreen readback), including instanced rendering, depth, FSR3 EASU + RCAS, motion vectors and SSAO.
- **Vulkan GPU skinning** — 4-bone linear blend skinning in the Vulkan path (descriptor set + triple-buffered skinned vertex SSBO), matching the OpenGL shader.
- **Rendering pipeline** — deferred G-buffer pass + PBR lighting + forward transparents, 3-cascade CSM shadows (PCF), SSAO (half-res, 64-sample kernel + blur), SSR, bloom, auto-exposure, ACES tone mapping and procedural water.
- **Physics constraints** — hinge (with motor and 5-DOF lock), distance and plane constraints, split-impulse penetration resolve, time-of-impact / CCD and character floor snapping.
- **Animation tooling** — hybrid animation graph (FSM + motion matching + blending), skeleton retargeting, playback recorder/player, preview playback (overrides FSM for a selected clip) and in-place character hot-swap.
- **Geospatial tooling** — built-in HTTP status server with an HTML viewer, NMEA feed management, Geo terminal commands and proximity safety geofencing.

---
## Current focus on engine GIF
  
**Hardware Constraint Note**: All benchmarking and tests are conducted on a low-specification machine **AMD Ryzen 3700U with Radeon Vega 10 Integrated Graphics**. This engine has been highly optimized specifically for this hardware architecture. Because this integrated card shares system memory and features exceptionally rigid memory-layout constraints, minor programmatic inaccuracies or oversized data transfers easily trigger full VRAM saturation and GPU driver context losses (crashes). Therefore, data systems—such as our virtualized geometry pipeline—are completely GPU-driven and written using strict, high-performance C++ memory layouts. On discrete, higher-tier desktop graphics cards, the performance will scale substantially higher, but our primary development philosophy remains strictly bound to extracting maximum performance from constrained, low-spec hardware

**NOTE** GIFs take time to load due to being heavy uncompressed files >2mb. The physics system now has unit test coverage (collision, constraints, character controller, floor snap); editor-side physics authoring is still a work in progress.


(Engine core) NPC tests. this test uses wasd spceifically single direction key W for driving motion. Near grazing smear of the terrain ... looks better from far looks worse closer to the terrain but solves the artifact stretching issue by re-projecting uv on cliffs or high points instead of strecthing the texture causing the artifact where cliffs look smeared or stretched. 


  <img width="400" height="225" alt="2026-11-07 07-55-38" src="https://github.com/user-attachments/assets/01eccd9c-40a8-4fb9-9f7e-91b0dbef2a7b" />

  <img width="400" height="225" alt="2026-11-07 08-09-49(1)(1)" src="https://github.com/user-attachments/assets/33651606-72c9-46c1-868e-08715d0584ae" />

(Engine core) Cam tests & Animation Tests (Motion matching...the question: is the kd-tree i.e avx2 available, selecting correct poses?)

  <img width="400" height="225" alt="2026-11-08 17-17-35" src="https://github.com/user-attachments/assets/561496e6-fabd-419a-bbe3-bf4e3064e2c6" />
  
  <img width="400" height="225" alt="2026-11-08 18-40-24" src="https://github.com/user-attachments/assets/bd1759fa-2215-469a-85e7-522d28c713c0" />

(Engine core) visual debug and benchmark panel for animation i.e skeletal pose, Leg inverse-kinematic, hips-cervical dampening for steeper slopes do they drop to reasonable limits to avoid stretching from legs trying to correct feet when planting to the floor its a bit tricky to do because terrains can differ and its not always true if terrain is not a flat surface which brings in the physics system using continuous collision detection and using  raycast from object/model to floor for each lock and release (Left foot -> <-right foot) to test how far off the ground the model is and continuously detect a contact point for each foot planting should help alot i would think although tunneling could be an issue if an object is moving too fast it could appear like its shaking violently or sliding are possible bugs which i  may face with this approach but its better for future proof and robust animations.. anyway heres some gifs :)

<img width="214" height="120" alt="Adobe Express - sk3(1)" src="https://github.com/user-attachments/assets/fb0289cc-944a-4cb8-adfb-6b230547861e" />

<img width="400" height="225" alt="sk(1)(1)" src="https://github.com/user-attachments/assets/481d119d-fc93-4cb7-8a62-a2a9bddd5fa3" />

<img width="400" height="225" alt="sk2(1)(1)" src="https://github.com/user-attachments/assets/2c3ba208-9a3b-4563-98c5-6fe1378580c4" />


---
## ✨ Features

### Core Systems
- **Real-time Rendering** — OpenGL 4.5 with batching, instancing, frustum culling and a persistent buffer pool
- **Deferred + Forward+ Pipeline** — deferred G-buffer (view-space position, normal, albedo/metallic, roughness/AO/emissive, depth) → screen-space PBR lighting → forward pass for transparents; clustered/Forward+ light binning for the forward path (`renderer/DeferredRenderer.h`, `lighting/ClusteredForward.h`)
- **Render Hardware Interface (RHI)** — dual-backend abstraction in `rhi/`: OpenGL (low/optimized, default, full renderer) and Vulkan (high quality — device/swapchain, depth-tested instanced scene rendering, SPIR-V pipelines compiled from GLSL with `glslc`, GPU skinned-character pipeline). Both backends render the same scenes to identical pixels, verified headless via offscreen readback. The Vulkan backend also draws the ImGui editor UI into the swapchain (`imgui_impl_vulkan`) over the 3D scene, and supports a swapchain scene + ImGui overlay.
- **Shadows** — 3-cascade cascaded shadow maps (logarithmic splits) with PCF filtering (`renderer/ShadowMapper.h`)
- **Screen-Space Effects** — SSAO (64-sample hemisphere kernel, half-res, separable blur, composite) and SSR (screen-space ray march + blur + composite), on GL and Vulkan (SSAO parity tested)
- **Post-Processing** — bloom extract + Gaussian blur, log-average auto-exposure, ACES tone mapping and gamma output (`renderer/PostProcess.h`)
- **Procedural Water** — wave-animated, semi-transparent water plane driven by a CVar sea level; normals, sun glint, tint and foam are generated in-shader from the shared `LightingEnvironment` (`renderer/WaterRenderer.h`)
- **Terrain Rendering** — 4-layer splat PBR with parallax occlusion mapping, normal mapping and GPU tessellation; RVT-style terrain texture baking (`shaderSystem/terrain_splat.*`, `world/Terrain.*`)
- **FSR3 Upscaling** — AMD FidelityFX Super Resolution spatial upscaling (EASU edge-directed 4-tap upscaler) plus RCAS sharpness, compiled to compute/SPIR-V at build time; a GLSL 3.30 port of the canonical 12-tap filter backs the GL path (Phase 4+).
- **Motion Vectors** — previous-frame model matrices (`OffscreenInstance.prevModel`, offset 80) feed per-pixel screen-space velocity (RG32f) for temporal reprojection (Phase 3).
- **PBR Materials** — Cook-Torrance BRDF (GGX distribution, Smith visibility, Fresnel-Schlick), ACES tone-mapping and gamma-correct output, shared math across both RHI backends.
- **Distance Fog** — exponential-squared fog with an authoring horizon color; disabled by default so the GL↔Vulkan parity tests stay pixel-identical.
- **Clustered / Forward+ Lighting** — logarithmic-Z, uniform-XY-tiled light binning (CPU layer, `lighting/ClusteredForward.h`) over an inward-facing 6-plane cluster test against light bounding spheres; consumes the unified `LightingEnvironment`.
- **Physical Sky** — analytic Rayleigh + Mie + sun-disk radiance model (`lighting/PhysicalSky.h`) feeding the skybox/scatter tile.
- **CVar Console** — dependency-free runtime variable registry (`lighting/CVar.h`) with O(1) handle access and live `config/cvars.ini` persistence for artist iteration.
- **Physics System** — GJK/EPA collision detection, rigid bodies, character controller, time-of-impact / CCD and constraint solver: plane, distance, hinge, hinge motor, 5-DOF hinge lock, split-impulse penetration resolve and character floor snapping (`physicsSystem/`)
- **Motion Matching** — trajectory prediction, KD-tree pose search (SIMD/AVX2 build path), transition graph and transition clip generation (`motionMatching/`)
- **Animation System** — locomotion FSM, hybrid animation graph (FSM + motion matching + blending), GPU skinning (GL + Vulkan), foot planting / two-bone leg IK, skeleton retargeting, playback recorder/player, preview playback and in-place hot-swap (`animationSystem/`)
- **World System** — chunked terrain with LOD and async chunk loading, vegetation scattering, RVT-style terrain pipeline, world-object placement with physics colliders and heightfield terrain import (`world/`)
- **Lighting System** — dynamic + clustered lighting with UBO-based light management and a single canonical `LightingEnvironment`
- **Memory Management** — Custom memory arenas, memory pools, asset management, texture size budget checks and caching
- **Geospatial System** — GPS tracking, NMEA feed management, InfluxDB time-series storage, Kalman/TFLite predictive models, proximity safety geofencing, a built-in HTTP status server with an HTML viewer, a Geo terminal, and terrain-projected digital-twin visualization (Phase 5)
- **Virtualized Geometry** — Optional cluster lists per mesh drive GPU-driven culling (`vkCmdDrawIndexedIndirect` on Vulkan) instead of per-instance draw call dispatch (Phase 1+).
- **Configuration** — `engine_config.json` (character, NPCs, terrain, terrain material, terrain splat PBR, vegetation, physics, render, atmosphere, world objects) and `config/world_objects.json`; both are editable from the editor and persisted with `Config::saveConfig`.

### Editor (Dear ImGui)
- **Dark theme** with toolbar, menu bar, and tabbed panels (Outliner / Layers / World / **Geo**)
- **Graphics backend toggle** — **View → Graphics** switches OpenGL ↔ Vulkan for the next launch (persisted to `graphics_api.cfg`); on Vulkan the editor UI itself renders through the swapchain (`imgui_impl_vulkan`) over the 3D scene
- **Geo tracking panel** — live GPS fix, NMEA feeds, Kalman trajectory prediction, InfluxDB storage, all wired into the left panel (F8)
- **Engine Settings panel** — edits terrain, terrain splat PBR, vegetation, world objects and other config live; persists to `engine_config.json`
- **Transform gizmos** — Translate / Rotate / Scale tools
- **Click-to-select picking** — Ray-pick entities in the viewport
- **Entity management** — Create, duplicate, delete, rename (with undo/redo)
- **Inspector** — Edit transform, mesh/material and model properties
- **Scene save/load** — JSON serialization (`scene.json`)
- **Animation tools** — playback recorder/player, preview playback of a selected clip, profile ring for the live IK debug panel
- **Camera modes** — FreeFly, ThirdPerson, FirstPerson, Orbit, Cinematic
- **GPU Profiler** — Hierarchical, persistent GPU/CPU timing with frame-history graphs and CSV export (`AdvancedGPUProfiler`)
- **Debug rendering** — Skeleton debug, physics debug, trajectory overlay
- **UI** — phosphor icon set, outliner cache, UI layout/config persistence (`imgui.ini`, `engine_ui.ini`, `ui_panel.cfg`), ImGui stack audit tool (`tools/imgui_stack_audit.py`)

### Engine Entry Point (`test.cpp`)
- **Self-check gate** — runs all 905 unit + integration tests (143 suites) before boot; refuses to boot on failure
- **Play mode** — third-person character with locomotion FSM + motion matching + foot IK on live terrain
- **Scripted cinematic demo** — idle → walk → run → jump → return loop (`CinematicDemo`)
- **Demo recorder** — keyframe camera path recording/playback (`DemoRecorder`)
- **Geospatial sim** — simulated GPS walking track wired into the running engine (`GeoAPI`)
- **Headless mode** — bounded, deterministic (fixed 60 Hz) run for CI with a full engine summary
- **GL-free fallback** — logic simulation of the character + matcher when no OpenGL context exists

---

## 🚀 Quick Start

### Prerequisites (Ubuntu 24.04+)

```bash
sudo apt install build-essential git \
  libglfw3-dev libglew-dev libglm-dev libeigen3-dev libassimp-dev \
  libjsoncpp-dev libcurl4-openssl-dev libopenal-dev libgtest-dev
```

**Optional (Vulkan backend & FSR3):** the Vulkan SDK (for `glslc` and the Vulkan headers/loader) — `make` compiles the RHI GLSL shaders to SPIR-V at build time. The Vulkan backend and the FSR3 compute shaders are built regardless; Vulkan is only *used* at runtime if a driver is present or `--graphics vulkan` is passed.

### Build

```bash
cd "3D GAME ENGINE"
make            # Build bin/test_runner + bin/engine (debug, -g -O0 -DDEBUG)
make editor     # Also build bin/editor_app (ImGui editor application)
make engine     # Build just bin/engine (self-check + engine entry point)
```

`make` (default) builds **both** the test runner and the engine app. The engine app's `main` lives in `test.cpp`; it runs the 905-test self-check first, then boots the engine. `make editor` additionally builds `src/editor_main.cpp` → `bin/editor_app`.

### Run the Engine (interactive)

```bash
make run            # build (if needed) + run bin/engine
./bin/engine        # run directly; picks backend from graphics_api.cfg (opengl)
./bin/engine --graphics vulkan   # force high-quality Vulkan backend (next launch)
```

This builds `bin/engine`, runs the full 905-test self-check, and — if everything
passes — opens the engine window. Boot into the scripted cinematic demo; press any
movement key to take control.

| Flag / Env | Effect |
|-----------|--------|
| `--graphics opengl\|vulkan` / `RTT_GRAPHICS_API=` | Select the RHI backend for this run |
| `--skip-tests` / `RTT_SKIP_TESTS=1` | Skip the test self-check and boot straight into the engine |
| `--headless` / `RTT_HEADLESS=1` | Bounded run with a hidden window (auto-exit; no display → GL-free logic sim) |
| `--frames N` / `RTT_FRAMES=N` | Headless frame budget (default 900) |

### Run the Engine (headless / CI)

```bash
make run-headless            # bounded run, 900 frames
make run-headless FRAMES=300 # custom budget
```

### Editor Application

```bash
make editor   # builds bin/editor_app (ImGui editor, own entry point)
./bin/editor_app --graphics opengl   # low/optimized mode (default)
./bin/editor_app --graphics vulkan   # high-quality mode: live ImGui editor UI
                                     # (menu bar + panels) over the RHI scene
```

### Run Tests

```bash
make test        # run all 905 tests across 143 suites
make test-list   # list every test
```

### Build Modes

```bash
make              # Debug build (default, -g -O0 -DDEBUG)
make MODE=release # Release build (-O2 -DNDEBUG)
make release      # Release build of bin/release/editor_app (separate build tree)
make MODE=asan    # AddressSanitizer build (memory debugging)
make test-memory-debug  # ASan + LeakSanitizer test run
```

> Switching `MODE` reuses `build/` — run `make clean` first when changing modes.
> `make release` uses its own `build/release/` + `bin/release/` trees and leaves the debug build intact.

### Standalone Verification Apps

These are small, self-contained programs built from `tests/` and ship in `bin/`:

| Target | Binary | Purpose |
|--------|--------|---------|
| `make bot-viewport-test` | `bin/bot_viewport_test` | Interactive bot + ImGui viewport harness |
| `make geoterrain-test` | `bin/geoterrain_test` | GeoTerrain Phase 5 terrain-integration demo |
| `make test-terrain-pipeline` | — (gtest filter) | Heightfield sampling + RVT-baking pipeline tests |
| `make repro_static_destruction` | `bin/repro_static_destruction` | Static-destruction crash regression guard (SIGSEGV = regression) |
| `make bench_soa_cache` | `bin/bench_soa_cache` | Headless micro-benchmark (NOT part of the 905-gate) |

The terrain-pipeline regression guard (`geoterrain-test` / `repro_static_destruction`)
covers the terrain heightfield + world-object asset-invariant suites.

---

## 🧪 Test Suites

The Google Test suite covers every engine system (run one at a time with `make <target>`):

| Target | Coverage |
|--------|----------|
| `make test-physics` | Collision (GJK/EPA), gravity, restitution, friction, raycasts, constraint solver (plane / distance / hinge / motor / 5-DOF), character floor snap |
| `make test-motion-matching` | Pose search, KD-tree, gait phase, foot planting, root motion, blending, hybrid FSM, bone SOA |
| `make test-character` | Character controller, terrain snapping |
| `make test-play-mode` | PlayModeController: load, input, jump, crouch, preview, diagnostics |
| `make test-camera` | Third-person follow, modes, collision, smoothing, NaN regression |
| `make test-memory` | Arenas, pools, stack allocators, stats, stress |
| `make test-math` | Vectors, matrices, quaternions, projections, jitter |
| `make test-world` | Terrain heightmaps, chunks, LOD, normals; scene manager |
| `make test-terrain-pipeline` | Heightfield sampling, texel mapping, RVT baking |
| `make test-rhi` | RHI: GL/Vulkan backends, offscreen 3D scenes, depth + instancing, swapchain present, GL↔Vulkan pixel parity, FSR3 EASU + RCAS, motion vectors, SSAO parity, Vulkan skinning |
| `make test-integration` | Input → FSM → motion matching → pose sync, end to end |
| `make test-quick` | Fast subset (skips slow/perf tests) |
| `make test-list` | List all available tests |

Suites without a dedicated target (animation/blending, FBX, ECS, entity manager,
editor, CVar, lighting/Clustered/Forward+/PhysicalSky, Geo, standalone apps) can be
run via gtest filters, e.g. `./bin/test_runner --gtest_filter='RHI*'`. The full list
is available with `make test-list`.

Other tested systems: motion-matching KD-tree SIMD, hot-swap character, preview
playback, playback recorder/player, texture budget, skeleton retargeting, world
importer, world-object culling / async / physics invariants, Geo feeds (NMEA),
Geo HTTP server, 3D Kalman, safety geofence, Geo terminal, terrain bridge, UI
config persistence and viewport rendering safety.

---

## 📁 Project Structure

```
animationSystem/  Locomotion FSM, hybrid graph, motion matching integration, GPU skinning, foot/leg IK, retargeting, hot-swap
boneSystem/       Skeleton definitions, bone debug rendering
cameraSystem/     ThirdPersonCamera, CameraController, cinematic demo script
components/       Core entity/component definitions
demo/             Demo recorder/player, demo configuration
docs/             ARCHITECTURE.md, TROUBLESHOOTING.md, notes/ (per-system design notes)
ecs/              Entity-Component-System (archetypes, blueprints, relationships, events, jobs)
editor/           ImGui editor, PlayModeController, EditorApplication, render pipeline, world manager, playback recorder, Geo terminal
external/         Third-party libraries (Dear ImGui, JetBrains Mono)
geospatial/       GeoAPI: GPS tracking, NMEA feeds, InfluxDB, Kalman/TFLite prediction, safety geofencing, HTTP server, GeoTerrain Phase 5
include/          GLAD OpenGL loader headers (KHR, glad)
lighting/         Clustered/Forward+, Physical Sky, CVar console, LightingEnvironment, RenderFrameContext
memory/           Memory arenas, pools, asset manager
meshSystem/       Mesh loading and optimization
modelSystem/      FBX/GLTF model loading (Assimp), skeleton, skinning
motionMatching/   KD-tree pose search, trajectory prediction, foot planting
physicsSystem/    GJK/EPA collision, rigid bodies, constraint solver (plane/distance/hinge/motor), TOI/CCD, character controller
playerSystem/     Character controller
renderer/         Renderer, DeferredRenderer, SSAO, SSR, post-processing (bloom/auto-exposure/ACES), CSM shadow mapper, procedural water, GPU profilers, debug rendering
rhi/              Render Hardware Interface: RHI.h + OpenGL/Vulkan backends, GLSL→SPIR-V shaders
shaderSystem/     Shader loading, skybox, terrain splat, PBR, post-processing
src/              Editor application main (editor_main.cpp), renderer GLAD loader
tests/            Google Test suite (unit + integration; 905 tests / 143 suites)
tools/            Utility scripts (vtf_to_jpg.py)
utils/            FBXLoader, ModelPlacer helpers
world/            Terrain, vegetation, world objects
config/           Runtime configuration (cvars.ini, graphics_api.cfg, scene.json)
assets/           Character FBX files + locomotion clips (bot.fbx, Idle/Walk/Run/Jump/…)
bin/              Built executables (test_runner, engine, editor_app, standalone apps)
build/            Object files + SPIR-V shaders (generated)
```

**Entry points**
- `test.cpp` — full engine entry point (`make run` / `make engine`): runs the 905-test self-check, then boots the engine main loop.
- `src/editor_main.cpp` — ImGui editor application entry point (`make editor`).
- `tests/test_main.cpp` — Google Test `main()` for the test runner (`make test`).

**Runtime config**
- `graphics_api.cfg` (repo root) — persisted RHI backend toggle (`opengl` | `vulkan`).
- `config/cvars.ini` — persisted CVar overrides (lighting, fog, sun …).
- `config/world_objects.json` — world object placement data.
- `scene.json` (repo root) — last-saved scene (entity/transform layout).
- `imgui.ini` / `engine_ui.ini` — editor UI layout + panel state.

---

## 📊 System Requirements

- **OS:** Linux (Ubuntu 24.04+; other distros supported with the listed packages)
- **OpenGL:** 4.5 Core Profile (4.6+ works; Mesa radeonsi/llvmpipe verified) — the default backend, drives the full renderer
- **Vulkan (optional):** loader + driver for the high-quality backend; `glslc` (Vulkan SDK or `shaderc` package) compiles the RHI shaders to SPIR-V at build time. The OpenGL fallback runs everywhere OpenGL 4.5 is available.
- **Compiler:** GCC 13+ with C++17 support
- **Dependencies:** GLFW, GLAD, GLM, GLEW, Assimp, Dear ImGui, jsoncpp, libcurl, OpenAL, Eigen3, Google Test
- **Optional:** InfluxDB (time-series storage), TensorFlow Lite (ML prediction), Xvfb (headless CI)

---

## 🎮 Engine Controls

| Input | Action |
|-------|--------|
| **WASD** | Move the character |
| **Space** | Jump |
| **Ctrl / C** | Crouch |
| **Shift** | Sprint |
| **F5** | Toggle play mode (character) |
| **F8** | Toggle the Geo tracking panel (GPS / feeds / prediction / storage) |
| **F9** | Toggle the scripted cinematic demo |
| **Esc** | Quit |

---

## 📖 Documentation

- **[Architecture](docs/ARCHITECTURE.md)** — layered system map, entry points, the
  frame loop, per-system internals, and data flow (input → motion matching → render).
- **[Troubleshooting](docs/TROUBLESHOOTING.md)** — missing dependencies, self-check
  failures, the `ASSIMP ERROR` asset warnings, headless runs, crashes (`crash.log`),
  and CI issues.
- **`docs/notes/`** — per-system design and investigation notes (animation,
  camera, lighting, motion matching, memory, rendering, geo, physics, UI).

> Test status: the last full run on 2026-12-22 reported **905 passed, 0 failed**
> (905 tests across 143 suites).

## 📝 License

MIT License — see [LICENSE](LICENSE). Contributions welcome — see [CONTRIBUTING.md](CONTRIBUTING.md).

Copyright (c) 2026 RTT-Dev
