#version 440
layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec3 vViewPos;
layout(location = 2) in vec4 vColor;
layout(location = 3) in float vAnalyse;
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

vec3 heat(float t)
{
    t = clamp(t, 0.0, 1.0);
    return t < 0.5 ? mix(vec3(0.15, 0.35, 0.85), vec3(0.2, 0.8, 0.35), t * 2.0)
                   : mix(vec3(0.2, 0.8, 0.35), vec3(0.9, 0.2, 0.15), (t - 0.5) * 2.0);
}

// Soft rectangular lights reflected by curved faces. The argument is the
// distance across the light in units of its half-width.
float softbox(float x)
{
    return 1.0 - smoothstep(0.15, 1.0, abs(x));
}

void main()
{
    // Occluded tool previews use one flat wash, independent of surface orientation.
    if (vAnalyse < -0.5 && vAnalyse > -1.5) {
        fragColor = vec4(vColor.rgb * vColor.a, vColor.a);
        return;
    }
    vec3 raw = normalize(vNormal);
    vec3 n = raw;
    vec3 v = frame.params.x > 0.5 ? vec3(0.0, 0.0, 1.0) : normalize(-vViewPos);
    if (dot(n, v) < 0.0)
        n = -n;  // back faces of open shells still shade sensibly

    float facing = clamp(dot(n, v), 0.0, 1.0);

    // Keep the operation hue on faces turned away from the key. A brighter,
    // denser rim describes round tools even in the shaded view without edges.
    if (vAnalyse < -1.5) {
        vec3 reflection = reflect(-v, n);
        float strip = softbox((reflection.x + 0.67) / 0.36);
        float grazing = (1.0 - facing) * (1.0 - facing);
        float sky = 0.5 + 0.5 * n.y;
        float sheen = 0.14 * strip + 0.23 * grazing;
        vec3 tint = mix(vColor.rgb * (0.91 + 0.09 * sky), vec3(1.0), sheen);
        float alpha = min(1.0, vColor.a + 0.17 * grazing + 0.08 * sky);
        fragColor = vec4(tint * alpha, alpha);
        return;
    }

    vec3 keyDir = normalize(v + vec3(-0.35, 0.45, 0.0));
    float key = max(dot(n, keyDir), 0.0);
    float fill = 0.5 + 0.5 * n.y;  // view-space up = sky
    // Matte base coat. Broad diffuse light describes fillets without reflected studio
    // strips. Materials with a specified finish are shaded separately in image.frag.
    float diffuse = 0.40 + 0.40 * key + 0.19 * fill + 0.08 * facing;
    vec3 c = vColor.rgb * min(diffuse, 1.0);

    int mode = int(frame.analysis.x + 0.5);
    if (mode > 0 && vAnalyse > 0.5) {
        vec3 base = vColor.rgb;
        // How sharply the surface turns, from how fast its normal changes against its position (1 / mm).
        float bend = length(fwidth(raw)) / max(length(fwidth(vViewPos)), 1e-6);
        if (mode == 1) {
            // Zebra: stripes of a striped room reflected, so their kinks show where surfaces don't flow.
            vec3 r = reflect(-v, n);
            float s = sin(asin(clamp(r.y, -1.0, 1.0)) * frame.analysis.y);
            float w = max(fwidth(s), 1e-4);
            float stripe = smoothstep(-w, w, s);
            c = mix(vec3(0.06), vec3(0.96), stripe);
        } else {
            float along = dot(raw, frame.analysisDir.xyz);
            if (mode == 2) {
                // Draft: green leaves along the pull, red against it, amber within the angle of neither.
                float deg = degrees(asin(clamp(along, -1.0, 1.0)));
                float limit = frame.analysis.y;
                base = deg >= limit ? vec3(0.2, 0.75, 0.3) : deg <= -limit ? vec3(0.85, 0.22, 0.18) : vec3(0.95, 0.72, 0.15);
            } else if (mode == 3) {
                // Curvature: blue flat, through green, to red at the radius it's set to.
                base = heat(bend * frame.analysis.y);
            } else if (mode == 4) {
                // Accessibility: what a tool coming along the direction can reach.
                base = along > 1e-3 ? vec3(0.2, 0.75, 0.3) : vec3(0.85, 0.22, 0.18);
            } else if (mode == 5) {
                // Minimum radius: red where it's tighter than the one set.
                base = bend > 1.0 / max(frame.analysis.y, 1e-6) ? vec3(0.9, 0.2, 0.15) : vColor.rgb;
            }
            c = base * (0.35 + 0.5 * key + 0.2 * fill);
        }
    }
    fragColor = vec4(c * vColor.a, vColor.a);   // premultiplied
}
