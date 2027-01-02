# GS and GIF (part F)

Files: `tokyobus/src/gif.{hpp,cpp}`, `gs.{hpp,cpp}`, `gs_draw.cpp`, `gs_mem.{hpp,cpp}`; tests `tokyobus/tests/gs_*`;
`cmake/parts/31-gs.cmake` builds the static library `tokyobus_gs`, which the machine links.

## Interface (`gs.hpp`)

- `Gs::write_privileged(addr, v)` / `read_privileged(addr)`: PMODE, SMODE1/2, SRFSH, SYNCH1/2, SYNCV, DISPFB1/2,
  DISPLAY1/2, EXTBUF/EXTDATA/EXTWRITE, BGCOLOR, CSR, IMR, BUSDIR, SIGLBLID. The address is taken as `addr & 0x1FF0`.
  Unknown registers call `rt::fatal`.
- `gif_path(path, qwords)`: PATH1/2/3. It returns how many qwords it used. That is all of them, except on PATH1,
  which stops after the packet whose tag has EOP set (XGKICK).
- `write_register(reg, v)`: a general register, as A+D writes it.
- `vsync()` composes the picture (see Display), calls `on_present`, toggles FIELD and sets VSINT. `hsync()` sets HSINT.
- `on_interrupt` is called when a CSR flag (SIGNAL, FINISH, HSINT, VSINT) goes from 0 to 1 and IMR doesn't mask
  it, and when an IMR write unmasks a flag that is set (the GS's line is CSR's flags and not IMR's masks). CSR's flags
  and IMR are one atomic word, so a flag set on one thread and an IMR write on another raise it once. The machine
  raises the INTC's GS line from it.
- Local to host: TRXDIR=1 fills a buffer. The EE reads it through the GIF FIFO with `read_transfer`;
  `readback_pending` gives the qwords still waiting.
- `local_memory()` is the 4 MiB.
- `RendererOptions options` and `Stats stats` (reset at each vsync).
- `GsRenderer* renderer`: the Vulkan path (see "Vulkan renderer"), used when `options.backend` is `vulkan`.

## GIF

PACKED handles every descriptor: PRIM, RGBAQ (Q from the last packed ST), ST, UV, XYZF2/XYZ2 (ADC turns them into
XYZF3/XYZ3), TEX0_x, CLAMP_x, FOG, XYZF3/XYZ3, A+D and NOP. 0xB writes nothing. PRE applies in PACKED only.
A packed ST's Q is RGBAQ's Q at once, not only at the next RGBA: tbg2's attract captions send RGBA, then ST (Q 1.0)
and XYZ2 per vertex, and with Q held back their sprites took the last 3D packet's Q and sampled noise
(`gs_draw_test`, "packed ST's Q").
REGLIST packs two registers per qword. The padding half is ignored, and A+D and NOP write nothing. IMAGE data goes
to the transfer. A packet can be split across calls.

## Local memory (`gs_mem.hpp`)

Addresses are in each format's own unit: words, halfwords, bytes or nibbles.

- Page order of blocks: CT32/T8 `0 1 4 5 16 17 20 21 / 2 3 6 7 ...`, CT16/T4 `0 2 8 10 / 1 3 9 11 / ...`, and CT16S
  its own table. The Z formats are the colour order with the block number XOR 24.
- Pixel order within a column: CT32 `0 1 4 5 8 9 12 13 / 2 3 6 7 ...`. CT16 is its 16-bit equivalent: the first 8
  pixels of a row fill low halves, the next 8 fill high halves.
- T8: a 16x4 column holds CT32 words of rows `r&1`, bytes `r>>1` and `(r>>1)+2`. In rows 2-3 of even columns, and in
  rows 0-1 of odd columns, the order is rotated by 4. T4 is the same structure over CT16.
- T8H, T4HL and T4HH are bits 24-31, 24-27 and 28-31 of a 32-bit pixel.
- Page and block numbers wrap at 4 MiB. T8 and T4 count buffer width in 128s.

Verified: `gs_swizzle_test` checks every address against a separately written reference, for several base pointers
and widths. That reference uses bit interleavings rather than tables, the CT32 relation for T8, and the manual's
nibble numbering for T4. The test also checks that every page is a permutation and that each of the 13 formats
round-trips.

**Open:** T8 and T4 could not be checked against hardware or the GS manual's figures (the manual's host refused
automated download). The layout is how the manual's T8 table is known to me ("17 21 25 29 1 5 9 13" in row 2). Check
the first T8/T4 texture against PCSX2's picture before trusting it.

## CLUT

The CLUT is loaded on a TEX0 or TEX2 write, by CLD (0-5, with the CBP0/CBP1 comparisons). CSM1 reads a 16x16 (T8)
or 8x2 (T4) image with entries 8-15 and 16-23 exchanged. CSM2 reads a CT16 line at TEXCLUT (CBW, COU, COV). The
buffer is 512 halfwords: CT32 entries put their low halves at 0-255 and their high halves at 256-511. CSA offsets
T4 entries.

## Drawing (`gs_draw.cpp`)

All drawing goes straight into local memory, in the frame and Z formats the game chose. Render-to-texture, feedback
effects, FBMSK, CLUTs drawn by the game and readbacks are exact because they share memory.

- Primitives: point, line, line strip (the last pixel is not drawn), triangle, strip, fan, sprite. Triangles use
  edge functions on 12.4 coordinates with a top-left rule. Sprites cover `[x0, x1)`. Shading is flat (last vertex) or
  Gouraud. STQ is interpolated linearly and divided per pixel, which is perspective-correct because the game supplies
  STQ already divided by w. UV is also supported.
