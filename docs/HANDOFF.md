# AceEngine handoff manual

For the next engineer (human or model) continuing this work. Read this whole
file before changing anything. Last updated 2026-11-27, branch `main`.

Contents: 1. What the owner asked for · 2. State of the build (verified vs
not) · 3. Architecture · 4. Build, run, verify · 5. Working rules and
pitfalls · 6. Roadmap. How the renderer works is in [RENDERING.md](RENDERING.md);
terms are explained in [GLOSSARY.md](GLOSSARY.md).

## 1. What the owner asked for

A flexible engine for 2D and 3D games that renders through DX12, Metal and
Vulkan, is intuitive, has a very powerful level editor, and exports to Windows,
macOS, Android and iOS. The first game is a stylized **3D pixel-art** game, and
the engine must support a **path-traced** renderer for it. Other art styles
must remain possible.

**Art direction, clarified by the owner on 2026-11-16:** "3D pixel art" means a
real 3D game (perspective camera, free movement) whose world *is* pixel art —
hand-pixelled textures and sprites — not smooth 3D pushed through a pixelation
filter. Their references: github.com/siliconjungle/shapeshift-labs-ink-studio
(palette ramps + dithering, though built on splats), github.com/remorses/castle-valley
(a painterly world with pixel sprites), and a Reddit r/IndieDev post titled
"After a year of solo dev, my 3D pixel art medieval..." that could not be
fetched (Reddit blocks it); it is very likely Project Shadowglass (Godot,
dark fantasy, "pixel stabilization" with a perspective camera). The owner
re-sent the note on 2026-11-17 with "I want actual pixels art in a 3D world":
pixels must belong to the world, not to the screen.

Research behind the current answer:
- Dylan Ebert, *Texel Splatting* (arXiv 2603.14587, dylanebert.com/texel-splatting,
  MIT code at github.com/dylanebert/texel-splatting, WebGPU): capture cube maps
  from a grid-snapped probe + an eye probe, draw each texel as a world-space quad,
  Bayer-crossfade on cell changes, shade/posterize/outline per texel. 384 texels
  per face; 40 fps on an iPhone 15. Does not handle animated characters.
- tesseractcat, "Replicating the Shadowglass 3D pixel-art technique"
  (tesseractc.at/shadowglass): the same idea with screen-space ray-marched
  reprojection of near/mid/far cube maps; notes texel splatting shimmers less.
- 80.lv interview with Shadowglass's developer: limited palettes/LUTs, point
  filtering, stepped animation, readability from every angle; details withheld.

The engine's answer is `worldPixels` (engine/render/texel_splat.*), on in
`scenes/village.scene.json`, which is the current reference image. Judge every
rendering change against that goal and get the owner's reaction to it.

Decisions the owner made explicitly (do not revisit without asking):

| Topic | Decision |
| --- | --- |
| Graphics layer | **Hand-written backends** behind our own RHI (not SDL_GPU, not wgpu) |
| Languages | Engine in C++20; gameplay in **Lua** |
| Shaders | **HLSL** as the single source language (since 2026-11-29; was Slang), compiled by slangc because DXC has no macOS arm64 release |
| Old OpenGL exercises | Removed (they are in git history before `5bbfab7`) |
| Git | Commit locally on `main` (since 2026-11-18; `engine-v2` was merged and retired); **the owner does every push**; no AI co-author lines in commit messages; commit titles under 72 characters (GitHub Desktop cuts longer ones), details in the body |
| `docs/notes/` | The owner's OpenGL study notes (Phong checklist, Blender UV guide). Not engine docs; keep them |
| Installing tools | Ask first. Approved so far: cmake, ninja, the four Vulkan brew packages, the Slang release in `~/.cache/ace/slang`, `mingw-w64` (D3D12 compile check on macOS); on Windows the LunarG Vulkan SDK (winget `KhronosGroup.VulkanSDK`) |

SDL3 is used for window/input/files only (never for rendering). That choice
was mine, not the owner's; it keeps five platforms' windowing out of scope.

## 2. State of the build: verified vs not

Verified by building, running and looking at screenshots produced with
`--screenshot`. Everything is on macOS 27.2 / Apple M1 Pro unless marked
**Windows**.

Backend status at a glance (2026-11-21):

| Backend | Platform tested | Builds | Runs player + editor | Validation | Image match |
| --- | --- | --- | --- | --- | --- |
| Metal | macOS, M1 Pro; iOS simulator | yes | yes | n/a | reference |
| Vulkan | macOS via MoltenVK | yes | yes | 0 messages | identical to Metal (`main`, `village`, `pathtraced`); `forest` 0.005% (distant ground, not sky) |
| Vulkan | Windows 11, RTX 5070 Ti, NVIDIA driver | yes | yes | 0 messages | reference for D3D12 |
| D3D12 | Windows 11, RTX 5070 Ti | yes (MSVC 14.50) | yes | 0 messages (debug layer) | within 0.005% of Vulkan on the verify scenes, `arena` 0.05% (2026-11-30; RENDERING.md section 11) |

