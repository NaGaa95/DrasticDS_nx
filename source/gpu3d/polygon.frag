// SOLID: only the pixels that don't blend. Otherwise the ones that do.
layout(location = 0) in vec3 color;
layout(location = 1) in vec2 texel;
layout(location = 2) flat in uint alpha;
layout(location = 3) flat in uint texture_parameters;
layout(location = 4) flat in uint attributes;

layout(location = 0) out vec4 out_color;
layout(location = 1) out vec4 out_attributes;

TEXTURE(0) uniform usampler2D texture_memory;
TEXTURE(1) uniform usampler2D palette_memory;

uint texture_word(uint at) {
  return texelFetch(texture_memory, ivec2(at >> 2 & 511u, at >> 11 & 255u), 0).x;
}

uint texture_byte(uint at) { return texture_word(at) >> ((at & 3u) * 8u) & 255u; }

uint texture_short(uint at) { return texture_word(at) >> ((at & 2u) * 8u) & 65535u; }

vec3 rgb6(uint value) {
  uvec3 c = uvec3(value, value >> 5, value >> 10) & 31u;
  return vec3(c * 2u + min(c, uvec3(1u)));
}

vec3 palette_color(uint at) {
  uint word = texelFetch(palette_memory, ivec2(at >> 2 & 511u, min(at >> 11, 47u)), 0).x;
  return rgb6(word >> ((at & 2u) * 8u));
}

int wrap(int at, int size, bool repeated, bool flipped) {
  if (!repeated) return clamp(at, 0, size - 1);
  if (flipped && (at & size) != 0) at = ~at;
  return at & size - 1;
}

vec4 compressed_texel(uint base, uvec2 at, uint width, uint palette) {
  uint block = base + ((at.y >> 2) * (width >> 2) + (at.x >> 2)) * 4u;
  uint index = texture_word(block) >> ((at.y & 3u) * 8u + (at.x & 3u) * 2u) & 3u;
  uint extra = texture_short(0x20000u + (block & 0x1ffffu) / 2u + (block >= 0x40000u ? 0x10000u : 0u));
  uint from = palette + (extra & 0x3fffu) * 4u;
  uint mode = extra >> 14;
  if (index == 3u && mode < 2u) return vec4(0.0);
  if (index < 2u || mode == 2u) return vec4(palette_color(from + index * 2u), 31.0);
  vec3 a = palette_color(from), b = palette_color(from + 2u);
  if (mode == 0u) return vec4(palette_color(from + 4u), 31.0);
  if (mode == 1u) return vec4(floor((a + b) * 0.5), 31.0);
  return vec4(floor(index == 2u ? (a * 5.0 + b * 3.0) / 8.0 : (a * 3.0 + b * 5.0) / 8.0), 31.0);
}

// Red, green and blue from 0 to 63, alpha from 0 to 31.
vec4 sample_texture(uint format) {
  uint p = texture_parameters;
  ivec2 size = ivec2(8 << int(p >> 20 & 7u), 8 << int(p >> 23 & 7u));
  ivec2 at = ivec2(floor(texel));
  at.x = wrap(at.x, size.x, (p >> 16 & 1u) != 0u, (p >> 18 & 1u) != 0u);
  at.y = wrap(at.y, size.y, (p >> 17 & 1u) != 0u, (p >> 19 & 1u) != 0u);
  uint base = (p & 65535u) * 8u;
  uint offset = uint(at.y * size.x + at.x);
  uint palette = (attributes & 8191u) * (format == 2u ? 8u : 16u);
  uint index;
  switch (format) {
  case 1u:
    index = texture_byte(base + offset);
    return vec4(palette_color(palette + (index & 31u) * 2u), float((index >> 5) * 4u + (index >> 6)));
  case 2u:
    index = texture_byte(base + offset / 4u) >> ((offset & 3u) * 2u) & 3u;
    break;
  case 3u:
    index = texture_byte(base + offset / 2u) >> ((offset & 1u) * 4u) & 15u;
    break;
  case 4u:
    index = texture_byte(base + offset);
    break;
  case 5u:
    return compressed_texel(base, uvec2(at), uint(size.x), palette);
  case 6u:
    index = texture_byte(base + offset);
    return vec4(palette_color(palette + (index & 7u) * 2u), float(index >> 3));
  default:
    index = texture_short(base + offset * 2u);
    return vec4(rgb6(index), index >= 32768u ? 31.0 : 0.0);
  }
  bool clear = index == 0u && (p >> 29 & 1u) != 0u;
  return vec4(palette_color(palette + index * 2u), clear ? 0.0 : 31.0);
}

void main() {
  uint mode = attributes >> 16 & 3u;
  uint format = (DISP3DCNT & 1u) != 0u ? texture_parameters >> 26 & 7u : 0u;
  vec3 shade = clamp(color, 0.0, 63.0);
  vec3 highlight = vec3(0.0);
  if (mode == 2u) {
    vec3 tone = vec3(constants.toon[min(uint(shade.r) >> 1, 31u)].rgb);
    if ((DISP3DCNT & 2u) != 0u) {
      shade = shade.rrr;
      highlight = tone;
    } else {
      shade = tone;
    }
  }
  vec4 result = vec4(shade, float(alpha));
  if (format != 0u) {
    vec4 t = sample_texture(format);
    if (mode == 1u) {
      result.rgb = t.a >= 31.0 ? t.rgb : (t.rgb * t.a + shade * (31.0 - t.a)) / 32.0;
      if (t.a == 0.0) result.rgb = shade;
    } else {
      result.rgb = ((t.rgb + 1.0) * (shade + 1.0) - 1.0) / 64.0;
      result.a = floor(((t.a + 1.0) * (result.a + 1.0) - 1.0) / 32.0);
    }
  }
  result.rgb = min(result.rgb + highlight, 63.0);
  if (result.a <= float(constants.flags.y)) discard;
#ifdef SOLID
  if (result.a < 31.0) discard;
  out_attributes = vec4(float(attributes >> 24) / 255.0, 1.0, float(attributes >> 18 & 1u), 1.0);
#else
  bool partly_solid = alpha == 31u && (format == 1u || format == 6u) && mode != 1u;
  if (partly_solid && result.a >= 31.0) discard;
  if ((DISP3DCNT & 8u) == 0u) result.a = 31.0;
  out_attributes = vec4(1.0, 1.0, float(attributes >> 18 & 1u), 1.0);
#endif
  out_color = vec4(result.rgb / 63.0, result.a / 31.0);
}
