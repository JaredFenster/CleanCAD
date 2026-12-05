#version 440
// Premultiplied colour, scaled by the opacity. Past the picture's edge (a decal on triangles bigger than it): nothing.
layout(location = 0) centroid in vec3 vUvOpacity;
layout(location = 1) centroid in vec3 vNormal;
layout(location = 2) centroid in vec3 vViewPos;
layout(location = 3) in vec4 vStyle;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D img;

void main()
{
    vec2 uv = vUvOpacity.xy;
    // Let the repeat sampler wrap. fract() broke the derivatives at every tile
    // seam, and an unmipmapped image shimmered when many texels covered a pixel.
    if (vStyle.w < 0.5 && (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0))
        discard;
    vec4 texel = texture(img, uv);
    if (texel.a < 0.001) discard;
    vec3 color = texel.rgb / texel.a;
    if (vStyle.z > 0.5) {
        vec3 n = normalize(vNormal), v = normalize(-vViewPos);
        if (dot(n, v) < 0.0) n = -n;
        float rough = clamp(vStyle.x, 0.03, 1.0), metal = clamp(vStyle.y, 0.0, 1.0);
        vec3 nx = dFdx(n), ny = dFdy(n);
        rough = sqrt(min(1.0, rough * rough + 0.5 * max(dot(nx, nx), dot(ny, ny))));
        vec3 light = normalize(v + vec3(-0.35, 0.45, 0.0));
        float key = max(dot(n, light), 0.0), sky = 0.5 + 0.5 * n.y;
        float spec = pow(max(dot(n, normalize(light + v)), 0.0), mix(512.0, 3.0, rough * rough));
        vec3 reflection = reflect(-v, n);
        // An analytic studio environment gives polished metal broad reflected
        // softboxes as well as the direct highlight; no scene ray tracing.
        float band = exp(-pow((reflection.y - 0.35) / mix(.10, .65, rough), 2.0));
        float side = exp(-pow((reflection.x + .60) / mix(.07, .60, rough), 2.0));
        vec3 environment = vec3(.32 + .50 * sky + .90 * band + .50 * side);
        vec3 f0 = mix(vec3(.04), color, metal);
        // Rough finishes do not reflect a sharp white studio rim at grazing
        // angles. Filter Fresnel by roughness, just as the specular lobe is.
        vec3 fresnel = f0 + (max(vec3(1.0 - rough), f0) - f0) * pow(1.0 - max(dot(n, v), 0.0), 5.0);
        color = color * (1.0 - metal) * (.18 + .62 * key + .22 * sky)
              + fresnel * environment * (1.0 - .65 * rough) + f0 * spec * (1.0 - .5 * rough);
    }
    float alpha = texel.a * vUvOpacity.z;
    fragColor = vec4(color * alpha, alpha);
}
