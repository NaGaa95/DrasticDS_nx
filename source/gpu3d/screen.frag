// Puts the 3D, or a captured picture, between the 2D layers of a screen.
layout(location = 0) out vec4 out_color;

TEXTURE(0) uniform sampler2D scene_color;
TEXTURE(1) uniform sampler2D scene_attributes;
TEXTURE(2) uniform sampler2D scene_depth;
TEXTURE(3) uniform sampler2D base;
TEXTURE(4) uniform sampler2D layers;
TEXTURE(5) uniform sampler2DArray captured;
TEXTURE(6) uniform usampler2D picture;

CONSTANTS(1) uniform Pass {
  uint engine;   // 0 or 1
  uint output_;  // 0 a screen, 1 a capture of engine A's picture, 2 of the 3D alone
  uint base_layer; // the base picture is in layers
  uint blend;    // a capture's: bit 0 on, 1 with picture, from bit 4 with a captured one, from bit 8 EVA, from bit 16 EVB
  uint captures; // a byte for each bank: where its captured picture is
} pass;

vec4 captured_picture(uint bank, ivec2 at) {
  return texelFetch(captured, ivec3(at, int(pass.captures >> (bank * 8u) & 255u)), 0);
}

int picture_scale() { return int(constants.depth.w); }

bool is_edge(ivec2 at, ivec2 offset, float id, float z) {
  ivec2 other = clamp(at + offset, ivec2(0), ivec2(constants.size.xy) - 1);
  return abs(texelFetch(scene_attributes, other, 0).r - id) > 0.5 / 255.0 && z > texelFetch(scene_depth, other, 0).r;
}

vec4 scene_texel(ivec2 at) {
  return texelFetch(scene_color, clamp(at, ivec2(0), ivec2(constants.size.xy) - 1), 0);
}

// A clear pixel between two solid ones is a crack between polygons.
vec4 fill_crack(ivec2 at) {
  vec4 a = scene_texel(at - ivec2(1, 0)), b = scene_texel(at + ivec2(1, 0));
  if (min(a.a, b.a) < 1.0) {
    a = scene_texel(at - ivec2(0, 1));
    b = scene_texel(at + ivec2(0, 1));
  }
  return min(a.a, b.a) < 1.0 ? vec4(0.0) : (a + b) * 0.5;
}

// The 3D: colour and alpha from 0 to 1.
vec4 scene(ivec2 at) {
  vec4 color = texelFetch(scene_color, at, 0);
  if (color.a == 0.0 && picture_scale() > 1) return fill_crack(at);
  if ((DISP3DCNT & 0xa0u) == 0u) return color;
  vec4 attributes = texelFetch(scene_attributes, at, 0);
  float z = texelFetch(scene_depth, at, 0).r;
  if ((DISP3DCNT & 0x20u) != 0u && attributes.g > 0.5) {
    int far = max(picture_scale() / 2, 1);
    bool edge = false;
    for (int d = 1; d <= far && !edge; d += max(far - 1, 1))
      edge = is_edge(at, ivec2(d, 0), attributes.r, z) || is_edge(at, ivec2(-d, 0), attributes.r, z) ||
             is_edge(at, ivec2(0, d), attributes.r, z) || is_edge(at, ivec2(0, -d), attributes.r, z);
    if (edge) color = vec4(vec3(constants.edge[uint(attributes.r * 255.0 + 0.5) >> 3 & 7u].rgb) / 63.0, 1.0);
  }
  if ((DISP3DCNT & 0x80u) != 0u && attributes.b > 0.5) {
    float depth = constants.depth.x > 0.0 ? constants.depth.x / max(z, 1e-9) : (1.0 - z) * 16777216.0;
    float place = clamp((min(depth, 16777215.0) / 512.0 - constants.depth.y) / constants.depth.z, 0.0, 32.0);
    // (the density is interpolated between the table's entries, the first one's lies at 1)
    float step_ = clamp(place - 1.0, 0.0, 31.0);
    int from = int(step_), to = min(from + 1, 31);
    float density = mix(float(constants.fog[from >> 2][from & 3]), float(constants.fog[to >> 2][to & 3]), fract(step_));
    if (density >= 127.0) density = 128.0;
    density /= 128.0;
    vec4 fogged = vec4(vec3(constants.fog_color.rgb) / 63.0, float(constants.fog_color.a) / 31.0);
    color.a = mix(color.a, fogged.a, density);
    if ((DISP3DCNT & 0x40u) == 0u) color.rgb = mix(color.rgb, fogged.rgb, density);
  }
  return color;
}

