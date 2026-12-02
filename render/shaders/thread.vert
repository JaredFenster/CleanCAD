#version 440
// A face drawn as threaded: mesh.vert's, and its place in the mesh's own coordinates, for the fragment shader to work the thread out from.
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec4 iRow0;
layout(location = 3) in vec4 iRow1;
layout(location = 4) in vec4 iRow2;
layout(location = 5) in vec4 iColor;
layout(location = 6) in vec4 iParams;
layout(location = 7) in vec4 iAxisAt;    // xyz: on the axis, w: pitch
layout(location = 8) in vec4 iAxisDir;   // xyz: along it, w: +1 right handed, -1 left
layout(location = 9) in vec4 iRange;     // x, y: along the axis from iAxisAt; z: 1 for a hole's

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

layout(location = 0) out vec3 vNormal;
layout(location = 1) out vec3 vViewPos;
layout(location = 2) out vec4 vColor;
layout(location = 3) out vec3 vLocal;
layout(location = 4) out vec3 vAxisView;
layout(location = 5) flat out vec4 vAxisAt;
layout(location = 6) flat out vec4 vAxisDir;
layout(location = 7) flat out vec4 vRange;

void main()
{
    vec4 p = vec4(inPos, 1.0);
    vec3 world = vec3(dot(iRow0, p), dot(iRow1, p), dot(iRow2, p));
    vec3 n = vec3(dot(iRow0.xyz, inNormal), dot(iRow1.xyz, inNormal), dot(iRow2.xyz, inNormal));
    vec3 a = vec3(dot(iRow0.xyz, iAxisDir.xyz), dot(iRow1.xyz, iAxisDir.xyz), dot(iRow2.xyz, iAxisDir.xyz));
    vec4 vp = frame.view * vec4(world, 1.0);
    vViewPos = vp.xyz;
    vNormal = mat3(frame.view) * n;
    vAxisView = mat3(frame.view) * a;
    vColor = iColor;
    vLocal = inPos;
    vAxisAt = iAxisAt;
    vAxisDir = iAxisDir;
    vRange = iRange;
    gl_Position = frame.viewProj * vec4(world, 1.0);
}
