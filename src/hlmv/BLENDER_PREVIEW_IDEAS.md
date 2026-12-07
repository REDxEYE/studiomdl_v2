# Blender compiled-model preview: ideas to review

Status as of 2026-12-04. Current path: pylib (`studiomdl::compiled_preview`) evaluates the model and plans SFM
materials; SourceIO draws with Blender's `gpu` module in a SpaceView3D POST_VIEW handler using SFM's own shaders
translated by ToGL. Supported: generic/bump/full Phong, Eyes, EyeRefract (Teeth deferred).

## Constraint: no SourceIO-specific API in studiomdl

studiomdl_v2 exposes only generic abstractions for embedding HLMV; anything SourceIO/Blender specific lives in
pylib (bindings and adapters) or SourceIO itself.

- studiomdl side (generic, host-agnostic): headless model session (load, pose, flex, jiggle, eyes), material
  planning, per-frame evaluation into a constant sink, and shader translation that returns plain GLSL bodies plus
  an interface description (vertex inputs, varyings, samplers, uniform blocks, light uniforms) for *any* host
  that declares its own interface (Blender `GPUShaderCreateInfo`, a Vulkan host, a game engine, …).
- pylib side: Python types, NumPy layouts, Blender-friendly packing, naming used by SourceIO.
- Existing names to clean up when touched: `togl::BlenderMaterialShader`, `LoadBlenderMaterialShader`,
  `LoadBlenderPreviewShader`, `BlenderBody` (→ e.g. host-interface shader / `LoadHostMaterialShader`), the
  "SFM Blender preview" error text in `sfm_preview_material.cpp`. Idea C's injected identifiers
  (`sourceioSkin`, `sourceioBones`, `sourceioFlex`) should be generic (`hostSkin`, …) and live in studiomdl's
  translator, with SourceIO-only bits (alpha override wrapper `sourceioAlpha*`) staying in SourceIO.

## What pylib uses from hlmv today

| Piece | Source | Role |
|---|---|---|
| Preview session | `src/hlmv/mdl/compiled_preview.cpp` | `CompiledPreview`: load, flex + CPU skinning (`deform`), `eyes()` |
| Material planner | `src/hlmv/mdl/sfm_preview_material.cpp` | `plan_preview_material`: VMT → combos, textures, constants, state, frame registers |
| Model core (`hlmv_model`) | `mdl_mesh.cpp`, `mdl_flex.cpp`, `asset_file.cpp`, `render/render_math.cpp` | MDL/VVD/VTX, flex rules, `SkinVertices`, `PoseEyeball` |
| Shared VMT logic (headers) | `src/hlmv/include/sfm_generic_material.h`, `render/gl/sfm_shader_combos*.inc` | Same combo/constant code as desktop HLMV |
| ToGL (`togl_translator`) | `src/libs/togl/vcs.cpp`, `dx9asmtogl2.cpp` | VCS decode, D3D9 → GLSL, `LoadBlenderMaterialShader` (Blender preamble) |

Not used: `viewport.cpp` GL renderer, `material_system.cpp`, texture upload, proxies, `mdl_jiggle.cpp`, animation,
Qt/wx. SourceIO does VMT/VTF lookup and decode, texture upload, light selection, constant packing, draw state.

## Implemented 2026-12-06: `studiomdl::headless_viewer` (Idea A, generic)

`include/hlmv/headless_viewer.h` (`HeadlessViewer`), option `STUDIOMDL_BUILD_HEADLESS_VIEWER`; pylib binding
`pylib.studiomdl.OffscreenViewer` / `OffscreenFrame`. Own GL context on a private render thread (EGL loaded at
runtime on Linux; hidden WGL window on Windows), FBO + PBO/fence async readback (RGBA display-encoded, optional depth
0..1, rows bottom first). API: plain mesh (positions/normals/indices/uvs, built-in lit gray), MDL, orbit camera or
OpenGL view/projection, lighting, pose override, flex controllers, sequence/advance (jiggle via StudioAnimation),
skin/bodygroup/eye look, and the runtime material editor (list VMT params, set/clear edits with build result,
save to VMT). `set_lights()` accepts up to four unshadowed point or directional lights plus ambient.
The studiohdr_t mdlcache
methods now live once in `src/libs/utils/studiohdr_host.cpp` with a `SetStudioHdrHost` hook (viewer installs it), and
the standalone `MdlErrorV` hook moved to `src/hlmv/standalone_hooks.cpp` (viewer executables/tests only), so the viewer
links into pylib next to the compiler. Test: `hlmv_headless` (MDL checks with `HLMV_HEADLESS_MDL`/`_SHADERS`).
Host meshes load as if from `<game_dir>/models/<name>.mdl`: parts with materials resolved like MDL textures under
`$cdmaterials`-style paths, uv-derived tangents, and the same material editor; any material (MDL or mesh) can take an
inline VMT (`setMaterialVmt`) that saving writes to (or creates as) its VMT file.
Offscreen viewers can also simulate jigglebones on top of a host pose: pass `jiggle=True` to `set_pose()` and step
with `advance()`. This simulation is independent of the camera. `jiggles()` lists the loaded rules, and
`set_jiggle()` edits fields at runtime or restores the loaded rule with `None`. It never writes the MDL.

## Open issues from the last session

- EyeRefract pupil renders as a bright disc (iris VTF centre is dark). Compare pc/vc inputs with desktop HLMV.
- Hat/eyebrows greyer than desktop HLMV. Not linear-vs-sRGB (verified: POST_VIEW framebuffer encodes sRGB on write,
  double encode already removed; view transform has no effect). Suspect SourceIO `_material` keeps only `str` VMT
  values, possibly dropping tint params (`$colortint_base`, `$blendtintbybasealpha`, …). Check: print
  `info['params']` for `scout_red`.
