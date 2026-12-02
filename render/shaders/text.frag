#version 440
// The atlas holds white glyph coverage; the colour is premultiplied.
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vColor;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D atlas;

void main()
{
    fragColor = vColor * texture(atlas, vUv).a;
}
