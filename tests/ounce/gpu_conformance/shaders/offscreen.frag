#version 450
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

void main() {
    if (v_uv.x < 0.5) {
        out_color = vec4(30.0 / 255.0, 70.0 / 255.0, 235.0 / 255.0, 1.0);
    } else {
        out_color = vec4(30.0 / 255.0, 70.0 / 255.0, 30.0 / 255.0, 1.0);
    }
}
