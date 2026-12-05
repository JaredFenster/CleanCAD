#version 440
// Retained body-local geometry: movement only changes uniforms.
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec3 inNormal;
layout(std140, binding = 1) uniform Image {
    mat4 viewProj;
    mat4 view;
    mat4 model;
    vec4 style;  // roughness, metallic, lit, repeat
    vec4 params; // opacity, orthographic, depth bias, unused
} image;
layout(location = 0) centroid out vec3 vUvOpacity;
layout(location = 1) centroid out vec3 vNormal;
layout(location = 2) centroid out vec3 vViewPos;
layout(location = 3) out vec4 vStyle;
void main()
{
    vec4 world = image.model * vec4(inPos, 1.0);
    vUvOpacity = vec3(inUv, image.params.x);
    vNormal = mat3(image.view) * mat3(image.model) * inNormal;
    vViewPos = (image.view * world).xyz;
    // Orthographic rays remain parallel even when close-up zoom puts geometry
    // behind the nominal eye. Retaining its depth flipped the lighting there.
    if (image.params.y > 0.5) vViewPos = vec3(0.0, 0.0, -1.0);
    vStyle = image.style;
    gl_Position = image.viewProj * world;
    gl_Position.z -= image.params.z * gl_Position.w;
}