### Backends and platforms

- Metal backend: player (raster and path traced) and editor.
- Vulkan backend through MoltenVK with validation layers on: player (raster
  and path traced) and editor, zero validation messages.
- A from-scratch `cmake -S . -B <dir> -G Ninja` + build with default options.
- **iOS simulator**: `tools/export_ios.sh projects/pixel_demo simulator`, then
  `xcrun simctl boot <device>; simctl install <device> <app>; simctl launch
  <device> com.aceengine.pixeldemo`. The village scene renders full screen on
  an iPhone 17 Pro simulator (Metal). If the screen is black, shut the
  simulator down and use a fresh device; the first attempt hit stale state.
- Offscreen frames (`Device::beginFrame(false)`): `--screenshot`, `--autotest`
  and `--export` runs use a hidden window and never touch the swapchain, so they
  work while the display is asleep. Before this, such runs could stall forever
  at night: macOS stops handing out drawables for an invisible window, so every
  frame was skipped. (A real game skipping frames while hidden is correct.)
- **Windows (2026-11-21, Windows 11, RTX 5070 Ti Laptop + Intel iGPU, MSVC
  14.50 from VS 2026 Build Tools, Vulkan SDK 1.4.363).** The whole engine
  builds warning-free with MSVC; `ace_tests` passes; the DXIL rule in
  `cmake/Shaders.cmake` works. **D3D12 and Vulkan** both run section 4's
  verify commands plus `village` (world pixels) and `projects/forest`
  (path-traced world pixels) with **zero validation messages** (D3D12 debug
  layer, `VK_LAYER_KHRONOS_validation`), and `tools/autotest.sh d3d12 vulkan`
  passes in Git Bash. Images look right. D3D12 picks the high-performance GPU
  (`EnumAdapterByGpuPreference`; the Intel iGPU is listed first) and filters
  the "no optimized clear value" hint (clear colors are per pass).
- **D3D12 vs Vulkan images**: within 0.005% of each other on every
  verify scene (path traced: at most 1/255), `arena` 0.05%, after four fixes
  for compiler-dependent rounding (splat depth tie-break, stars, clouds,
  texel-lighting seed). Numbers, causes and fixes: RENDERING.md section 11.
- **Windows re-check after the HLSL move (2026-11-30, from `77dc216`)**:
  fresh configure and build with no errors or warnings, 11 shaders -> 22
  DXIL + 22 SPIR-V; `ace_tests` passes; `main`, `village`, `pathtraced`,
  `forest`, `arena`, the scripted walk and the editor on D3D12 and Vulkan
  with `--validation`: no messages, no VUID; `tools/autotest.sh d3d12
  vulkan` passes (all 106 steps); View > Shaders shows HLSL and graph on
  both backends (panel pixel-identical). Graph node text is drawn with the
  code font scaled down and looks slightly rough (same on both backends).
- **Fix: wrong slangc on Windows (2026-11-30).** *Symptom:* a fresh
  configure failed to compile `mesh`/`crowd` ("ambiguous reference to 'k'"
  for two sibling `for (int k ...)` loops in `common.hlsli`). *Cause:*
  `find_program` also searched PATH, where the Vulkan SDK puts its own slangc
  (2026.17, legacy HLSL loop scoping), so the pinned 2026.22 was never
  downloaded. *Fix:* `cmake/Shaders.cmake` searches only the pinned release's
  folders (`NO_DEFAULT_PATH`); `-DSLANGC=<path>` still overrides.
  *Evidence:* fresh configure downloads 2026.22 and everything compiles.
  *Open:* nothing.
- **Hardware ray tracing (2026-11-30, Windows, RTX 5070 Ti):** D3D12 (DXR
  1.1) and Vulkan (`VK_KHR_ray_query`) trace the path tracer's rays with the
  RT cores (RENDERING.md sections 3 and 8); Metal keeps the software walk.
  Arena 63 -> 21.5 ms on D3D12. Hardware vs `--software-rays` agree to the
  noise; D3D12 vs Vulkan 0.02%; `--validation` clean on both; `ace_tests`
  and the editor autotest pass. *Open:* the Mac must re-check that Metal
  still builds (`rhi.h` gained defaulted virtuals, `metal_device.mm` a
  `using Device::destroy`) and that `pathtrace_hw` compiles with its slangc;
  AMD and Intel GPUs untested.
- Not checked on Windows: playing or editing by hand, AMD GPUs, the Intel
  iGPU (D3D12 or Vulkan), Windows export; Windows HiDPI may still scale the
  window blurrily (see below).
- **Mac re-check after the Windows changes (2026-11-21):** Metal = Vulkan
  still pixel-identical on `main`, `village`, `pathtraced`; `forest` 0.005%;
  zero validation messages; tests and autotest pass on both.

### Rendering

- Raster sun shadows, direct sampling of emissive triangles in the path tracer,
  a hand-made glTF model (`assets/pine.gltf`), and the pixel-art feature set
  (world-space texel mapping, texel-space lighting, dithering, palette, billboard
  sprites) in `scenes/village.scene.json`: Metal and Vulkan images are identical.