- Desktop HLMV picks EyeRefract PS static 14, SourceIO 2 for the same Scout eye: likely different VMT copies
  in the search paths.

## Idea A: render offscreen in headless HLMV, composite the frame in Blender

Own GL context in pylib (EGL surfaceless on Linux, hidden WGL window on Windows), HLMV `viewport.cpp` renders
with Blender's camera/pose/lights; read back colour + depth; Blender draws a fullscreen quad writing
`gl_FragDepth` so bone overlays still occlude.

- Gains: full HLMV parity (jiggle, eyes target, teeth, proxies, material system); deletes Blender shader path.
- Costs: GPU→CPU→GPU copy (~8 MB colour + depth at 1080p, est. 2–8 ms); sync draw stalls or async lags a frame;
  second GL context on Blender's GL backend must not clobber its state; HLMV needs point-light support;
  translucency is one composited layer; macOS GL 2.1 legacy uncertain.
- Zero-copy: drivers support it (Vulkan `VK_KHR_external_memory_fd`/win32 + `GL_EXT_memory_object`/`GL_EXT_semaphore`,
  same GPU by UUID), but Blender's Python `gpu` API can't import external memory or expose VkImage/GL names.
  Workarounds: on Blender's OpenGL backend render directly in Blender's context in the draw callback (no copy), or
  create a context sharing with `eglGetCurrentContext`/`glXGetCurrentContext` and render into `Image.bindcode`;
  for Vulkan, a Blender patch adding external-memory `GPUTexture` import.

## Idea B (preferred): headless HLMV evaluates, Blender `gpu` renders

pylib `PreviewScene.evaluate(pose, controllers, camera, view_projection, lights, time)` returns per-batch constant
blocks `(batches, 130, 4)`, light uniform ints, render state, texture frames (proxies), optional jiggle bone
transforms; SourceIO only uploads and draws.

- Key refactor: desktop shaders' `SetFrame`/`SetDraw` write to an abstract constant sink instead of GL uniforms.
  Desktop backs it with GL; pylib with the per-batch array. One constant path for both, deletes SourceIO's
  `material_constants`/light/eye register code, brings Teeth (mouth state), proxies, animated textures.
- Moves native: jiggle (`mdl_jiggle.cpp`, session state + time step; Blender pose wins except for jiggle bones),
  proxies, eye look-at-camera, nearest-4 light selection.
- Order: (1) constant sink on desktop, no behaviour change; (2) `PreviewScene.evaluate` + SourceIO switch;
  (3) jiggle; (4) proxies/animated textures, Teeth.

## Idea C: GPU morphs + skinning, no per-frame mesh uploads

Static vertex buffer once; per frame only two UBOs: bone matrices (`boneToModel * poseToBone`, ≤256 × 48 B = 12 KB)
and flex weights (`RunFlexRules`, ≤1024 floats = 4 KB). Both fit Blender's 16 KB UBO minimum.

- Don't use SFM's SKINNING/MORPHING combos: 53-bone palette per VTX strip and studiorender's morph accumulation
  pass + vertex texture fetch through ToGL (unverified).
- Inject our code where `BlenderBody` (`src/libs/togl/vcs.cpp`) already writes the vertex-register preamble
  (`vec4 v0 = vec4(position, 1.0); …`, identity `vcbones`): SFM code only reads `v0..v6`, so assign skinned
  values instead:
  ```glsl
  SkinnedVertex s = sourceioSkin(position, normal, tangent); // morph, then skin
  vec4 v0 = vec4(s.position, 1.0);
  vec4 v1 = vec4(s.normal, 0.0);   // per-family layout picks which registers
  vec4 v4 = s.tangent;
  ```
  Wrinkle from the morph sum replaces the `oT5.w = wrinkle` injection. Text injection is enough; no AST rewrite.
- Static data: per-vertex 3 bone indices/weights + delta start/count (vertex attributes); delta table float texture
  (flex index, dpos, dnormal, dwrinkle, stereo side).
- ToGL reports the extra interface (vertex inputs, UBOs `sourceioBones`/`sourceioFlex` in slots 1/2, delta sampler
  on a unit no SFM PS uses) alongside varyings/samplers.
- Native exports: `skin_matrices(bone_to_model)`, `flex_weights(controllers)`, static skin data, delta table.
- Test: GPU positions/normals rendered to a float offscreen vs CPU `deform()` (posed, flexed, stereo flex).
- Check: `ApplyFlexes` beyond a plain weighted sum (stereo split, scaling); IVEC4 inputs and `texelFetch` in
  vertex shaders on both Blender backends; per-stage sampler limits.
- Same injected skinning could later replace desktop HLMV's CPU `SkinVertices`.

### Compute-shader variant

Blender's Python compute (`compute_source`, `gpu.compute.dispatch`) can only write images, not vertex/storage
buffers: compute → float textures → each SFM VS fetches its vertex by index. Skins once per frame (shared by all
viewports) instead of per draw, but adds output textures, dispatch, a barrier question, and
`gl_VertexID`/`gl_VertexIndex` handling. Start inline (above), keep the skin function shareable, move to compute
only if measurements show per-draw cost matters.

## Smaller next steps independent of the above

- Jigglebones in `CompiledPreview` (CPU only, no rendering needed).
- Commit current studiomdl_v2 / pylib / SourceIO changes (nothing committed yet).
