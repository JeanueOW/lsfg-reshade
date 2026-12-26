#version 450
layout(push_constant) uniform Data { uint loops; };
layout(location = 0) out vec4 color;
void main() {
    vec4 v = gl_FragCoord.xyxy * 0.001;
    for (uint i = 0; i < loops; ++i) v = sin(v * 1.37 + v.yzwx) + 0.1;
    color = v;
}