- Sprite sheets/animation, sprite shadows, `Collider` + `Scene::moveAndSlide`
  (unit-tested).
- The path tracer with textures, world texel mapping, cutout sprites, palette
  and per-texel light gathering: `village` with `pathTraced` on, both backends.
- **World pixels** (`worldPixels`): capture/splat geometry and visible-face
  culling unit-tested; Metal = Vulkan pixel-identical; stability measured with
  `tools/measure_shimmer.py` (2026-11-21: world 35.7% / 24.5% vs screen
  39.2% / 26.0%; the depth tie-break changes nothing) and cost re-timed
  (RENDERING.md sections 7 and 12).
- Point lights (`Light.point`, up to 8 nearest the camera, banded; shadows
  only when path traced): lantern light in `house.scene.json`; a night copy
  of the village renders dark with the lantern lighting the path, in every
  mode including path traced, Metal and Vulkan identical. Ramp shading treats
  a white intensity-3 light as fully lit.
- Path-traced world pixels and the denoiser: Metal = Vulkan pixel-identical;
  convergence measured (RENDERING.md section 8).
- Integer pixel scaling (`integerScale`, on by default): measured on 2560x1440
  screenshots, every row and column edge falls on a multiple of the scale (7 in
  `village`, 8 in `main`). The sky gradient is computed per game pixel.

- **Crowds and the arena (2026-11-27, owner's request: a hockey arena with a
  large path-traced crowd of inflatable tube-man fans, pixel-art style, as an
  interview showcase).** `projects/arena` from `tools/make_arena.py`: 18,125
  fans (7 models, 9 clips) plus 10 skaters. Design, numbers and the problems
  met: RENDERING.md section 8b. Verified on macOS: Metal = Vulkan identical
  (raster and path traced, during a celebration), 0 validation messages on
  arena, pixel_demo and forest; `testCrowd` (box BVH, pack validation, 45M
  sampled poses inside their bounds); editor opens the arena. Also changed
  for every scene: temporal reprojection of the path tracer's history,
  power-weighted emissive picking, one sampled point light when there are
  more than 4, emissive x texture, reflections (`reflectivity`, `roughness`).
  Existing images: raster scenes identical; forest 0.0021%; `pathtraced`
  differs only by the new light picking (identical with uniform picking).
  `tools/crowd_model_sheet.py` renders the pack in Blender (headless) as a
  check outside the engine. Not checked: Windows (D3D12/Vulkan, MSVC build;
  only the D3D12 backend compile check and HLSL generation of the new
  shaders ran), the horn sound by ear, the editor by hand.

### Editor and tools

- Editor (redesigned 2026-11-24, owner's request: not the stock ImGui look other
  AI-made engines share). Viewport-first: the scene fills the window; Scene
  list, Inspector/Render/Palette, the tool rail, a view overlay and the
  Assets/Console drawer float over it as notched "pixel" cards; a top bar
  (menus, transport, command palette entry) and a status bar (selection,
  context hints, latest log line). Command palette (Cmd/Ctrl+K: actions,
  entities, files; fuzzy). Scene list: search, type icons, locks, rename in
  place, identical leaf siblings folded into one row (3+). Inspector: label
  column, colored X/Y/Z drags, a reset arrow when a value differs from a
  default-constructed component, searchable Add component. Asset drawer:
  folders, nearest-filtered thumbnails, list/grid, search. Dropping assets on
  the viewport places meshes/prefabs on the surface or applies textures and
  scripts to the entity under the cursor. Play mode draws a colored frame;
  F6 pauses. Crisp HiDPI text (fonts rasterized at the window's pixel
  density). Owner's choices: viewport-first layout, warm pixel-art style.
- `tools/export_macos.sh`: produces a self-contained `.app` (system libraries
  only) that runs from another working directory.
- Unit tests (`build/bin/ace_tests`, also `ctest --test-dir build`): scene
  round trip, tolerant loading, hierarchy, BVH build, move-and-slide,
  raycasts/overlaps, script params, prefabs (including a damaged file with a
  parent cycle), sprite directions, copy/paste, texel-splat geometry and
  visible-face culling, mesh raycasts (`raycastMesh`, used by `ace.ground`).
  Passes on macOS and Windows.
- `ace_editor --new <dir>`, then in that project on both backends: a textured
  cube, a `SpriteRenderer`, a perspective camera, the missing-mesh fallback
  (warns, draws a cube) and `pixelArt = false`. Images matched across backends.
