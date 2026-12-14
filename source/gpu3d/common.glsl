// The same as Gpu3dConstants.
CONSTANTS(0) uniform Constants {
  vec4 size;
  vec4 depth;
  uvec4 flags;
  uvec4 fog_color;
  uvec4 toon[32];
  uvec4 edge[8];
  uvec4 fog[8];
  uvec4 lines[144];
  ivec4 scroll[48];
} constants;

#define DISP3DCNT constants.flags.x