- Textures:
  - Every format, including CLUT ones, with TEXA expansion (TA0, TA1, AEM).
  - Wrap modes REPEAT, CLAMP, REGION_CLAMP and REGION_REPEAT.
  - Nearest or bilinear filtering chosen by MMAG/MMIN through the LOD (LCM, L, K, Q).
  - The tex functions modulate, decal, highlight and highlight2, with TCC.
- Fog with FOGCOL. Alpha test with all 8 comparisons and all 4 AFAIL modes. DATE/DATM.
- Z test (NEVER, ALWAYS, GEQUAL, GREATER), Z32/24/16/16S, ZMSK.
- Blending `((A-B)*C>>7)+D` with all selectors and FIX. PABE, FBA and COLCLAMP (clamp or wrap). Dither with DIMX on
  16-bit buffers. FBMSK. SCANMSK. Scissor.
- Texture cache: decoded RGBA, keyed on TEX0's address, format and CLUT fields, plus TEXA and a CLUT generation.
  It is invalidated by per-page write stamps: every write to local memory marks its 8 KiB page.
- Transfers: host to local in every format (24-bit is packed 3 bytes; 4-bit puts the low nibble first; partial
  pixels carry over between packets). Local to local honours DIR. Local to host also works.
- FINISH, SIGNAL (with the SIGLBLID mask) and LABEL. TEXFLUSH does nothing.

**Not done:**
- Mipmaps (MXL>0): the base level is always used.
- AA1 is ignored.
- PRIM type 7 calls `rt::fatal`.

## Display

At vsync both circuits are read through DISPFB (FBP, FBW, PSM, DBX, DBY) and DISPLAY (DW/MAGH, DH/MAGV). In field
mode (SMODE2 INT=1, FFMD=1) half the lines are read. The circuits are merged by PMODE: MMOD/ALP or the pixel's alpha
(0x80 = 1), with circuit 2 or BGCOLOR (SLBG) underneath. The result goes to `on_present` as RGBA8 with aspect
`4/3 * widescreen`. With both circuits switched off (PMODE EN1 = EN2 = 0, a game blanking the screen while it loads)
the picture is black at the last one's size; it used to present nothing, so the last picture stayed on screen.
Before anything was shown, nothing is presented. The machine passes it to `host::Display::present`, which applies Vulkan scaling and the
SMAA/FSR/CRT looks.

**Open:** differences between the two circuits' DX/DY offsets are ignored (the circuits are assumed to be aligned).

## Widescreen

- The 3D projection belongs to the game's own code: EE or VU1 microcode.
- A per-game hack widens it, either with a patch in the lifted code or with a hook on the VU program's projection
  constants (part E).
- That hack then sets `options.widescreen` (for example 4/3 for 16:9). Sprites, which are normally the 2D HUD and
  menus, are then narrowed about the screen's centre by `1/widescreen` (with their scissor: below), so the HUD keeps
  its shape on the wider picture.
- 2D is every sprite, and with `options.flat_paths` every primitive that comes through PATH2/PATH3, and through PATH1
  while `options.path1_flat()` says the game is drawing 2D with VU1. `Gs::vertex_kick` places a 2D primitive's
  vertices before either renderer sees them (`Gs::place_2d`), one placement per primitive. A 2D strip or fan is held
  (`Gs::flush_pending`) until anything but its vertices' data is written (PRIM, a context register, a transfer, the
  vertical blank, a change of GIF path), then placed by all of its vertices, as one piece. Placed by its first
  triangle, as it was before 2026-12-23, tbg1's pause dimming (two fans, the first's first triangle a sliver at the
  left edge) was narrowed against the left edge: a dark wedge over the upper left, the rest of the street undimmed,
  a darker band where the second fan was narrowed into the middle.
