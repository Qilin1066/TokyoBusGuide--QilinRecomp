#version 450
// The GS pixel pipeline (gs_draw.cpp's fragment(), which this must match at 1x): texture and TFX, fog, alpha test,
// destination alpha test, ((A-B)*C>>7)+D blending, dither, COLCLAMP, FBA, FBMSK, 16-bit quantisation. Fixed-function
// Vulkan blending does the blend when it can express it (ACCURATE 0); otherwise the shader reads a copy of the
// target (ACCURATE 1) and blending is off (docs/gs.md, "Vulkan renderer").
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"
layout(constant_id = 0) const int TME = 0;
layout(constant_id = 1) const int TFX = 0;
layout(constant_id = 2) const int TCC = 0;
layout(constant_id = 3) const int FGE = 0;
layout(constant_id = 4) const int ATST = 1;
layout(constant_id = 5) const int ATMODE = 0;   // 0: no test; 1: drop failing pixels; 2: drop passing pixels
layout(constant_id = 6) const int ACCURATE = 0;
layout(constant_id = 7) const int SA = 0;
layout(constant_id = 8) const int SB = 0;
layout(constant_id = 9) const int SC = 0;
layout(constant_id = 10) const int SD = 0;
layout(constant_id = 11) const int COLCLAMP = 1;
layout(constant_id = 12) const int FBITS = 32;
layout(constant_id = 13) const int DATE = 0;    // 0: off; 1: DATM 0; 2: DATM 1
layout(constant_id = 14) const int FBA = 0;
layout(constant_id = 15) const int PABE = 0;
layout(constant_id = 16) const int DTHE = 0;
layout(constant_id = 17) const int FST = 0;
layout(constant_id = 18) const int TEXSRC = 0;  // 0: decoded RGBA; a render target read as 1: CT32, 2: CT24, 3: CT16
layout(constant_id = 19) const int HW = 0;      // hardware (anisotropic) sampling
layout(constant_id = 20) const int BLEND = 0;
layout(constant_id = 21) const int FBMSK = 0;   // merge FBMSK in the shader (ACCURATE)

layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(set = 0, binding = 1) uniform sampler2D u_hw;
layout(set = 0, binding = 2) uniform sampler2D u_dst;

layout(location = 0) noperspective in vec4 v_color;
layout(location = 1) noperspective in vec3 v_stq;
layout(location = 2) noperspective in float v_fog;
layout(location = 0) out vec4 o_color;
#ifdef DUAL
// prim_dual (built with -DDUAL, used where the device has dualSrcBlend): the blend's C = As as a second output, so
// that Cs*As + Cd*(1-As) and the like are fixed-function blending (SRC1_ALPHA) rather than a copy of the target. The
// factor is As/128 clamped to 1: a fixed-point target clamps blend factors to [0, 1] (As > 0x80 isn't exact).
layout(location = 0, index = 1) out vec4 o_factor;
#endif

int wrapc(int i, int mode, int size, int mn, int mx) {
    if (mode == 0) i &= size - 1;
    else if (mode == 1) i = clamp(i, 0, size - 1);
    else if (mode == 2) i = clamp(i, mn, mx);
    else i = (i & mn) | mx;
    return clamp(i, 0, size - 1);
}

ivec4 texel(int x, int y) {
    int tw = pc.tex.x, th = pc.tex.y, w = pc.tex.z;
    ivec2 p = ivec2(wrapc(x, w & 3, tw, pc.region.x, pc.region.y), wrapc(y, (w >> 2) & 3, th, pc.region.z, pc.region.w));
    int s = pc.misc2.w >> 8;
    ivec2 o = ivec2(pc.tex.w & 0xFFFF, pc.tex.w >> 16);
    ivec4 c = ivec4(round(texelFetch(u_tex, clamp((p + o) * s, ivec2(0), textureSize(u_tex, 0) - 1), 0) * 255.0));
    int ta0 = pc.misc.w & 255, ta1 = (pc.misc.w >> 8) & 255;
    bool aem = ((pc.misc.w >> 16) & 1) != 0;
    if (TEXSRC == 2) c.a = (aem && c.rgb == ivec3(0)) ? 0 : ta0;
    if (TEXSRC == 3) c.a = c.a >= 128 ? ta1 : ((aem && c.rgb == ivec3(0)) ? 0 : ta0);
    return c;
}

