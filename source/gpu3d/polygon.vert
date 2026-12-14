layout(location = 0) in vec4 in_position;
layout(location = 1) in uint in_color;
layout(location = 2) in ivec2 in_texel;
layout(location = 3) in uint in_texture;
layout(location = 4) in uint in_attributes;

layout(location = 0) out vec3 color;
layout(location = 1) out vec2 texel;
layout(location = 2) flat out uint alpha;
layout(location = 3) flat out uint texture_parameters;
layout(location = 4) flat out uint attributes;

void main() {
  color = vec3(in_color & 63u, in_color >> 8 & 63u, in_color >> 16 & 63u);
  alpha = in_color >> 24;
  texel = vec2(in_texel) / 16.0;
  texture_parameters = in_texture;
  attributes = in_attributes;
  gl_Position = CLIP(in_position);
}
