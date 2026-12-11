#version 440

// One triangle that covers the whole target; the fragment shader works from pixel positions alone.
layout(location = 0) in vec2 position;

void main() {
    gl_Position = vec4(position, 0.0, 1.0);
}