- `options.sprite_classifier(x0, x1, fbp)` (on the primitive's x extent) lets a game keep some 2D at full width, for
  example full-screen copies and fades.
- 2D covering the whole screen is drawn as the game draws it (not narrowed) whatever the classifier says: nine
  tenths of the screen's height, and either within a pixel of both sides or from one side across nineteen twentieths
  of its width (tbg1's dimming fans: the upper left half to x 619, the lower right from x 21).
- `options.hud` places the narrowed 2D (`place_hud_sprite` in `gs.hpp`, the same for both renderers): 0 middle
  (all of the 2D in the middle 4:3), 1 edges (a sprite whose centre is in the left or right third keeps its distance
  from that edge), 2 stretched (sprites not narrowed). `hud_inset_x`/`hud_inset_y` move the sprites in the side
  thirds and the top/bottom halves in by those fractions of the picture (the settings' custom placement).
- **A line of text is one piece** (`Gs::run_*`, 2026-12-23): a textured glyph-sized primitive (at most an eighth of
  the screen high and twice as wide as high) of the same texture as the last, overlapping its line and starting within
  one height of its end, is placed as the line's first glyph was. Placed glyph by glyph, tbg2's NEXT distance at 21:9
  with `edges` was torn in two: "183.1" at the left edge, "5m" by the speedometer.
- **Edges and insets are for the driving HUD only** (`Gs::hud_frame_`, 2026-12-23): 2D counts as HUD once widened 3D
  (PATH1, not 2D) has reached across nine tenths of the screen's width since the last 2D covering the whole screen
  (a frame's backdrop or clear, a pause's dimming); any other 2D is placed as `middle`, without insets. Before, every
  sprite in a side third went to its edge: at 21:9 with `edges` tbg2's title, game, mode and bus select screens and
  its pause menu (its labels cut in two), and tbg1's title, card slot select, mode select, course card and the
  passengers' talk were torn into strips with black between them. A menu's small 3D (tbg1's sign on the title, the
  card, the globe, the instructor) doesn't count.
- **A menu's 3D floor** (`Gs::menu_scene_`, 2026-12-23): 2D kept in shape and drawn before any 3D that together
  covers the screen (a backdrop in pieces) makes the frame a menu's until the next full-screen 2D, whatever 3D follows.
  tbg2's bus select draws its wall as two sprites (x 0-512 and 512-768), then a street-wide checkered floor and the bus:
  the floor made the screen count as HUD, so at 21:9 with `edges` its mascots, the bus icon, the start sign, the
  name label's end caps and the control-type dialog's frame went to the sides, away from the wall. They stay with the
  wall in the middle now; the wall stays 4:3 (black above the widened floor at the sides, as the game draws no more).

### tbg1 (`tokyobus/src/widescreen.{hpp,cpp}`)

How the projection was found: the 3D goes through one VU1 program (`vu1_bbc580c3cfefb36d`, almost all of the driving
view's vertices; `TOKYOBUS_PROFILE` names it). Its entry at 0x0720 (MSCAL 0xE4) loads four quadwords of VU1 data
(6-9) into vf1-vf4 and every vertex then goes `vf22 = M * v` (MULAx/MADDAy/MADDAz/MADDw with vf1-vf4), CLIPW, `q =
1/w`, `screen = vf22 * q * vf11 + vf12`, where vf11/vf12 (the viewport scale and offset, quadwords 18/19) are loaded
by the entry at 0x0788. M is the game's local-to-clip matrix: its x row (vf1.x-vf4.x) gives clip x. Dividing that row
by `widescreen` after the 0x0720 entry ran shows `widescreen` times as much of the world across the same 640 pixels,
and the display stretches the picture by the same factor: the 3D is wider, not stretched. CLIPW clips against the
narrowed x, so the wider view is clipped at the new edges, not the old ones.

- `Widescreen::after_vu_run(vu, unit, pc)` does it, from the machine's VU hook, for VU1 runs starting at 0x0720
  (that entry only loads registers and ends, so nothing is drawn with the matrix before the hook changes it).
- The HUD and menus go through the same program with a parallel projection: logging the matrices at 0x0720 showed
  w row (0, 0, 0, 1) and x row (1/320, 0, 0, -1), screen pixels to clip space, besides the 3D's perspective ones
  (w depending on x/y/z). A matrix whose w doesn't depend on x, y or z is left alone and marks what VU1 draws next as
  2D (`Widescreen::vu1_flat`, read at each XGKICK and carried with the packet to the GS: `Gs::gif_path`'s
  `path1_2d`), so the GS places it like the sprites. The 3D cab
  (a perspective matrix with the identity view) is widened with the streets.
- `sprite_keeps_shape`: a 2D primitive spanning the whole 640-pixel width (within a pixel of both edges: x0 <= 1 and
  x1 >= 639 in pixels, as the game gives its last pixel's position as the right edge) is a fade or a full-screen
  copy and stays full width; the rest keep their shape. Each driving frame starts with such a sprite (PATH2, 0..639,
  Z test always): the backdrop and the depth clear. Narrowed (when only x1 >= 640 counted), the street's depth test
  failed outside the middle and the sides kept an earlier picture (2026-12-23).
- Nothing on the EE is patched: the game's own culling of objects near the old edges is untouched. In the shots at
  16:9 the widened streets showed no objects missing at the sides, but that was not checked systematically.
  Compared at fixed pictures headless (GPU renderer, the same inputs, 2026-12-23): the lines and polygon corner in
  MODE SELECT's side bars and the 16:9 view that differed from the 4:3 one were VU1's clipper never clipping
  (docs/vu.md, "MAC / status / clip flags"; the "canopy" was the bus stop's roof, seen through
  unclipped polygons); the sides keeping an earlier picture were the backdrop sprite narrowed (above). Since both
  fixes the menus stay 4:3 in black bars, and the first stop and the drive off it at 16:9 are the 4:3 pictures widened.
- **The boarding view's panels** (fixed 2026-12-23). Their 3D uses the full-screen scale (320, or -320 mirrored)
  with the viewport's centre moved to the panel (vf12.x, loaded by the entry at 0x0788: 1840 for the left panel,
  2128 for the inside view; the full-screen view 2048) and the GS scissor cutting it to the panel (32-192 by 24-384,
  192-608 by 56-320). Widened about that centre while the frames (2D) were narrowed about the screen's, the left
  panel showed black in its right part and the inside view spilled past its frame. Now a perspective view whose
  centre is not 2048 is left as the game made it and drawn as 2D (`vu1_flat`); the game sets the viewport and loads
  the matrix in either order, so both entries decide, and a matrix narrowed for the full-screen view is put back
  exactly when a panel's viewport follows it.
- **2D under a scissor narrower than the frame** (`Gs::place_2d`): placed as one piece, the size of the scissor's
  box, on the frame's width (as a sprite that size would be), so a panel's 3D, its frame and anything drawn in it
  move together. Before, 2D in a sub-scissor was narrowed about the scissor's own middle, apart from the rest of the
  2D. **Every placed primitive's scissor is placed with it** (both renderers: `DrawCall::scissor`, and the software
  renderer's `setup_draw`), so 2D the game draws off the screen, or off a panel, stays out of view instead of being
  brought into the side bars by the narrowing (tbg2's menus slide pieces in from beyond x 640: a second "TOEI Bus"
  sign and "次へ" button showed at the right). The frame's width is FRAME.FBW * 64 (640 in both games).
- The factor follows `aspect_ratio` live (`render_changed`): 16:9 is 4/3, 21:9 exactly 7/4 (not 64:27).

### tbg2

Supported since 2026-12-23 (SLPM-65982 1.02), with the same treatment of its panels:
- Its five VU1 programs share a layout. Entry 0 (MSCAL 0) multiplies the camera's matrices by the model's into
  vf1-vf4, the screen matrix (the viewport applied: screen x = sx * clip x + cx * w), and vf13-vf16, the clip matrix
  CLIPW tests. It saves vf1-vf4 at data memory quadwords 0-3, from which a pass with a second matrix (quadwords
  20-23) restores them; the hook updates that copy too when it matched.
- (sx, cx) are solved from the two x rows (least squares over the four columns): the full-screen view (320, 2048),
  the mirror (74, 1840, scissor 38-185 by 36-279) and the boarding view's three panels (199, 2129; scissors
  38-185 by 26-337, 202-599 by 26-173 and by 190-337), all drawn straight into the frame (FBP 140), not into textures.
- The full-screen view is narrowed about cx in both matrices (clip x row times k; screen x row `k * row + (1 - k) *
  cx * w`). A view centred elsewhere is left alone and drawn as 2D with its scissor, like tbg1's panels.
- Checked headless at 16:9 against 4:3 (GPU renderer, 2026-12-23): the street (wider, the HUD kept), the mirror and
  the boarding view's three panels in their frames with the 4:3 pictures in them, and the menus (game select, the
  mascot, the bus select) 4:3 in the middle with their 3D wider. The bus select's 2D wall stays 4:3, so above the
  widened floor the sides are black.

### Draw distance

**Draw distance** scales the perspective far plane from 1x to 16x. Tokyo Bus Guide adjusts the clip matrix before the VU draws. Tokyo Bus Guide 2 also updates the matching screen-depth row, so the depth buffer and its clip tests use the same range.

## Settings mapping (part A)

`settings.hpp` has `aspect_ratio`, `render_resolution` and `anisotropy`. Map them to `RendererOptions` as follows:

- `widescreen = widescreen_factor(settings, screen_aspect) * 4/3 / (16/9)` for games patched to 16:9. Otherwise
  leave it at 1.
- `resolution = render_resolution` (1-4; 0 means "match the window", for which the machine calls
  `GsVk::set_window_height`). `anisotropy = anisotropy`.
- `backend`: Vulkan by default. Software is for tests and debugging, and has no setting yet.
- `bilinear` and `dither` should become settings ("texture filtering: game's own / nearest", "16-bit dither").

## Vulkan renderer (part F2: `gs_vk.{hpp,cpp}`, `gs_shaders/`, `tools/build_gs_shaders.py`)

`GsVk` implements `GsRenderer` (in `gs.hpp`). When `Gs::renderer` is set and `options.backend` is `vulkan`, the GS
hands each primitive to it as a `Gs::DrawCall`, which holds the registers in effect and the vertices. The GS still
owns local memory, transfers and CLUT loads. Before any of these reads or overwrites pages, it calls
`renderer->sync_local(pages)`. At vsync, `renderer->vsync(DisplayRegs)` composes the picture on the GPU, and
`GsVk::on_present` receives an image to pass to `host::Display::present_image`. The software path
(`gs_draw.cpp`, `Gs::compose`) is unchanged and remains the reference.

Wiring for the machine (part I): link `tokyobus_gs_vk`, then:

```cpp
GsVk vk(display.gpu(), gs.local_memory());
vk.queue_lock = &lock;  // the same lock as display.set_queue_lock
vk.on_present = [&](auto& p) { display.present_image(p.image, p.view, p.width, p.height, p.aspect, p.lines); };
gs.renderer = &vk;
```

### Render targets

- Each target is a `D32_SFLOAT` (Z) or `R8G8B8A8_UNORM` (colour) image keyed by (base block, FBW, layout, colour or
  Z), at `scale` times 1x. CT24 shares CT32's layout, and Z24 shares Z32's. The height is the scissor's bottom,
  rounded up to whole pages. A taller draw rebuilds the target from local memory.
- Colour holds the GS's own byte values (0x80 is alpha 1.0). 16-bit targets hold 5-bit values shifted up, with alpha
  0x80 or 0.
- Depth is `z * 2^-32` after clamping to the format's maximum. Z16 and Z24 are exact; Z32 keeps 24 bits of mantissa.
- Up to 48 targets are kept, least recently used first out.
- Each target has per-page state:
  - `synced`: the local-memory stamp when that page was last uploaded or written back.
  - `newer`: the GPU has drawn the page since then.
  - `invalid`: another target drew over the same memory.
- Before a target is used (drawn, sampled or displayed), other targets' newer pages in its range are written back.
  Then the pages that are stale by stamp, invalid, or never uploaded are uploaded. Colour pages go through a 1x
  staging image and a nearest blit. Depth pages are widened on the CPU.
- Write-back (`sync_local`) copies only the requested newer pages of the image to the host and waits. It takes one
  sample per GS pixel, at the scaled pixel `(x*s, y*s)`, which is where the GS samples (x.0). It then writes the
  pages into local memory with LocalMemory's swizzle: full words, but Z24 keeps its top byte. The GS calls it for:
  - local->host and local->local sources
  - host->local and local->local destinations (a partly overwritten target)
  - CLUT loads
  - texture decodes, whose pages may overlap a drawn target in another format
  - the display, when a circuit is not a target

### Textures

- Render target as texture: a CT32/CT24/CT16/CT16S texture is sampled from a colour target when:
  - its TBP is page aligned and lies inside the target
  - it has the same layout and TBW as the target

  It is sampled at the target's scale, with no readback. CT24 and CT16 alpha come from TEXA in the shader. When the
  texture is the target being drawn, the target is copied first, and the draw samples the copy.
- Every other texture is decoded on the CPU from local memory into RGBA8. CLUTs are applied on upload, with TEXA, as
  `gs_draw.cpp` does it. The cache is keyed on TEX0 (plus CLUT fields and TEXA) and the CLUT's *contents* (a hash,
  computed once per CLUT load), with up to 512 entries, looked up through a hash index of those keys.
- An entry is valid while none of its pages was written since it was built (page write stamps). When its pages were
  written, the pages' contents are hashed (each page once per write, cached by its stamp) and an entry with the same
  registers and the same bytes is reused: tbg1 uploads its textures again every frame through the same addresses,
  mostly unchanged, so most "uploads" cost a hash instead of a decode. Older contents stay cached until least recently
  used.
- The decode reads T8, T4 and CT32 a block's width at a time (`gs::inner_table`: a pixel's place in its block from a
  table, the block's address once); the other formats go through `LocalMemory::read`.
- Texture packs (`texture_packs.hpp`, `GsVk::set_texture_packs`): each texture decoded with packs on is named
  `<width>x<height>_<hash>.png` from its texels as the game stored them (CLUT indices, not their place in memory), its
  format and its CLUT's entries (`pack_name_of`). With dumping on it is saved once a run to the dump folder, its alpha
  doubled (the GS's 0x80 as a PNG's 255); turning dumping on decodes the cached textures again at their next use so
  that they are saved too. A PNG under that name in the load folder (or a folder in it) is read on the packs' thread,
  with every level where its sides are powers of two, and once read is drawn instead of the texture through the
  hardware sampler (linear, its levels, REPEAT/CLAMP; its alpha halved back). Region-clamped or -repeated textures and
  render targets keep the game's own. The packs are updated at each vsync on the GS's thread; changing the folders or
  Reload looks every replacement up again.
- A texel is taken 1/512 of a texel further on (`prim.frag`, `gs_draw.cpp`): interpolated, a tile's first pixel can come
  out a hair before its texel and show the next picture of an atlas (tbg1's title; `gs_vk_test` `tiles`).
- Sampling is done in the shader with `texelFetch`: the GS wrap modes (REPEAT, CLAMP, REGION_*), and nearest or
  bilinear chosen by the LOD as `fragment()` does it. Anisotropic filtering (`options.anisotropy` > 1) switches to a
  hardware sampler with anisotropy. That applies to 3D textures only (STQ, not FST), with both filters linear and
  REPEAT/CLAMP wrapping.

### Pipelines

`prim.vert`/`prim.frag` are compiled once, at build time, into `gs_shaders.inc`. The variants are specialization
constants, cached in a map:
- TME, TFX, TCC, FGE, ATST and the alpha-test pass
- shader blending, A/B/C/D, COLCLAMP
- frame bits (32/24/16), DATE/DATM, FBA, PABE, DTHE, FST
- texture source (decoded, or a target read as CT32/CT24/CT16), hardware sampling, FBMSK in the shader

The fixed state in each pipeline is the topology, depth op and write, blend factors, op and colour write mask.
Viewport, scissor and blend constants are dynamic.

Every pipeline is made through Vulkan's pipeline cache, kept between runs in `pipelines.bin` in the game's data folder
(`qilin::host::user_folder()`: `tokyobus1` and `tokyobus2` each have their own) by `host::PipelineCache`
(`host/src/pipeline_cache.cpp`, Toy Commander's renderer's cache made a host helper):
- the file is a header of ours (magic, version, the device's vendor, device and driver version, its
  `pipelineCacheUUID`, the data's length and FNV-1a hash), then the driver's data. Another device's or driver's, or a
  damaged or cut-short file, is not given to the driver; a good one is merged in (`vkMergePipelineCaches`) at the start.
- it is written by a thread of its own at a background priority, 2 s after the last new pipeline (a new scene's come
  together and are written once), never on the GS's thread, and when the renderer goes. Written whole or not at all
  (`cache_file::write`: a synced temporary, then replaced); a failed write stays pending and is tried again 2 s later.
- `GsVk`'s third argument names another file (an empty path: none kept; the tests use their own). The log says how
  many bytes the file gave back, and at the end how many pipelines were made and how long that took (each one is a
  stall of the GS's thread).

- Pixel centres: vertices are placed at `x*s + 0.5`, so the GS's sample point x.0 is the scaled pixel's centre.
  Vulkan's top-left rule matches the GS's.
- Flat shading is resolved on the CPU (the GS uses the last vertex's colour). Sprites become two triangles. STQ is
  interpolated without perspective and divided per pixel, as the software path does.
- Blending, `((A-B)*C>>7)+D`:
  - **Fixed-function** when the equation is `Cs*(a+b*f) ± Cd*(c+d*f)` with each factor 0, 1, f or 1-f, where
    `f = FIX/128`, `C = FIX <= 0x80`, and blend constants supply f. COLCLAMP must be on, with no PABE, no dither
    and a 32/24-bit target. Typical uses: (Cs-Cd)*FIX+Cd, Cs*FIX+Cd, Cd-Cs.
  - **Shader** otherwise: C = As or Ad, FIX > 0x80, 16-bit targets, COLCLAMP off (wrap), PABE, DATE, and FBMSK
    other than whole bytes. The target is copied (only the batch's rectangle) and the shader reads that copy as the
    framebuffer, so blending is exact. A batch never holds two primitives whose rectangles overlap, so each pixel
    reads what was there before it. Overlapping blended primitives therefore cost one copy and one draw each.
  - **Dual-source** for C = As (with D = Cd or 0, the common alpha blend): `host::Gpu` enables `dualSrcBlend` when
    the device has it (`Gpu::dual_source_blend`), and the fixed-function factors become SRC1_ALPHA /
    ONE_MINUS_SRC1_ALPHA with `prim.frag` built with `DUAL` writing `min(As, 128)/128` as the second output. As > 0x80
    would clamp to 1 there (the GS scales by up to 2), so such draws take the shader path: As from the vertices (no
    texture, or TCC 0) above 0x80, or with TCC 1 As as TFX makes it from the decoded texels' largest alpha (At * Af >> 7,
    At, or At + Af for highlight): a glow texture with alpha 0xFF drawn Cs * As + Cd was half as bright before. A
    render target's alpha isn't known and is taken as at most 0x80. Without the feature those blends take the shader
    path. In tbg1's menus this took ~11,000 shader-blend copies a second to 0.
- Alpha test: KEEP discards. FB_ONLY, ZB_ONLY and RGB_ONLY draw the primitive twice: passing pixels with the normal
  masks, then failing pixels with that mode's masks (no Z write, no colour, or RGB only). As the second pass is
  drawn after the whole batch's first, a batch never holds two such primitives whose rectangles overlap (an earlier
  primitive's failing pixels were left over a later one's passing ones).
- FBMSK with whole bytes uses the colour write mask; CT24 never writes alpha.
- ZTST NEVER draws nothing. With ZTE off, depth is ALWAYS, and Z is written unless ZMSK is set, as in the software
  path.

### Display

`compose.frag` merges the two circuits as `Gs::compose` does (PMODE MMOD/ALP or pixel alpha, SLBG/BGCOLOR), at the
output scale. A circuit whose DISPFB matches a target (block, FBW, layout, and the rectangle inside it) is read from
the GPU target. Otherwise its rectangle is decoded from local memory into a 1x image. The output alternates between
two images, which are left in TRANSFER_SRC_OPTIMAL for `present_image`. SMAA/FSR/CRT are the host's.

### Command flow

- There are two frame slots, each with its command buffer, fence, descriptor pool and 32 MiB host-visible staging
  buffer for vertices and uploads.
- Readbacks (write-backs and `read_picture`) go through a buffer of their own (`host::Buffer::readback`), in
  host-cached memory where the device has it: coherent if it can be, otherwise invalidated
  (`Buffer::invalidate`, whole `nonCoherentAtomSize` atoms) after the wait. The CPU reads every byte back, and
  uncached (write-combined) memory reads a load at a time. The copy is followed by a TRANSFER -> HOST_READ barrier.
  Each readback is waited for before the next, so one buffer serves them all (grown when a larger one comes).
- Every image stays in GENERAL layout. A full memory barrier is placed before each rendering scope and around each
  copy or upload. This is simple and obviously correct; it is not yet tuned.
- Primitives with identical state go into one draw.
- Write-backs submit and wait, which is the only CPU/GPU stall.
- vsync submits without waiting.

### Short of graphics memory

- An image is asked for with `host::Image::try_create`. Refused, the renderer waits for the work under way, lets go of
  what it can make again (images dropped but not yet destroyed, textures and pack pictures the frame doesn't use) and asks once more.
- Still refused: a pack picture goes without its two largest levels, then the game's own texture is drawn; an upload's
  staging image is done without (the pixels are widened on the CPU); a target makes the renderer draw at one step less
  (`lower_scale`: 4x, 3x, 2x, 1x), after which the draw or the vsync is done again. At 1x there is nothing left to give
  up, and the game stops with the reason.
- The menu's setting stays as it was; `take_lowered()` tells the game of it once, for its notice.
- A submit refused for want of memory is tried again for three seconds.
- `Image::refuse_for_test` refuses allocations in `gs_vk_test`, whose picture must be the same.

### Anti-aliasing

The renderer's own: supersampling by `render_resolution` (2-4x, or as the window holds), shown at the window's size
by the host; SMAA 1x on the composed picture (the host's). MSAA was looked at (2026-12-12) and left out: every path
that touches a target would need a multisampled form, and the GS's tricks lean on them every frame:
- uploads from local memory go through a 1x staging image and `vkCmdBlitImage`, depth through
  `vkCmdCopyBufferToImage`: neither takes a multisampled image, so both would become draws (depth through
  `gl_FragDepth`);
- write-backs (`vkCmdCopyImageToBuffer`) need a resolved image first, colour by `vkCmdResolveImage` (an average, where
  the GS's sample at x.0 is what local memory should get), depth by a render pass's depth resolve (sample 0);
- a target sampled as a texture (render-to-texture: tbg2's mirror and boarding panels, full-screen copies) and the
  display's compose would read a resolved copy kept per target and made again whenever the target was drawn;
- shader blending, DATE and feedback textures read a copy of the target as the framebuffer: per sample, that is a
  multisampled copy read with `texelFetch(..., gl_SampleID)` and those pipelines run per sample (sample shading), so
  each sample still reads what was there before it;
- 16-bit targets' 5-bit values and alpha 0x80/0 averaged at edges, and every specialisation doubled by the sample
  count (the pipeline cache).
Supersampling has none of that (each scaled pixel is a real GS pixel, read back at x.0 as now) and costs only fill
rate; a better downscale filter than the host's bilinear (host/, Toy Commander's) is where the gain is.

### Tests and tolerance

`gs_vk_test` (headless, skipped with exit 77 when there is no Vulkan 1.3 device) runs the same scenes on a software
`Gs` and a Vulkan `Gs`, at 1x and then at 2x. The scenes are `gs_draw_test`'s plus:
- overlapping shader-blended sprites, FIX and reverse-subtract fixed blending
- all four AFAIL modes, FBMSK partial and whole-byte, DATE
- a 16-bit frame with blending and dither, and a Z16 buffer
- a bilinear, perspective, fogged triangle
- render-to-texture, lines and points
- a local->host readback of drawn pixels

It then runs 1x twice more with a pipeline cache file: nothing is given back the first time, the file is written when
the renderer goes, and the second run is given it back and draws the same. `qilin_pipeline_cache_test` checks the file's
header (another device's, driver's or cache UUID's, damaged and cut-short files refused) and, on a device, the saver
thread, a failed write kept pending and done again, and the write at the end.

The test then compares:
- the readback bytes
- the displayed picture
- local memory after `write_back_all()`: the CT32 frame, Z32, the CT16 frame and the render target

**Tolerance:** each 8-bit channel may differ by 2 (±1 for 5-bit channels; Z exact). At most 24 pixels per region may
differ by more, which covers rasterisation edges. Measured on a GTX 1080 Ti: every region is within 2 except the
20 pixels of the one line. Vulkan's line rule is not the GS's (`gs_draw.cpp` steps a DDA). Triangles, sprites,
points, Z, blending, textures, the 16-bit frame and render-to-texture match.

**Open (GPU path):**
- A line is a band one GS pixel wide centred on it along its minor axis (two triangles from the first pixel to the
  last, which is left out as the GS does; halves rounded away from the first pixel, as the software renderer does),
  not a Vulkan line one scaled pixel wide (which stepped a pixel off along some slopes, and was thin when
  upscaled). The band is moved by 1/64 pixel so that no sample sits on its edges.
- Z32 depth precision is 24 bits.
- A render target sampled as a texture with TCC is taken to have alphas <= 0x80 in dual-source blends; Ad and
  FIX > 0x80 blends take the shader (copy) path.
- Feedback textures read the batch's starting picture.
- Mipmaps (MXL > 0) use the base level, as in the software path.
- Region-clamped textures larger than their target clamp at the target's edge, instead of reading the memory
  beyond it.
- The barriers are coarse (they cost nothing measurable in tbg1).
- Widescreen in tbg1, open: the HUD's dark strip spans the whole width, so it stays full width while the gauges in it
  move (in `edges` the clock and times sit at the strip's end; at 16:9 that looks right, at 21:9 and wider it would
  not). The game's culling of objects at the old edges is not checked. Only the driving and menu screens seen in the
  scripted runs were looked at; other 2D drawn through VU1 with a perspective matrix would be widened, not kept.
- The GPU's pictures were compared with the software renderer's at a few points by eye (the same pictures, 1x), not
  pixel by pixel over a run.
- `vu1_flat` (tbg1's HUD through VU1) was asked when the GS drew the packet, on the GS's thread (main.cpp
  `GsThread`), not when VU1 kicked it: a packet still queued when the next MSCAL 0x0720 loaded the other matrix was
  placed by that matrix's state. It is now read at the XGKICK and travels with the packet (`GsThread`'s items,
  `Gs::gif_path`'s `path1_2d`).

## A lost graphics device

The driver may stop or reset the GPU while a game runs (`VK_ERROR_DEVICE_LOST`: a driver's fault or update, a card
overheating, the computer woken from sleep). Any thread that draws may find it: the GS's and the clock's in `GsVk`, whose
calls then do nothing more (`lost()`), or the window's in presenting. From there `Gs` draws in software into local memory
(`Gs::on_gpu`), the window's loop pauses the game at its next vertical blank (`draw_again`, `main.cpp`), makes the window,
the device, `GsVk` and the menu again, and the game goes on where it was. The controllers stay open, with their ports.
While no card is there the window waits, answers, and can be closed (`Display::wait_for_card`). The third loss within two
minutes ends the game with the reason.

What is only on the card, and what the player sees:

- the frame buffers (both of them), depth, and what is drawn to be read as a texture (tbg2's mirror and boarding panels,
  full-screen copies): drawn anew with every frame of the game, so whole again with its next one;
- a picture drawn once and shown on (a logo, a title, a loading screen): it would be black, or what local memory held
  there before, until the game draws it again. `keep_still` writes a target that is shown or read, and hasn't been drawn
  into for a second, to local memory once; the next renderer finds it there, at the game's own resolution until the game
  draws it again. A still picture less than a second old is lost;
- textures, palettes and uploaded pictures are in local memory anyway and are decoded again.

The log says at a loss what only the card had (`only_on_card`: each target, how many of its pages, and how many vertical
blanks ago it was drawn and used). `QILIN_LOSE_DEVICE=<picture>[,<picture>...]` pretends a loss at those pictures,
`QILIN_TEST_NO_CARD=<n>` that the first `n` looks find no card; `gs_vk_test` compares the picture after a loss with the
software renderer's.

## Measured

**tbg1 in the window** (GTX 1080 Ti, Windows 11, 2026-12-10; `TOKYOBUS_FPS=10`, `TOKYOBUS_CLOCK=frames`, the title
screen through the menus to driving a practice course with the accelerator tapped):

| render resolution | presented (menus and driving) | 1% low | worst frame (outside a resolution change) | the game's own rate while driving |
|---|---|---|---|---|
| 1x (640x448) | 59.9 fps, 16.68 ms mean | 41-52 fps | 21-35 ms | 30 fps (97-100% of flips 2 vertical blanks apart) |
| 2x | 59.6-59.9 fps, 16.68-16.79 ms | 32-51 fps | 22 ms | 30 fps (98-100%) |
| 4x | 59.9 fps, 16.68 ms | 41-53 fps | 20-34 ms | 30 fps (97-99%) |

A resolution change costs one 110-200 ms frame (the targets are made again). The game paces itself: it spins on PCR0
until 26.25 ms (driving) or 14.2 ms (menus) passed since its last frame (0x139180), then waits for a vertical blank to
flip, so 30 frames a second while driving and 60 in the menus is its own rate; `TOKYOBUS_FPS` counts the flips by
the vertical blanks between them.

Where it started (the first windowed runs, the same scenes): menus 13 flips a second, driving 10, presented frames
44-47 fps. What it took, measured with `TOKYOBUS_PROFILE` on the guest's thread:

| change | effect |
|---|---|
| dual-source blending (C = As) | shader-blend copies 11,000 a second in the menus to 0; menus 13 -> 14 flips, driving 10 -> 19 |
| presentation on the main thread (was the clock's, racing the menu's ImGui) | no more crashes in the overlay; the clock thread never waits for the screen |
| texture cache by content (CLUT hash, page hashes, reuse of the same bytes) | driving: 63,000 texture decodes per 10 s to 0-470 (15,000-21,000 found unchanged) |
| `host_to_local` a block's width at a time (`gs::inner_table`) | `Gs::host_to_local` + `LocalMemory::write` + `addr8` 35% of the guest's thread to 0 in the driving profile |
| T8/T4 `host_to_local` a whole row of blocks at a time when the transfer covers it (each word gathered and written once; tbg2) | the uploads (about 3.3 MB a frame on tbg2's street) 17.6% of the VIF1 thread to 6% |
| texture decode of T8/T4/CT32 a block's width at a time; per-page hash cache; a hash index of the cache | the texture lookups and decodes about 10% of the guest's thread |
| the GS on its own thread (main.cpp `GsThread`: the GIF's packets queued in order; the guest's GS register accesses wait for those before them; `TOKYOBUS_GS_SYNC=1` turns it off) | tbg2's street with VIF1's thread: about 15 -> 24-26 game frames a second, with the VU changes of docs/vu.md |
| result | driving 26 -> 30 flips a second (the game's cap), steady; the guest's thread spends ~38% of its time in the game's own waits |

Pipeline cache and readbacks (GTX 1080 Ti, 2026-12-10; the same scripted 100 s from boot to driving, 1x, the NVIDIA
driver's own shader cache off with `__GL_SHADER_DISK_CACHE=0` so that only ours counts):

| | first run (no `pipelines.bin`) | second run (253 KB given back) |
|---|---|---|
| pipelines made (on the GS's thread) | 13, 28.3 ms in all, the slowest 3.9 ms | 12, 2.3 ms in all, the slowest 0.7 ms |

The pictures (`TOKYOBUS_SHOTS`, every 300th) are pixel for pixel those of the build before. `gs_vk_test` alone: 24
pipelines, 47.6 ms, then 3.0 ms from the file. Readbacks from host-cached memory (`HOST_VISIBLE | HOST_COHERENT |
HOST_CACHED` on this card) instead of the staging buffer's uncached memory: the CPU's side of `gs_vk_test`'s 36
write-backs (1.13 million scaled pixels read and written into local memory) 82-120 ms -> 9-10 ms. tbg1 itself hardly
reads back: 0-4 write-backs in its first 10 s (the logos) and none after, at 1x and 4x, so `TOKYOBUS_PROFILE` over
driving shows no difference either way; the gain is for scenes and games that read targets back.

What is left on the guest's thread while driving (`TOKYOBUS_PROFILE=6600-9000`): the VU1 program 26% (+7% in
`vuf::mul/add` calls; forcing those inline made MSVC's code generator crash on the EE test program, so they stay
calls), the game's vertical-blank and PCR0 waits ~38%, texture lookups ~9%, VIF unpack 2%.

Unit tests: `gs_draw_test` (now also host->local transfers of every format against pixel-by-pixel writes, and the
widescreen placement), `gs_vk_test` 1x/2x (shader blending 3 batches, was 8), all 35 ctest tests pass (MSVC /W4 /WX);
the changed files are syntax-checked with zig Clang `-Werror` for x86_64-linux and aarch64-macos.
