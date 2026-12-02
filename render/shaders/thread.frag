#version 440
// A plain cylinder drawn as threaded, as Fusion's cosmetic threads are: nothing moves, the surface only shades as if it did. Worked out per pixel from
// where on the helix it is, so it can't depend on the mesh, and lit the way mesh.frag lights everything with the normal an ISO profile would have there.
layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec3 vViewPos;
layout(location = 2) in vec4 vColor;
layout(location = 3) in vec3 vLocal;
layout(location = 4) in vec3 vAxisView;
layout(location = 5) flat in vec4 vAxisAt;
layout(location = 6) flat in vec4 vAxisDir;
layout(location = 7) flat in vec4 vRange;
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

const float TWO_PI = 6.28318530718;

// As mesh.frag's.
vec3 shade(vec3 n, vec3 v, vec3 color)
{
    vec3 keyDir = normalize(v + vec3(-0.35, 0.45, 0.0));
    float key = max(dot(n, keyDir), 0.0);
    float fill = 0.5 + 0.5 * n.y;
    vec3 h = normalize(keyDir + v);
    float spec = pow(max(dot(n, h), 0.0), 48.0) * 0.35;
    float rim = pow(1.0 - max(dot(n, v), 0.0), 3.0) * 0.12;
    return color * (0.18 + 0.62 * key + 0.22 * fill) + vec3(spec + rim);
}

void main()
{
    vec3 n = normalize(vNormal);
    vec3 v = frame.params.x > 0.5 ? vec3(0.0, 0.0, 1.0) : normalize(-vViewPos);
    if (dot(n, v) < 0.0)
        n = -n;

    vec3 rel = vLocal - vAxisAt.xyz;
    vec3 d = vAxisDir.xyz;
    float along = dot(rel, d);
    vec3 c = shade(n, v, vColor.rgb);
    if (along >= vRange.x && along <= vRange.y) {
        vec3 x = normalize(cross(d, abs(d.x) < 0.9 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0)));
        vec3 y = cross(d, x);
        float phase = along / vAxisAt.w - vAxisDir.w * atan(dot(rel, y), dot(rel, x)) / TWO_PI;
        // Turns per pixel; the jump where atan wraps is an integer, which fract takes out.
        float w = min(fwidth(phase), fwidth(fract(phase + 0.5)));
        // How much of it can show: none once the turns are too fine for pixels to hold them.
        float amount = 1.0 - smoothstep(0.16, 0.42, w);

        // ISO 68-1 about a crest at 0: its flat, a 60 degree flank, the root's flat. A hole's crest is the wider.
        bool hole = vRange.z > 0.5;
        float crest = hole ? 0.125 : 0.0625;
        float rootAt = hole ? 0.4375 : 0.375;
        vec3 axis = normalize(vAxisView);
        vec3 lit = vec3(0.0);
        float height = 0.0;
        const int taps = 4;
        for (int k = 0; k < taps; ++k) {
            float f = fract(phase + (float(k) - 1.5) / float(taps) * max(w, 0.02));
            float t = min(f, 1.0 - f);    // 0 at the crest, 0.5 at the root
            float flank = smoothstep(crest - 0.02, crest + 0.02, t) * (1.0 - smoothstep(rootAt - 0.02, rootAt + 0.02, t));
            float sense = f < 0.5 ? -1.0 : 1.0;   // the surface falls going one way from a crest and rises coming back
            float slope = sense * flank * 1.25;   // (a little under a true 60 degree flank's 1.73, which reads as black and white)
            vec3 bent = normalize(n - axis * slope * amount);
            if (dot(bent, v) < 0.02)
                bent = normalize(bent + v * (0.02 - dot(bent, v)));
            lit += shade(bent, v, vColor.rgb);
            height += 1.0 - clamp((t - crest) / (rootAt - crest), 0.0, 1.0);
        }
        lit /= float(taps);
        height /= float(taps);
        // The grooves sit in their own shade; seen from far off that's all that's left, a slightly darker band.
        c = lit * mix(0.88, mix(0.78, 1.0, height), amount);
    }
    fragColor = vec4(c, 1.0);
}
