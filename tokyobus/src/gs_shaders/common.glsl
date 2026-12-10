// Shared by prim.vert and prim.frag: the push constants (gs_vk.cpp's PushConstants, 80 bytes).
layout(push_constant) uniform PC {
    vec2 target;   // the target's size in its own (scaled) pixels
    float scale;   // the target's scale
    float k;       // TEX1.K
    ivec4 tex;     // TW, TH (texels); WMS | WMT << 2 | MMAG << 4 | MMIN << 5 | LCM << 6 | L << 8; ox | oy << 16
    ivec4 region;  // CLAMP: MINU, MAXU, MINV, MAXV
    ivec4 misc;    // AREF, FIX, FOGCOL, TA0 | TA1 << 8 | AEM << 16
    ivec4 misc2;   // FBMSK, DIMX bits 0-31, DIMX bits 32-63, SCANMSK | source scale << 8
} pc;
