#version 440
layout(location = 0) in float vT;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform Frame {
    // The same in every shader (GLSL 1.20, which Mesa's compatibility contexts get, makes this one
    // struct shared by both stages, and refuses to link two that differ).
    mat4 viewProj;
    mat4 view;
    vec4 params;        // x: ortho, y: NDC y-up sign, zw: viewport size in pixels
    vec4 bgTop;         // the background gradient, from the theme
    vec4 bgBottom;
    vec4 analysis;      // x: mode (0 none, 1 zebra, 2 draft, 3 curvature, 4 accessibility, 5 minimum radius), y, z: its values
    vec4 analysisDir;   // the direction it looks along, in view space
} frame;

void main()
{
    // Fusion-like: a vertical gradient, top colour to bottom colour.
    fragColor = vec4(mix(frame.bgBottom.rgb, frame.bgTop.rgb, clamp(vT, 0.0, 1.0)), 1.0);
}
