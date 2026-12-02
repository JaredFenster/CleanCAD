#version 440
layout(location = 0) in vec4 vColor;
layout(location = 1) in float vAcross;
layout(location = 2) in float vHalf;
layout(location = 0) out vec4 fragColor;

void main()
{
    // How much of this pixel the line covers (its sides fade over a pixel).
    float cover = clamp(vHalf + 0.5 - abs(vAcross), 0.0, 1.0);
    if (cover < 0.01)
        discard;
    float a = vColor.a * cover;
    fragColor = vec4(vColor.rgb * a, a);   // premultiplied
}
