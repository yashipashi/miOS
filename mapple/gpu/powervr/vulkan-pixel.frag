#version 450
layout(location = 0) out vec4 color;
void main()
{
    uvec2 p = uvec2(gl_FragCoord.xy);
    color = vec4(p.x & 1u, p.y & 1u, (p.x ^ p.y) & 1u, 1);
}
