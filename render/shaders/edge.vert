#version 440
// Edges as screen-space quads: every segment is 4 vertices (p0, p1, corner), so lines have a real
// width in pixels on every backend (GPU lines are 1 px on D3D12/Vulkan) and highlights can be
// thicker. Instanced like the faces.
layout(location = 0) in vec3 inP0;
layout(location = 1) in vec3 inP1;
layout(location = 2) in vec2 inCorner;   // x: 0 = at p0, 1 = at p1; y: -1 / +1 side
layout(location = 3) in vec4 iRow0;
layout(location = 4) in vec4 iRow1;
layout(location = 5) in vec4 iRow2;
layout(location = 6) in vec4 iColor;
layout(location = 7) in vec4 iParams;    // x: width in pixels; y: depth bias towards the eye (NDC); z, w: lifted
                                         // towards the eye (a highlight's band over faces seen edge-on): z a fraction of
                                         // the way (perspective), w a distance (orthographic)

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

layout(location = 0) out vec4 vColor;
layout(location = 1) out float vAcross;   // pixels from the line's middle, across it
layout(location = 2) out float vHalf;     // its half width in pixels

vec3 xform(vec3 p)
{
    vec4 q = vec4(p, 1.0);
    vec3 w = vec3(dot(iRow0, q), dot(iRow1, q), dot(iRow2, q));
    if (iParams.z > 0.0 || iParams.w > 0.0) {
        mat3 r = mat3(frame.view);
        vec3 eye = -(transpose(r) * frame.view[3].xyz);
        w += frame.params.x > 0.5 ? normalize(transpose(r) * vec3(0.0, 0.0, 1.0)) * iParams.w : (eye - w) * iParams.z;
    }
    return w;
}

void main()
{
    vec4 c0 = frame.viewProj * vec4(xform(inP0), 1.0);
    vec4 c1 = frame.viewProj * vec4(xform(inP1), 1.0);
    const float eps = 1e-5;
    if (c0.w < eps && c1.w < eps) {   // entirely behind the camera
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        vColor = vec4(0.0);
        vAcross = 0.0;
        vHalf = 0.0;
        return;
    }
    // Clip to just in front of the eye so the projection stays finite.
    if (c0.w < eps) c0 = mix(c0, c1, (eps - c0.w) / (c1.w - c0.w));
    if (c1.w < eps) c1 = mix(c1, c0, (eps - c1.w) / (c0.w - c1.w));

    vec2 half_vp = 0.5 * frame.params.zw;
    vec2 s0 = c0.xy / c0.w * half_vp;
    vec2 s1 = c1.xy / c1.w * half_vp;
    vec2 d = s1 - s0;
    float len = length(d);
    vec2 dir = len > 1e-6 ? d / len : vec2(1.0, 0.0);
    vec2 nrm = vec2(-dir.y, dir.x);
    float halfWidth = 0.5 * iParams.x;

    bool atEnd = inCorner.x > 0.5;
    vec4 c = atEnd ? c1 : c0;
    // Sideways by half the width; lengthways by half the width too, so joins close up.
    // A pixel wider each side than the line: edge.frag fades it out there (anti-aliased, as
    // MSAA isn't always there: a thin slanting line otherwise came out as dots).
    vec2 offsetPx = nrm * inCorner.y * (halfWidth + 1.0) + dir * (atEnd ? halfWidth : -halfWidth);
    vAcross = inCorner.y * (halfWidth + 1.0);
    vHalf = halfWidth;
    c.xy += offsetPx / half_vp * c.w;
    c.z -= iParams.y * c.w;
    gl_Position = c;
    vColor = iColor;
}