- Editor interactions, by `tools/autotest.sh` on Metal and Vulkan (it injects
  real mouse/keyboard input): orbit, wheel zoom, viewport click-select, gizmo
  X-axis drag, one undo step per drag, undo/redo, duplicate, delete, save to
  disk, play/stop restoring the scene, Build mode place and Shift-erase,
  prefab save/place/undo, Shift+click multi-select, copy/paste through the
  system clipboard (the test saves and restores the user's clipboard), delete
  of a multi-selection, a group gizmo drag, the Palette panel (create,
  edit with a live GPU update including a resize, save, read back from disk),
  selecting a light by clicking its viewport icon, middle-drag pan,
  Hierarchy drag and drop (re-parent, back to the root), dragging an asset
  onto a texture field, renaming in the Name field, Entity > Cube, File >
  Save Scene As with a typed path, File > New Scene, then (2026-11-24) the
  command palette, a texture dropped on an entity in the viewport, a locked
  entity ignoring clicks, a folded group selecting all, Scene search, and
  hiding the panels (107 steps). Widgets
  are found through rectangles the editor records only during the test
  (`Editor::testRect`). The test was checked to fail when a feature breaks
  (Hierarchy drop disabled: it stops at step 54).
  When you add an editor feature, add steps to `Editor::autotestStep`.
- `tools/make_editor_app.sh` -> `build-export/AceEngine.app` (Metal only, SDL
  static, ad-hoc signed, icon from `tools/make_app_icon.py`): no non-system
  libraries (`otool -L`); started from `/` it reopened the remembered project
  and rendered. Not checked by hand: the folder picker, File > Open Project,
  and the unsaved-changes dialog (native dialogs cannot be driven by the
  autotest). The editor keeps `imgui.ini` and `last_project.txt` in
  `~/Library/Application Support/AceEngine/Editor/`; automated runs read but never
  write them.
- **Windows editor program**: `tools/make_editor_windows.ps1` (Release,
  `ACE_EDITOR_WINDOWED=ON` = no console, icon from `editor/resources/editor.rc`
  + `AppIcon.ico`, both from `tools/make_app_icon.py`) -> `build-export\AceEngine\`
  and a Start menu shortcut. Started from another folder it found its shaders
  and rendered. Release runtime only (`MSVCP140.dll`, from the VC++
  redistributable); `vulkan-1.dll` is delay-loaded so PCs without a Vulkan
  driver still start on D3D12. Settings live in `%APPDATA%\AceEngine\Editor\`.
  Not checked by hand: the folder picker, Open script (now builds
  `file:///C:/...` URLs), the unsaved-changes dialog, HiDPI (no
  `SDL_WINDOW_HIGH_PIXEL_DENSITY`, so Windows may scale the window blurrily).

### Gameplay, scripting and audio

- Lua scripts (`spin.lua` visibly moves the Orb in play mode).
- **Open-world forest** (`projects/forest`, generated by `tools/make_forest.py`;
  the owner's target is a first-person Skyrim-like game in the style of
  Project Shadowglass): 640x640 terrain, ~820 trees, rocks, logs, ferns, a
  standing-stone circle with a campfire, and a castle on a hill that the
  player walks to and enters (`scripts/first_person.lua`: `ace.ground`,
  `ace.set_look`, `ace.move`, mouse lock). Sunset sun behind the castle, pixel
  clouds, stars, haze (`Atmosphere` in common.hlsli). ~115k triangles.
  Verified: Metal and Vulkan images match, no validation messages; a scripted
  walk from the forest to the keep (gravity, slopes, gate, colliders).
  Cost while walking on an M1 Pro (frame time, probes re-tracing every frame):
  path traced 384/2 bounces 109 ms, 320/1 ~60 ms, 256/1 50 ms; raster world
  pixels 15 ms. A still camera settles and gets cheap. Not verified: playing
  it by hand with a real mouse (mouse lock, Esc, look feel).
- Gameplay end to end with `ace_player projects/pixel_demo --hold W --frames 420
  --screenshot x.png`: key input -> `hero.lua` -> `ace.move` -> the hero walks,
  animates from its sprite sheet, is stopped by the house's colliders, and the
  camera script follows. `--hold <key>` exists for exactly this kind of test.
- Level switching end to end: `ace_player projects/pixel_demo --hold W
  --frames 420` walks the hero into the village door trigger (`door.lua`,
  `ace.overlaps`), `ace.load_scene` loads `house.scene.json`, and the HUD shows
  that scene's title from Script `params`. Raycasts, overlaps and params parsing
  are unit-tested. Gamepad input is written but no gamepad was connected.
- Sound (`engine/audio`, `ace.play_sound`): with `SDL_AUDIO_DRIVER=disk
  SDL_AUDIO_DISK_OUTPUT_FILE=out.raw`, a walk produced one footstep burst per
  step at the requested volume. This session had no usable speaker
  (CoreAudio refused to start), so nobody has *heard* it; the engine logs one
  warning and stays silent when there is no device.
- Directional sprites (`directions`): unit-tested direction choice; the demo
  hero shows back, side and front views when walking away, sideways and
  towards the camera (`--hold W/A/S` screenshots).

### Not verified (treat as unknown until someone tries it)

- Editor by hand: nobody has used it with a real mouse yet. Not covered by
  the autotest: native dialogs (folder picker, unsaved-changes prompt),
  File > Open Scene / Open Project / Reload Assets / Export from the menu
  (Export is tested through `--export`), window resize, HiDPI text.
