# Making a game with AceEngine

From an empty folder to a game you can export, then how to extend the engine
when a game needs something it does not have yet. Every command and function
named here exists; the API reference is [SCRIPTING.md](SCRIPTING.md).

## 1. What a game is made of

```
my_game/
  project.json          name, window size, start scene
  scenes/*.scene.json   entities and their components, plus the scene's render settings
  scripts/*.lua         gameplay: one Lua table per behaviour
  assets/               meshes (.gltf/.glb), textures and sprite sheets (.png), sounds (.wav)
  prefabs/*.prefab.json saved groups of entities, spawned by scripts or dropped in the editor
```

A **scene** is a list of **entities**. An entity has a name, a Transform and
any of these **components** (all editable in the Inspector):

| Component | What it does |
| --- | --- |
| MeshRenderer | draws a mesh (`builtin:cube`, `builtin:plane`, ... or a glTF file) with a texture and color |
| SpriteRenderer | draws a pixel-art sprite card, optionally a sprite-sheet animation that faces the camera |
| Camera | the view the game renders from (perspective or orthographic) |
| Light | the sun (one per scene) or a point light (`point` on) |
| Collider | a box; `solid` blocks `ace.move`, a non-solid one is a trigger for `ace.overlaps` |
| Script | runs a Lua file on this entity, with per-entity `params` |
| Crowd / CrowdActor | thousands of animated spectators (see RENDERING.md section 8b) |

The scene's **render settings** (Render tab) choose the look: raster or path
traced, pixel height, palette and ramp shading, world pixels, outlines, sky.

## 2. A first game in ten minutes

1. Create the project: `build/bin/ace_editor --new ~/Games/my_game`, or in
   the editor File > Open Project... and choose an empty folder. You get a
   camera, a sun and a ground plane.
2. Add a player: Create > Cube, rename it `Player`, add a **Collider** (solid).
3. Make it move: select it, add a **Script**, press **New script**. Replace
   the template with:

   ```lua
   local Player = { speed = 4 }

   function Player:update(dt)
     local x, z = 0, 0
     if ace.key("A") or ace.key("Left") then x = x - 1 end
     if ace.key("D") or ace.key("Right") then x = x + 1 end
     if ace.key("W") or ace.key("Up") then z = z - 1 end
     if ace.key("S") or ace.key("Down") then z = z + 1 end
     ace.move(self.entity, x * self.speed * dt, 0, z * self.speed * dt) -- stops at solid colliders
   end

   return Player
   ```
4. Press **Play** (F5). Save the script while playing: it reloads at once.
5. Add walls: press B (build mode) and click on the ground; Shift+click
   removes a block. Press B again to leave build mode.
6. Export: File > Export > macOS app (or an iOS app). The result runs
   without the editor.

## 3. Recipes

**A coin you pick up** (script on the coin, which has a non-solid Collider):

```lua
local Coin = { who = "Player" }
Game = Game or { coins = 0 }              -- globals survive scene changes

function Coin:update(dt)
  local player = ace.find(self.who)
  for _, e in ipairs(ace.overlaps(self.entity)) do
    if e == player then
      Game.coins = Game.coins + 1
      ace.play_sound("assets/coin.wav")
      ace.destroy(self.entity)
      return
    end
  end
end

return Coin
```

**A score on screen**: `ace.text("COINS " .. Game.coins, 4, 4)` every frame
from any script (a HUD entity with only a Script is common).

**A door to another level**: `projects/pixel_demo/scripts/door.lua`, on a
non-solid Collider, with params `target = scenes/house.scene.json; who = Player`.

**A camera that follows**: `projects/pixel_demo/scripts/camera_follow.lua` on
the Camera, with params `target = Player`.

**Saving progress**: `ace.save_data({ coins = Game.coins })` and
`local save = ace.load_data()` at start.

**Spawning**: save an entity as a prefab (right-click > Save as Prefab), then
`ace.spawn_prefab("prefabs/Enemy.prefab.json", x, y, z)`.

The sample projects are complete games to copy from: `projects/pixel_demo`
(top-down, doors, HUD), `projects/forest` (first person, terrain), and
`projects/arena` (an 18,000-person crowd, path traced).

## 4. Extending the engine

Each kind of extension has one place to change. Follow the working rules in
HANDOFF.md section 5 (one small test for logic with branches, docs updated).

### A new component

1. Write the struct in `engine/scene/scene.h`.
2. Add one `makeType<T>("Name", {ACE_FIELD(...), ...})` entry in
   `componentTypes()` (`engine/scene/scene.cpp`).

Saving, loading, the Inspector, undo and duplication all work from that table;
nothing else is needed for the component to be editable.

### A new Lua function

Write an `l_name` C function in `engine/script/script.cpp`, add it to the
`api` table, and document it in SCRIPTING.md. Validate every argument (scripts
are a trust boundary).

### A new shader or render pass

1. **Data**: put the constant-buffer struct in `engine/shaders/shader_types.h`
   (both C++ and HLSL read it; follow the 16-byte row rule at the top).
2. **Shader**: `engine/shaders/<name>.hlsl` with `vsMain` and `fsMain`. CMake
   compiles every `.hlsl` there; shared code goes in a `.hlsli`
   (`common.hlsli`, `color.hlsli`, `fullscreen.hlsli` for full-screen passes).
   Every resource needs both `[[vk::binding(b, set)]]` and `register(..., space)`.
3. **C++**: `renderer.loadShader("<name>", rhi::ShaderStage::Vertex)` (and
   Fragment), a `rhi::PipelineDesc`, a bind group layout, then per frame
   `pushUniform(&data, sizeof(data))` and `cmd.draw(...)`. The path tracer's
   `recordPasses` (`engine/render/path_tracer.cpp`) is a short example of
   several full-screen passes in a row.
4. **Check**: open the editor's Shaders tab (View > Shaders) to read the
   shader as HLSL or as a graph of what it calls and reads; lint it with
   `glslangValidator -D -V -e fsMain -S frag engine/shaders/<name>.hlsl`; take
   screenshots on Metal and Vulkan (HANDOFF.md section 4).

### A new editor panel

Add `editor/panels/<name>.cpp` with a `draw...` member declared in
`editor/editor.h`, and call it from the card or drawer that shows it.
`editor/panels/shader_panel.cpp` is a recent, self-contained example.
