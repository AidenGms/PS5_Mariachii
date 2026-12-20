#version 450
layout(binding = 0) uniform sampler2D rendered;
layout(location = 0) in vec3 uv;
layout(location = 0) out vec4 color;
void main() {
    color = texture(rendered, uv.xy);
}