- **iOS on a real device.** The simulator works (see above); a device build
  (`tools/export_ios.sh <project> device`) is produced unsigned and has never
  been installed. Touch control (`ace.pointer`, hold to walk) is written but
  has only been exercised with scripted keys, never with a finger or mouse.
- Vulkan on Android or Linux (Windows/NVIDIA is verified, see above).
- glTF from real tools. Verified: `assets/pine.gltf` (hand-written, embedded
  buffer, two materials) and, on 2026-11-21, three binary `.glb` buildings
  from a script-based exporter (45 materials each, real-world scale): they
  load with no warnings and Metal = Vulkan pixel-identical. Not yet tried:
  a Blender or Blockbench export with textures, multiple nodes or skinning.
- Audio through real speakers (see the Sound item above).
- Gamepad input (no controller was connected).

### Not written yet

- A Linux build has never been attempted. The editor's Export menu uses
  `popen` and is disabled on Windows.
- Android build and packaging (the NDK and a JDK are not installed here).
- Rigid-body physics, skeletal animation, tilemaps, particles, spot lights,
  raster shadows for point lights without ray-tracing hardware, OGG/MP3 audio, UI images/panels.

## 3. Architecture

Dependency direction is strictly downward; nothing below may include anything
above it.

```
editor/  player/                executables
engine/script  engine/runtime   Lua, project files
engine/render                   Renderer, PathTracer
engine/assets  engine/scene     meshes/textures; entities/components
engine/platform                 App (window, input, timing)
engine/rhi                      Device + CommandList interface, backends
engine/core                     types, log, math
```

### Rendering: RHI, backends, shaders, renderer

All of it is in [RENDERING.md](RENDERING.md): conventions, the RHI and how
Metal, Vulkan and D3D12 map it, the shader binding convention, the frame
structure, raster, world pixels, path tracer, atmosphere, present, the
cross-backend results and fixes, performance and known limits. Read its
sections 2-4 before touching `engine/rhi` or `engine/shaders`. The three
rules people break most: call `setPipeline` before `setBindGroup`; every
shader resource needs its D3D `register(...)` beside `vk::binding`; one
frame in flight, so per-frame buffers need a ring of copies before adding
more.

### Scene (`engine/scene/scene.h`)

EnTT registry. Components are plain structs described once in
`componentTypes()` (name + `Field` list). Serialization, the inspector, and
duplication all run off that table. **To add a component: write the struct,
add one `makeType` entry.** Nothing else is needed for it to save, load and be
editable. Loading is tolerant by design (unknown/mistyped keys keep defaults).
Parents are saved as indices into the entity array.

### Editor (`editor/`)

One `Editor` class (`editor.h`), its member functions split by what they own,
so each file is one panel or one job:

```
editor.cpp               core: construction, the frame (buildUi, render, shortcuts),
                         documents (undo, open/save, play mode), selection
viewport.cpp             picking/raycasts, build mode, asset drops, tool rail, gizmo
external_tools.cpp       app export thread, open in code editor, Lua script templates
autotest.cpp             --autotest: scripted clicks and the checks
widgets.h                small widgets and constants several panels share (editor-only)
panels/top_bar.cpp       menus, play controls, Save As, status bar
panels/scene_panel.cpp   hierarchy tree
panels/inspector_panel.cpp, render_settings_panel.cpp, palette_panel.cpp   right card tabs
panels/assets_drawer.cpp Assets browser and Console
panels/command_palette.cpp  Cmd/Ctrl+K
```

A new panel is a new `panels/<name>.cpp` plus its `draw...` declaration in
`editor.h`. They stay member functions rather than separate classes because
they all read the same state (selection, scene, undo); splitting the class
would mean passing that state around for no gain yet.

Dear ImGui drawn through the RHI by `editor/imgui_rhi.cpp`, so it works on
any backend. Docking is off: the layout is fixed (cards placed each frame from
the work area; their widths and the drawer height persist in `imgui.ini`).
`editor/theme.*` holds the palette, fonts (Karla, Cousine and the engine's 5x7
pixel font baked into the atlas as custom glyphs) and 9x9 pixel icons;
`editor/ui_text.h` the fuzzy match and label helpers (unit-tested). Undo is whole-scene JSON snapshots taken in `commit()`
after an edit *finishes* (`IsItemDeactivatedAfterEdit`, gizmo release). Play
mode snapshots the scene and restores it on stop.

## 4. Build, run, verify

