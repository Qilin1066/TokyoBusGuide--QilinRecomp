#version 450
// The display circuits merged by PMODE (gs.cpp's compose(), which this matches at 1x): circuit 1 over circuit 2 or
// BGCOLOR, by ALP or the pixel's alpha (0x80 = 1).
layout(set = 0, binding = 0) uniform sampler2D u_c1;
layout(set = 0, binding = 1) uniform sampler2D u_c2;
layout(push_constant) uniform PC {
    ivec4 c1;     // DBX, DBY, width, height (1x)
    ivec4 c2;
    ivec4 mode;   // EN1 | EN2 << 1 | MMOD << 2 | SLBG << 3 | C1 24-bit << 4 | C2 24-bit << 5, ALP, BGCOLOR, out scale
    ivec4 scale;  // circuit 1's source scale, circuit 2's
} pc;
layout(location = 0) out vec4 o_color;

bool fetch(sampler2D s, ivec4 c, int ss, bool a24, ivec2 p, out ivec3 rgb, out int a) {
    rgb = ivec3(0); a = 0;
    if (p.x >= c.z || p.y >= c.w) return false;
    ivec2 q = c.xy * ss + ivec2(floor((gl_FragCoord.xy - 0.5) * float(ss) / float(pc.mode.w)));
    ivec4 v = ivec4(round(texelFetch(s, q, 0) * 255.0));
    rgb = v.rgb;
    a = a24 ? 128 : v.a;
    return true;
}

void main() {
    int m = pc.mode.x;
    bool en1 = (m & 1) != 0, en2 = (m & 2) != 0, mmod = (m & 4) != 0, slbg = (m & 8) != 0;
    ivec2 p = ivec2(floor(gl_FragCoord.xy / float(pc.mode.w)));
    int bg = pc.mode.z;
    ivec3 lower = ivec3(bg & 255, (bg >> 8) & 255, (bg >> 16) & 255), upper;
    int la, ua;
    if (en2 && !slbg) fetch(u_c2, pc.c2, pc.scale.y, (m & 32) != 0, p, lower, la);
    ivec3 res = lower;
    if (en1) {
        fetch(u_c1, pc.c1, pc.scale.x, (m & 16) != 0, p, upper, ua);
        int k = mmod ? pc.mode.y : min(255, ua * 2);
        res = (upper * k + lower * (255 - k)) / 255;
    } else if (!en2) {
        res = ivec3(0);
    }
    o_color = vec4(vec3(res) / 255.0, 1.0);
}
