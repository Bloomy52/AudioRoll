#version 440

layout(location = 0) in vec4 vLocal;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec4 vShape;

layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
};

float roundedBox(vec2 p, vec2 extent, float radius) {
    vec2 q = abs(p) - extent + radius;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
}

void main() {
    float radius = min(vShape.x, min(vLocal.z, vLocal.w));
    float d = roundedBox(vLocal.xy, vLocal.zw, radius);
    float aa = max(fwidth(d), 1e-3);
    float fill = clamp(0.5 - d / aa, 0.0, 1.0);
    // Colours are premultiplied: lifting rgb toward alpha lightens toward white.
    float rim = vShape.z * fill * clamp(1.0 + d / 1.6, 0.0, 1.0);
    vec4 body = vColor * fill;
    body.rgb += (vColor.a - vColor.rgb) * rim * fill;
    float glow = 0.0;
    if (vShape.y > 0.0) {
        float t = clamp(1.0 - max(d, 0.0) / vShape.y, 0.0, 1.0);
        glow = vShape.w * t * t * (1.0 - fill);
    }
    fragColor = (body + vColor * glow) * qt_Opacity;
}
