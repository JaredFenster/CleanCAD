#version 440
// Reference geometry (sketches, origin, construction): positions already in clip space.
layout(location = 0) in vec4 inPos;
layout(location = 1) in vec4 inColor;
layout(location = 0) out vec4 vColor;

void main()
{
    vColor = inColor;
    gl_Position = inPos;
}