```sh
cmake -S . -B build -G Ninja && cmake --build build
build/bin/ace_tests
build/bin/ace_player projects/pixel_demo --screenshot /tmp/a.png --frames 5
build/bin/ace_player projects/pixel_demo --scene scenes/pathtraced.scene.json --screenshot /tmp/b.png --frames 60
build/bin/ace_editor projects/pixel_demo --select Tower --screenshot /tmp/c.png   # add --play to capture play mode
build/bin/ace_player projects/pixel_demo --hold W --frames 420 --screenshot /tmp/e.png   # scripted gameplay
tools/autotest.sh                     # editor interaction test, Metal then Vulkan
python3 tools/measure_shimmer.py      # world vs screen pixel stability (RENDERING.md section 7)
# Windows, from a Developer PowerShell (or after Launch-VsDevShell.ps1 -Arch amd64):
#   same cmake lines; build\bin\ace_player.exe ... --backend d3d12|vulkan --validation
#   tools/autotest.sh d3d12 vulkan   (in Git Bash)
# D3D12 compile check on macOS (no run; needs `brew install mingw-w64`, must print nothing):
x86_64-w64-mingw32-g++ -std=c++20 -fsyntax-only -Wall -Wextra -Wno-unused-parameter \
  -Wno-missing-field-initializers -DACE_RHI_D3D12=1 -DACE_RHI_METAL=0 -DACE_RHI_VULKAN=0 \
  -Iengine -I/opt/homebrew/opt/sdl3/include engine/rhi/d3d12/d3d12_device.cpp
# Vulkan with validation (must print nothing containing "VUID"):
VK_LAYER_PATH=/opt/homebrew/opt/vulkan-validationlayers/share/vulkan/explicit_layer.d \
  build/bin/ace_player projects/pixel_demo --backend vulkan --validation --screenshot /tmp/d.png
```

**Always look at the screenshot.** Compare backends pixel by pixel with
`--fixed-dt 0.0166667` (time-based scenes differ otherwise): on a Mac, Metal
and Vulkan must match exactly (they share Apple's shader compiler); on
Windows, D3D12 and Vulkan differ on at most a few thousandths of a percent
(RENDERING.md section 11 explains why); anything clearly above that is a
bug. Run every renderer or RHI change on every backend you can reach before
committing. Screenshot,
autotest and export runs use a hidden window and offscreen frames.

## 5. Working rules

The owner asked that code follow https://github.com/DietrichGebert/ponytail :

- Write only what the task needs. Before adding code ask, in order: does this
  need to exist; is it already in the codebase; does the standard library or
  the platform do it; does a dependency we already have do it. Never add a
  dependency for a few lines.
- Never cut validation at trust boundaries (files, scripts, user input), error
  handling, data-loss protection or security to save lines.
- No speculative abstraction, option or "for later" code; keep the existing
  layers and conventions. Finish every part the change needs (callers, tests,
  docs).
- Bug fixes: find every caller first and fix the root cause once.
- A deliberate simplification gets a `// shortcut: <the limit>, <when to
  upgrade>` comment. `grep -rn "shortcut:" engine editor` lists the current debt.
- Logic with branches, loops or parsers gets one small test in `tests/`.
- Comments say only the *why* the code cannot show.
- Every bug fix is recorded where the next person will look: the commit body
  always (symptom, cause, fix, evidence, what is still open); rendering fixes
  also as a row in RENDERING.md (section 11 for cross-backend issues),
  platform or tooling fixes in section 2 here. Pitfalls that apply beyond one
  fix also go in the list below.
- End each report with what was skipped or not checked.

Also: public headers start with a comment a newcomer can read; no new
dependency without a line in `cmake/Deps.cmake` pinned to a
tag (or a full commit hash for projects without release tags, as `stb` and
`ImGuizmo` are).

Pitfalls already hit:

- Generated meshes must face the right way: the raster pass culls back faces
  and lights by the stored normal, while the path tracer turns normals towards
  the viewer and hides a wrong winding. Check a new generator in raster mode.

- Build tools must come from the pinned location, never PATH: the Vulkan SDK
  ships its own slangc, a different version (`cmake/Shaders.cmake`).

- `ace_fetch_sources` must stay a CMake **macro**; as a function the
  `<name>_SOURCE_DIR` variables do not escape.
- A freshly created render target can contain NaN. Never `LoadOp::Load` a
  target that has not been written; NaN survives blending with weight 0.
- slangc lowers `SV_VertexID` using SPIR-V `DrawParameters`, so the Vulkan
  backend requires `shaderDrawParameters` (asserted at startup). If an Android
  device lacks it, draw the fullscreen triangle from a vertex buffer instead.
- Vulkan needs one "rendered" semaphore per swapchain image.
- ImGui colors are sRGB; `imgui.hlsl` linearizes them because targets are sRGB.
- EnTT is pinned to 3.13.2 and ImGui to `v1.91.9b-docking`; newer majors
  change APIs used here (ImGui 1.92 changed the texture backend contract).
- Anything that accumulates over frames in the renderer's scene targets (the
  path tracer) must restart when it did not draw the previous frame: other
  modes draw into the same targets, and recreated targets can reuse handle ids,
  so comparing ids/sizes is not enough (`PathTracer::render`, autotest step 44).
- Textures are sRGB-typed, so shader `Load`s return *linear* values. Convert
  with `srgbToLinear` / `linearToSrgb` (exact curves, `shaders/color.hlsli` and
  `core/math.h`), never `pow(c, 2.2)`: close palette colors swap ramps.
- CPU-to-GPU structs live only in `shaders/shader_types.h`. A float3 must
  start a 16-byte row: after a scalar, HLSL packs it into the same row but
  std140 (Vulkan, Metal) moves it to the next, shifting everything after it
  (this broke every point light on Vulkan once). `spirv-dis x.spv | grep
  Offset` shows the offsets the GPU will use.
