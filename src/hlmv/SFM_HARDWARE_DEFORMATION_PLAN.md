# HLMV: stock SFM hardware skinning and morphing

## Goal

Use the shipped SFM SM3 vertex shaders, translated to GLSL, to morph and skin vertices in the material draw. Keep the implementation in `hlmv/render` so Qt6 and wxWidgets share it. Bone pose evaluation and flex-rule evaluation stay on the CPU. Keep the existing deformation path for strips, materials, and GL contexts that cannot use the native variants. This is a viewer change, not a change to the files studiomdl writes.

## What is confirmed

- `include/studiomdl/optimize.h` describes the VTX draw layout. Group-local indices address VTX vertices; `origMeshVertID` addresses the MDL mesh's VVD vertices after LOD fixups. `boneWeightIndex` selects a VVD weight, `boneID` is a hardware palette slot for hardware groups, and strip bone-state changes map slots to model bones. `src/hlmv/mdl/mdl_mesh.cpp::AppendMeshIndices` currently flattens this to global vertex indices.
- All nine stock TF2 HWM models sampled had hardware-skinned LOD 0 groups; their VTX headers report 53 bones per strip. Scout, Soldier, and Medic had no nonzero influence mismatches between their VTX strip palettes and VVD weights. Mesh vertex IDs recur across strips, so an original mesh ID alone is not a draw-vertex key.
- For the sampled SFM `phong_vs30` static combo `4`, dynamic `2` skins and dynamic `6` skins and morphs. The uncompressed shader takes two explicit weights, reconstructs the third, and reads normalized D3D-color-order palette indices. The morph combo reads the signed wrinkle from the position-delta texel and passes it to the existing Phong pixel shader.
- VTX marks flexed groups; actual deltas and flex descriptors are in the MDL. The stock VS looks up an accumulator by a vertex ordinal using a texture-size/stride constant and a subrect constant. It samples adjacent texels for `(dx, dy, dz, wrinkle)` and normal delta. See Valve's [`SampleMorphDelta2`](https://github.com/ValveSoftware/source-sdk-2013/blob/master/src/materialsystem/stdshaders/common_vs_fxc.h) and the shipped VCS variants. The first `POSITION2` component supplies the ordinal; it is not the original mesh vertex ID or necessarily GL's `gl_VertexID`.
- `src/libs/togl/vcs.cpp` passes `-1` as the vertex shadow-sampler mask, so morph `texldl` is currently translated as a shadow lookup. VS `s0` and PS `s0` also translate to the same GLSL uniform name even though they must bind different textures in a linked material program.

## Implementation order

### 1. Prove VTX-native skinning with one Phong mesh

- Preserve strip-group vertices, indices, flags, and ordered strip palette changes alongside the existing flattened fallback. Validate offsets, counts, weight selectors and referenced palette slots. Resolve palettes in strip order when loading so drawing a selected strip does not depend on an earlier strip being drawn. Do not allocate duplicate geometry for models with no eligible draw.
- Build an immutable bind-pose draw stream. Gather weights from the original VVD slots, not HLMV's compacted weights. Normalize the selected weights as needed, encode the D3D byte ordering expected by the shader, and use valid slots for zero-weight lanes because the shader still indexes them. Compute `boneToModel × poseToBone` once per pose; upload three rows per palette slot to `vcbones`.
- Start with one skinned Phong mesh on HWM Scout using the shipped skinning-only vertex combo. Derive locations from the translated semantic map (`ATTRIBMAP`) rather than assuming the unskinned variant's attribute positions. Keep the pixel combo, textures, lighting, and camera unchanged. Compare to the software path with flexes neutral, including a pose change and a multi-strip model. Do not enable this path by default until parity holds.

### 2. Prove the native morph draw with a CPU reference accumulator

- Fix vertex `texldl` translation to use a regular 2D sampler and give vertex samplers distinct uniform names and texture units. Leave pixel shadow handling unchanged. Test with a linked material that samples both vertex `s0` and pixel `s0` in the same draw.
- Build the stock accumulator layout from validated MDL deltas and the chosen draw-vertex ordinal. A duplicate VTX vertex can use a separate texel pair containing the same source deltas. Use float storage, nearest filtering, no sRGB conversion, and explicit zero texels for vertices with no active morph. For Phong, dimensions/stride go in VS `c54`, subrect in `c55`; confirm other families' registers against their translated bytecode.
- Fill the texture on the CPU only for this reference step, using the existing flex ramp and stereo weights. Run the native skinning-plus-morph VS and take the wrinkle interpolant directly from it; keep the injected interpolant only on the pre-deformed fallback. Compare neutral, active, reset, asymmetric stereo, positive and negative wrinkle, and normal-map-only cases. Include a draw immediately after a morphed draw that uses no morphing, to catch stale texture, constant, and vertex-input state.

### 3. Move accumulation to the GPU and expand coverage

- Keep sparse delta data resident and reuse the current GPU gather where practical. Write the stock position/wrinkle and normal texels instead of a fully deformed vertex buffer. Start with a straightforward GPU accumulation pass and skip it when flex weights have not changed. The shipped `morphweight_*`/`morphaccumulate_*` shaders are an optional follow-on if exact stock accumulation behavior is needed; they are not required to use the stock material VS.
- Map and verify the dynamic combos, semantic inputs, and morph registers for generic, bumped, Eyes, EyeRefract, and Teeth variants before enabling those draws. Keep fallback routing per strip/material, including mixed hardware/software groups, unsupported or missing combos, and drivers with insufficient uniform or vertex-texture limits. Preserve material pass ordering, bodygroups, skins, overlays, and the Qt/wx shared rendering path. Normal/tangent debug overlays may keep their existing lazy CPU geometry; no per-frame GPU readback.

## Acceptance

- Use the existing Qt IPC framebuffer capture for same-camera comparisons and smoke-test the wx viewer. Real fixtures: HWM Scout for flexes, wrinkles and eyes, Soldier or Medic for multiple palettes, and a non-flexed model for the skinning-only path. Add a small loader fixture covering palette carry-over, duplicate source vertices and malformed slot/weight references; test unsupported strips and context fallback.
- At fixed poses, compare silhouette, UVs, normal/tangent lighting and wrinkle appearance to the reference. Reset must return to the neutral frame. Deliberately exercise strip boundaries and material/skin changes; no checker regressions or GL errors.
- Build both Linux frontends and Windows cross-targets; verify the native path on a real Windows GL driver before calling it validated there. Measure a scaled-down draw workload and record actual draw counts, CPU/GPU timing, and bytes uploaded per pose/flex change before making performance claims.

No IDA is needed for the initial implementation. Use it only if the shipped draw path exposes a discrepancy that VTX data and VCS bytecode cannot explain.