void main() {
    ivec2 fc = ivec2(gl_FragCoord.xy);
    ivec2 px = ivec2(floor(gl_FragCoord.xy / pc.scale));
    int sm = pc.misc2.w & 3;
    if ((sm == 2 && (px.y & 1) == 1) || (sm == 3 && (px.y & 1) == 0)) discard;

    ivec4 c = ivec4(floor(v_color + 0.5));
    if (TME != 0) {
        float q = FST != 0 ? 1.0 : v_stq.z;
        vec2 uv = FST != 0 ? v_stq.xy : v_stq.xy / (q != 0.0 ? q : 1e-20) * vec2(pc.tex.xy);
        int w = pc.tex.z;
        bool mag = ((w >> 4) & 1) != 0, mn = ((w >> 5) & 1) != 0;
        bool linear = mag;
        if (mag != mn) {
            float lod = pc.k;
            if (((w >> 6) & 1) == 0) lod = log2(1.0 / max(abs(q), 1e-20)) * float(1 << ((w >> 8) & 3)) + pc.k;
            linear = lod <= 0.0 ? mag : mn;
        }
        ivec4 t;
        if (HW != 0) {
            t = ivec4(texture(u_hw, uv / vec2(pc.tex.xy)) * 255.0 + 0.5);
        } else if (!linear) {
            // (Interpolated, a texel's first pixel can come out a hair before it, and another picture of the same texture
            // showed: the lines at the top and the left of tbg1's title. gs_draw.cpp has the same.)
            t = texel(int(floor(uv.x + 1.0 / 512.0)), int(floor(uv.y + 1.0 / 512.0)));
        } else {
            vec2 f = uv - 0.5;
            ivec2 i = ivec2(floor(f));
            vec2 a = f - vec2(i);
            vec4 top = vec4(texel(i.x, i.y)) * (1.0 - a.x) + vec4(texel(i.x + 1, i.y)) * a.x;
            vec4 bot = vec4(texel(i.x, i.y + 1)) * (1.0 - a.x) + vec4(texel(i.x + 1, i.y + 1)) * a.x;
            t = ivec4(top * (1.0 - a.y) + bot * a.y + 0.5);
        }
        if (TFX == 0) {
            c.rgb = clamp((c.rgb * t.rgb) >> 7, 0, 255);
            if (TCC != 0) c.a = clamp((c.a * t.a) >> 7, 0, 255);
        } else if (TFX == 1) {
            c.rgb = t.rgb;
            if (TCC != 0) c.a = t.a;
        } else if (TFX == 2) {
            c.rgb = clamp(((c.rgb * t.rgb) >> 7) + c.a, 0, 255);
            if (TCC != 0) c.a = clamp(t.a + c.a, 0, 255);
        } else {
            c.rgb = clamp(((c.rgb * t.rgb) >> 7) + c.a, 0, 255);
            if (TCC != 0) c.a = t.a;
        }
    }
    if (FGE != 0) {
        int f = clamp(int(floor(v_fog + 0.5)), 0, 255);
        ivec3 fog = ivec3(pc.misc.z & 255, (pc.misc.z >> 8) & 255, (pc.misc.z >> 16) & 255);
        c.rgb = (f * c.rgb + (255 - f) * fog) >> 8;
    }
    if (ATMODE != 0) {
        int aref = pc.misc.x;
        bool pass = ATST == 0 ? false : ATST == 1 ? true : ATST == 2 ? c.a < aref : ATST == 3 ? c.a <= aref
                  : ATST == 4 ? c.a == aref : ATST == 5 ? c.a >= aref : ATST == 6 ? c.a > aref : c.a != aref;
        if (ATMODE == 1 && !pass) discard;
        if (ATMODE == 2 && pass) discard;
    }

    ivec4 d = ivec4(0);
    if (ACCURATE != 0) {
        d = ivec4(round(texelFetch(u_dst, fc, 0) * 255.0));
        if (FBITS == 24) d.a = 128;
    }
    if (DATE != 0 && (d.a >= 128) != (DATE == 2)) discard;

#ifdef DUAL
    o_factor = vec4(float(min(c.a, 128)) / 128.0);
#endif
    if (ACCURATE != 0 && BLEND != 0 && !(PABE != 0 && c.a < 128)) {
        int cc = SC == 0 ? c.a : SC == 1 ? d.a : pc.misc.y;
        ivec3 va = SA == 0 ? c.rgb : SA == 1 ? d.rgb : ivec3(0);
        ivec3 vb = SB == 0 ? c.rgb : SB == 1 ? d.rgb : ivec3(0);
        ivec3 vd = SD == 0 ? c.rgb : SD == 1 ? d.rgb : ivec3(0);
        c.rgb = (((va - vb) * cc) >> 7) + vd;
    }
    if (DTHE != 0) {
        int i = (px.y & 3) * 4 + (px.x & 3);
        int word = i < 8 ? pc.misc2.y : pc.misc2.z;
        int v = (word >> ((i & 7) * 4)) & 7;
        c.rgb += v >= 4 ? v - 8 : v;
    }
    if (COLCLAMP != 0) c.rgb = clamp(c.rgb, 0, 255);
    else c.rgb &= 255;
    c.a &= 255;
    if (FBA != 0) c.a |= 128;
    if (FBITS == 16) {
        c.rgb = (c.rgb >> 3) << 3;
        c.a = c.a >= 128 ? 128 : 0;
    }
    if (FBMSK != 0) {
        uint m = uint(pc.misc2.x);
        if (FBITS == 16) {
            ivec3 m5 = ivec3((m >> 3) & 31u, (m >> 11) & 31u, (m >> 19) & 31u) << 3;
            c.rgb = (c.rgb & ~m5) | (d.rgb & m5);
            if ((m >> 31) != 0u) c.a = d.a;
        } else {
            ivec4 mb = ivec4(m & 255u, (m >> 8) & 255u, (m >> 16) & 255u, m >> 24);
            c = (c & ~mb) | (d & mb);
        }
    }
    o_color = vec4(c) / 255.0;
}
