#version 440

// Turns an RGBA frame into NV12 (BT.709, limited range) in a one-byte-per-pixel target that is as wide as the
// frame and half again as tall: the luma plane in the top `size.y` rows, then the chroma rows, each holding Cb and
// Cr in turn for every pair of pixels. Read back, the target's bytes are the NV12 frame exactly.
//
// Rows of the target are taken in the order they are stored, which is the order they read back in, on every
// backend. The frame's rows are stored bottom-up where the framebuffer's origin is at the bottom (`flip`).

layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    vec2 size;
    float flip;
};

layout(binding = 1) uniform sampler2D frame;

// Pixel (x, y) of the frame, counted from the top. Sampled at the texel's centre through a nearest sampler, which
// reads it exactly and works in every shading language version the scene graph targets.
vec3 rgb(float x, float y) {
    float row = flip > 0.5 ? size.y - 1.0 - y : y;
    return texture(frame, vec2(x + 0.5, row + 0.5) / size).rgb;
}

void main() {
    vec2 p = floor(gl_FragCoord.xy);
    const vec3 luma = vec3(0.2126, 0.7152, 0.0722);
    float value;
    if (p.y < size.y) {
        value = (16.0 + 219.0 * dot(rgb(p.x, p.y), luma)) / 255.0;
    } else {
        // Each chroma sample stands for the 2x2 block of pixels it covers.
        float x = floor(p.x * 0.5) * 2.0;
        float y = (p.y - size.y) * 2.0;
        vec3 c = (rgb(x, y) + rgb(x + 1.0, y) + rgb(x, y + 1.0) + rgb(x + 1.0, y + 1.0)) * 0.25;
        float l = dot(c, luma);
        float chroma = p.x == x ? (c.b - l) / 1.8556 : (c.r - l) / 1.5748;
        value = (128.0 + 224.0 * chroma) / 255.0;
    }
    fragColor = vec4(value, 0.0, 0.0, 1.0);
}
