#version 450
layout(set = 0, binding = 0) uniform sampler2D image;
layout(location = 0) in vec2 uv;
layout(location = 1) in vec4 color;
layout(location = 2) flat in vec4 bounds;
layout(location = 0) out vec4 frag;
void main() {
    vec4 pixel = texture(image, clamp(uv, bounds.xy, bounds.zw));
    frag = vec4(pixel.rgb * color.rgb * color.a, pixel.a * color.a);
}
