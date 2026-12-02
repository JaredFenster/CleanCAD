#version 440
// 2D overlays (the selection box): positions already in normalised device coordinates.
layout(location = 0) in vec2 inPos;
layout(location = 1) in vec4 inColor;
layout(location = 0) out vec4 vColor;

void main()
{
    vColor = inColor;
    gl_Position = vec4(inPos, 0.0, 1.0);
}