- A build that stops at a compile error leaves the old executables in place:
  screenshots then run old C++ with new shaders. Check the build finished
  before trusting an image.
- slangc accepts some names HLSL reserves (`triangle`): lint every shader
  with `glslangValidator -D -V -e fsMain -S frag f.hlsl` (and `vsMain`/`vert`).
- macOS stops giving drawables to a window that cannot be seen (display asleep,
  hidden, other Space): `nextDrawable` waits a second and returns nil. Anything
  automated must use `beginFrame(false)` with a hidden window.
- SDL turns SIGTERM into a quit event, so `timeout`/`kill` only stops the engine
  if its main loop is still running.
- Each iOS executable gets wrapped in a bare `.app` by CMake; the export script
  copies the binary out of it. iOS needs SPIRV-Cross's
  `ios_support_base_vertex_instance`.
- World pixels: a lower-priority probe must be pushed back in *world* space
  (fraction of the camera distance), not clip space: perspective depth is
  nearly 1.0 beyond a few metres, so a clip-space push sends splats to the far
  plane and they vanish. Orthographic cameras use screen pixels instead.
- Editor text uses Karla, which covers ASCII only: a `·` or `×` renders as `?`.
  Keep UI strings ASCII (or draw the symbol as a pixel icon).
- UI colors blend in linear space on sRGB targets, so "almost opaque" is not:
  a card at alpha 246 let ~10% of a bright sky through. Panels are alpha 255.
- `ImDrawList::PushClipRectFullScreen` gives +-8192 clip rects; the ImGui
  renderer clamps scissors to the target (a negative scissor is invalid).
- ImGui texture ids are RHI texture ids: after `Assets::reload()` or a texture
  resize, also call `ImGuiRhi::forgetAllTextures()` (after `waitIdle`), or a
  thumbnail can bind a destroyed texture whose id was reused.
- After `Assets::reload()` or a texture changes size, call
  `Renderer::clearTextureCaches()`: bind groups are cached by texture id and ids
  are reused.
- MSVC: `project()` caches `CMAKE_BUILD_TYPE=Debug` when none is given, so
  the RelWithDebInfo default must be set *before* `project()` (it is). A Debug
  build is slow and needs Visual Studio's debug runtime DLLs to start.
- `vswhere -latest` may pick a Visual Studio install without the CMake/Ninja
  component; ask for `Microsoft.VisualStudio.Component.VC.CMake.Project` too.
- Anything drawn as overlapping, nearly coplanar pieces needs a fixed depth
  tie-break, or the winner depends on the GPU compiler and flickers.
- Shader transcendentals (`atan2`, `asin`, `pow`, `sin`) differ between GPU
  compilers; do not feed them into `floor`/`step` where exact repeatability
  across backends matters. For random-looking discrete choices, and for
  noise whose value feeds a threshold (cloud edges, palette snap), use an
  integer hash (`pcgHash` in `common.hlsli`), not a float one.
- The editor captures keys through ImGui, which maps Cmd to "Ctrl" on macOS;
  injected test input must send `ImGuiMod_Super` there.
- D3D12 root CBVs need 256-byte aligned addresses; the ring is aligned, and
  the backend asserts it for any other uniform offset.
- Every shader resource needs its D3D `register(...)` beside `vk::binding`
  (RENDERING.md section 4). Metal and Vulkan will not notice a missing one;
  D3D12 will.
- `set(VAR value CACHE ...)` never replaces an existing cache entry, even an
  empty one. The Mac `build` folder predated the RelWithDebInfo default and
  had compiled the C++ at -O0 since; the default now uses `FORCE` (only when
  the type is empty). Check `CMAKE_BUILD_TYPE` in CMakeCache.txt before
  trusting CPU timings.
- Time frames with `ace_player --timing <first>` (median inside the loop).
  Add `--screenshot x.png` to time offscreen: on screen, vsync caps frames at
  the display refresh (Remote Desktop: 32 Hz, so every mode reads 31 ms).
  Wall-clock runs include Metal pipeline compilation and PNG encoding,
  which vary by seconds and once made a 3x slowdown look like a speedup.
- slangc emits SPIR-V 1.4 for `ddx`/`ddy` of some varyings even with
  `-profile spirv_1_3`; Vulkan validation then rejects the module. Check
  versions with the first 8 bytes of each `.spv` after adding derivatives.
- Crowd bounds must cover crossfades, not just frames: a blend moves points
  along an arc. `testCrowd` samples poses at random weights; keep it passing
  when adding clips or models.

## 6. Roadmap, in order

Each task lists what "done" means. Do them in order unless the owner says
otherwise; ask the owner before installing anything.

1. **Hand-test the editor on macOS** and fix what breaks. The autotest now
   covers most rows of the README's editor table; what is left needs a person:
   native dialogs, resize, HiDPI, the feel of the gizmo and camera, and
   playing the forest with a real mouse. Load a Blender export with textures.
   Done: section 2's "not verified" macOS items are confirmed or fixed.
