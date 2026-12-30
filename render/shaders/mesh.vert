#version 440
// Faces, instanced: one instance per scene object (or per highlight draw).
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec4 iRow0;     // rigid transform, rows of a 3x4 matrix
layout(location = 3) in vec4 iRow1;
layout(location = 4) in vec4 iRow2;
layout(location = 5) in vec4 iColor;
layout(location = 6) in vec4 iParams;   // x: edge width (px), unused here; y: shows the analysis; z, w: pulled towards the eye
                                        // (a highlight over a surface it isn't part of): z a fraction of the way (perspective),
                                        // w a distance (orthographic)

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

layout(location = 0) out vec3 vNormal;   // view space
layout(location = 1) out vec3 vViewPos;  // view space
layout(location = 2) out vec4 vColor;
layout(location = 3) out float vAnalyse;  // positive: analysis; -1: buried cut; -2: exposed tool

void main()
{
    vec4 p = vec4(inPos, 1.0);
    vec3 world = vec3(dot(iRow0, p), dot(iRow1, p), dot(iRow2, p));
    vec3 n = vec3(dot(iRow0.xyz, inNormal), dot(iRow1.xyz, inNormal), dot(iRow2.xyz, inNormal));
    if (iParams.z > 0.0 || iParams.w > 0.0) {
        mat3 r = mat3(frame.view);
        vec3 eye = -(transpose(r) * frame.view[3].xyz);
        world += frame.params.x > 0.5 ? normalize(transpose(r) * vec3(0.0, 0.0, 1.0)) * iParams.w : (eye - world) * iParams.z;
    }
    vec4 vp = frame.view * vec4(world, 1.0);
    vViewPos = vp.xyz;
    vNormal = mat3(frame.view) * n;
    vColor = iColor;
    vAnalyse = iParams.y;
    gl_Position = frame.viewProj * vec4(world, 1.0);
}
