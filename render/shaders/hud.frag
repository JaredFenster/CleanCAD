#version 440
// HUD images (the ViewCube): premultiplied colour, scaled by the vertex colour (opacity).
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vColor;
layout(location = 0) out vec4 fragColor;
layout(binding = 0) uniform sampler2D img;

void main()
{
    fragColor = texture(img, vUv) * vColor;
}
