#version 440

// One rounded rectangle per quad: `local` is the offset from its centre and its half size, `shape` holds the
// corner radius, glow reach, rim strength and glow strength.
layout(location = 0) in vec4 vertex;
layout(location = 1) in vec4 local;
layout(location = 2) in vec4 color;
layout(location = 3) in vec4 shape;

layout(location = 0) out vec4 vLocal;
layout(location = 1) out vec4 vColor;
layout(location = 2) out vec4 vShape;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
};

void main() {
    vLocal = local;
    vColor = color;
    vShape = shape;
    gl_Position = qt_Matrix * vec4(vertex.xy, 0.0, 1.0);
}
