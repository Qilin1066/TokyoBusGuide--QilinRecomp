#version 450
// A GS vertex: window pixels at 1x (12.4 / 16), depth already scaled to 0-1, colour 0-255, STQ (or UV, Q 1), fog.
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"
layout(constant_id = 30) const int POINT = 0;
layout(location = 0) in vec2 in_xy;
layout(location = 1) in float in_z;
layout(location = 2) in uvec4 in_rgba;  // R8G8B8A8_UINT
layout(location = 3) in vec3 in_stq;
layout(location = 4) in float in_fog;
layout(location = 0) noperspective out vec4 v_color;
layout(location = 1) noperspective out vec3 v_stq;
layout(location = 2) noperspective out float v_fog;
void main() {
    // The GS samples a pixel at its corner (x.0), Vulkan at its centre: half a (scaled) pixel across.
    vec2 p = in_xy * pc.scale + 0.5;
    if (POINT != 0) p += (pc.scale - 1.0) * 0.5;
    gl_Position = vec4(p / pc.target * 2.0 - 1.0, in_z, 1.0);
    gl_PointSize = pc.scale;
    v_color = vec4(in_rgba);
    v_stq = in_stq;
    v_fog = in_fog;
}