2. ~~Raster shadows~~ done (one 2048 map over the whole scene, sprites cast
   theirs; see the `shortcut:` in `Renderer::fitShadowFrustum` for big levels).
2a. **World pixels, next steps.** Show the owner and tune `probeResolution` /
   `probeCell` / palette with them. Then: cache the grid probe while nothing
   in view changes (visible-face culling and Vulkan framebuffer caching are
   done); crossfade the eye probe's disocclusion fill (it can shimmer at
   silhouettes); outlines across cube-face seams (post pass stops at
   face edges); sprites with the same pixel size as the world; a
   mobile budget (384 per face is heavy for phones; try 256).
2b. **Pixel-art look** (the owner's main interest). Done: texel-space lighting,
   world-space texel density, palette snap + dithering, palette-ramp shading
   in both render modes, integer scaling, sprite sheets/animation, sprite
   shadows, 4/8-direction sprites, a Palette editor panel. Next: get the
   owner's verdict on `village.scene.json` against their references;
   water and foliage (wind-swayed sprite cards); colored light in ramp mode
   (path-traced ramp shading uses light *amount*, so the lantern's warm tint
   is lost); raster point-light shadows on GPUs without ray tracing; a
   day/night setting that animates sun, ambient and sky together.
3. **Path tracer**: done: emissive sampling (power-weighted), denoiser
   (spatial, per-pixel tolerance), temporal reprojection, reflections,
   textures and sprites, SAH BVH with ordered traversal, bounce light from
   the real sky, crowds (section 8b), hardware ray queries on D3D12 and
   Vulkan (Metal next: intersection queries). **Next, forest performance while
   walking** (the priority), then a two-level BVH for ordinary moving meshes;
   for crowds: skinning via tetrahedral cages, raster LOD/culling, ReSTIR
   for many lights. The ordered list of ideas is in RENDERING.md section 13.
4. ~~**D3D12 backend**~~ done 2026-11-21: written, then verified on Windows
   with Vulkan as the reference (section 2; design in RENDERING.md section 3).
   Open: AMD and Intel GPUs, and the `shortcut:` limits listed there.
5. **Windows export** (zip of `ace_player.exe`, `ace_data`, `project/`; link
   the C runtime statically or ship the VC++ redistributable; the editor's
   Export menu needs a replacement for `popen` + shell scripts, e.g.
   `SDL_CreateProcess` and a PowerShell script), then
   **iOS** (simulator export works; remaining: device signing, testing touch
   with a finger, an app icon and launch screen), **Android** (Gradle
   project using SDL3's `android-project` template; assets inside the APK
   are already readable because all file reads go through `SDL_LoadFile`; honor `currentTransform`, see the shortcut in
   `createSwapchain`).
   The Android NDK and a JDK are not installed on this machine.
6. **2D feature set**: done: sprite sheets/animation, screen text with a
   built-in 5x7 pixel font (`render/pixel_font.h`, `ace.text`). Next: tilemaps
   with an editor paint tool, sprite sorting for overlapping transparent
   sprites, images/panels for UI (`ace.image`), lowercase glyphs. The old
   anti-aliased `assets/fonts/font_atlas.png` is unused (it clashes with
   pixel art); delete it once the owner agrees.
7. **Gameplay basics**: physics. A kinematic layer exists (`Collider` boxes,
   `Scene::moveAndSlide`, triggers via `overlapping`, `raycast`); boxes are
   axis-aligned and there are no dynamics. Evaluate Jolt (3D) and Box2D (2D)
   before writing rigid bodies. Done: sound (WAV), Lua hot reload, scene
   loading, trigger overlaps, raycasts, gamepad, per-entity script params. Still to do:
   skeletal animation from glTF, compressed audio (OGG; stb_vorbis). (Save
   files `ace.save_data`/`ace.load_data` and Lua globals surviving scene
   changes are done and were tested with a throwaway project.)
8. **Editor power features** (done: gizmo snapping, asset pickers, collider
   outline, Build mode, light/camera icons and lamp range, File > Export,
   verified with `ace_editor <project> --export macos` on a path containing a
   space; prefabs, which are
   independent copies with no live link to the file; multi-select; copy/paste).
   Done 2026-11-24: the viewport-first redesign (section 2), asset
   thumbnails, crisp HiDPI fonts.
   Next: box (marquee) selection, a file dialog (`SDL_ShowOpenFileDialog`),
   a game-resolution preview, mesh thumbnails (only images have them), an
   eye (hide) toggle in the Scene list (needs a renderer flag), locks saved
   with the scene.
9. **Engine scale**: replace `Scene::children`' linear scans with cached child
   lists, GPU sub-allocation in Vulkan (VMA) and D3D12 (placed resources or
   D3D12MA), static buffers in GPU-local memory on all backends, frames in
   flight, a render graph once there are more than ~6 passes, an asset cooking step for release
   builds (precompiled Metal libraries instead of load-time SPIRV-Cross).
