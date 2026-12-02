#version 440
// Silhouettes, culled by cluster: one instance per cluster that may hold part of an outline
// (picked on the CPU from its normal cone), up to 8 candidates of six vertices each. Candidates
// are read from a float texture, three texels each (p0, p1, and the normals of the two
// triangles), 4096 texels a row; each is drawn, as a screen-space quad like the B-rep edges, only
// where one triangle faces the camera and the other faces away.
layout(location = 0) in uvec2 inCluster;   // first candidate, count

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

layout(std140, binding = 1) uniform Object {
    vec4 row0;        // rigid transform, rows of a 3x4 matrix
    vec4 row1;
    vec4 row2;
    vec4 color;
    vec4 params;      // x: width in pixels
} obj;

layout(binding = 2) uniform sampler2D candidates;

vec4 texel(uint t) { return texelFetch(candidates, ivec2(int(t & 4095u), int(t >> 12u)), 0); }

layout(location = 0) out vec4 vColor;
layout(location = 1) out float vAcross;   // pixels from the line's middle, across it
layout(location = 2) out float vHalf;     // its half width in pixels

vec3 xform(vec3 p) { vec4 q = vec4(p, 1.0); return vec3(dot(obj.row0, q), dot(obj.row1, q), dot(obj.row2, q)); }
vec3 rotate(vec3 n) { return vec3(dot(obj.row0.xyz, n), dot(obj.row1.xyz, n), dot(obj.row2.xyz, n)); }

void main()
{
    const uint k = uint(gl_VertexIndex) / 6u;
    if (k >= inCluster.y) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        vColor = vec4(0.0);
        vAcross = 0.0;
        vHalf = 0.0;
        return;
    }
    const uint t = (inCluster.x + k) * 3u;
    vec4 ta = texel(t), tb = texel(t + 1u), tc = texel(t + 2u);
    vec3 inP0 = ta.xyz;
    vec3 inP1 = vec3(ta.w, tb.xy);
    vec3 inN0 = vec3(tb.zw, tc.x);
    vec3 inN1 = tc.yzw;

    // Corner of the quad (two triangles) from the vertex index: (end, side).
    const vec2 corners[6] = vec2[6](vec2(0, -1), vec2(0, 1), vec2(1, -1), vec2(1, -1), vec2(0, 1), vec2(1, 1));
    vec2 corner = corners[uint(gl_VertexIndex) % 6u];

    vec3 w0 = xform(inP0), w1 = xform(inP1);
    vec3 v0 = (frame.view * vec4(w0, 1.0)).xyz;
    vec3 v1 = (frame.view * vec4(w1, 1.0)).xyz;
    vec3 toEye = frame.params.x > 0.5 ? vec3(0.0, 0.0, 1.0) : -normalize(0.5 * (v0 + v1));
    float f0 = dot(mat3(frame.view) * rotate(inN0), toEye);
    float f1 = dot(mat3(frame.view) * rotate(inN1), toEye);
    if (f0 * f1 > 0.0) {   // both triangles face the same way: not a silhouette
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        vColor = vec4(0.0);
        vAcross = 0.0;
        vHalf = 0.0;
        return;
    }

    vec4 c0 = frame.viewProj * vec4(w0, 1.0);
    vec4 c1 = frame.viewProj * vec4(w1, 1.0);
    const float eps = 1e-5;
    if (c0.w < eps && c1.w < eps) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        vColor = vec4(0.0);
        vAcross = 0.0;
        vHalf = 0.0;
        return;
    }
    if (c0.w < eps) c0 = mix(c0, c1, (eps - c0.w) / (c1.w - c0.w));
    if (c1.w < eps) c1 = mix(c1, c0, (eps - c1.w) / (c0.w - c1.w));

    vec2 half_vp = 0.5 * frame.params.zw;
    vec2 s0 = c0.xy / c0.w * half_vp;
    vec2 s1 = c1.xy / c1.w * half_vp;
    vec2 d = s1 - s0;
    float len = length(d);
    vec2 dir = len > 1e-6 ? d / len : vec2(1.0, 0.0);
    vec2 nrm = vec2(-dir.y, dir.x);
    float halfWidth = 0.5 * obj.params.x;
    bool atEnd = corner.x > 0.5;
    vec4 c = atEnd ? c1 : c0;
    // A pixel wider each side than the line: edge.frag fades it out there (anti-aliased, as
    // MSAA isn't always there: a thin slanting line otherwise came out as dots).
    vec2 offsetPx = nrm * corner.y * (halfWidth + 1.0) + dir * (atEnd ? halfWidth : -halfWidth);
    vAcross = corner.y * (halfWidth + 1.0);
    vHalf = halfWidth;
    c.xy += offsetPx / half_vp * c.w;
    gl_Position = c;
    vColor = obj.color;
}