vec3 layer(int index, ivec2 at) { return texelFetch(layers, at + ivec2(0, index * 192), 0).rgb; }

void main() {
  ivec2 at = ivec2(FRAGMENT_POSITION);
  int scale = picture_scale();
  // (the compiler's integer division is not exact)
  ivec2 ds = ivec2(FRAGMENT_POSITION / float(scale));
  uint line = constants.lines[(pass.output_ == 1u ? 2 : int(pass.engine)) * 48 + (ds.y >> 2)][ds.y & 3];
  vec4 result;
  if (pass.output_ == 2u) {
    vec4 c = scene(at);
    result = vec4(c.rgb, c.a > 0.0 ? 1.0 : 0.0);
  } else {
    vec3 behind = pass.base_layer != 0u && (line & 1u) != 0u ? layer(0, ds) : texelFetch(base, ds, 0).rgb;
    vec3 color = behind;
    if ((line & 16384u) != 0u) {
      color = captured_picture(line >> 5 & 3u, at).rgb;
    } else if ((line & 1u) != 0u) {
      vec4 front;
      float level = 33.0;
      if ((line & 16u) != 0u) {
        front = captured_picture(line >> 5 & 3u, at);
        level = 32.0;
      } else {
        ivec2 from = at;
        from.x += constants.scroll[ds.y >> 2][ds.y & 3] * scale;
        front = from.x >= 0 && from.x < int(constants.size.x) ? scene(from) : vec4(0.0);
      }
      if (front.a > 0.0) {
        vec3 grey = layer(2, ds);
        if ((line & 2u) != 0u) {
          bool shown = (uint(grey.g * 255.0 + 0.5) >> 2 & 1u) != 0u;
          // (the core's 6 bits a colour end at 252)
          front.rgb *= 252.0 / 255.0;
          if (shown) color = (line & 4u) != 0u ? front.rgb : mix(behind, front.rgb, front.a);
        } else {
          vec3 black = layer(1, ds);
          vec3 shown = min(black + (grey - black) * (63.0 / level) * front.rgb, vec3(1.0));
          bool blends = (line & 4u) == 0u;
          if ((line & 8u) != 0u) blends = dot(layer(3, ds), vec3(1.0)) > 0.0 || dot(behind, vec3(1.0)) == 0.0;
          color = blends ? mix(behind, shown, front.a) : shown;
        }
      }
    }
    uint bright = line >> 8 & 31u;
    if (pass.output_ == 0u && (line & 1u) != 0u && bright != 0u) {
      if ((line & 8192u) != 0u) color -= color * float(bright) / 16.0;
      else color += (1.0 - color) * float(bright) / 16.0;
    }
    result = vec4(clamp(color, 0.0, 1.0), 1.0);
  }
  if ((pass.blend & 1u) != 0u) {
    vec4 other;
    if ((pass.blend & 2u) != 0u) {
      uint value = texelFetch(picture, ds, 0).x;
      uvec3 c = uvec3(value, value >> 5, value >> 10) & 31u;
      other = vec4(vec3(c) / 31.0, float(value >> 15));
    } else {
      other = texelFetch(captured, ivec3(at, int(pass.blend >> 4 & 15u)), 0);
    }
    float eva = float(pass.blend >> 8 & 31u) / 16.0, evb = float(pass.blend >> 16 & 31u) / 16.0;
    result = vec4(min(result.rgb * result.a * eva + other.rgb * other.a * evb, vec3(1.0)), max(result.a, other.a));
  }
  out_color = result;
}
