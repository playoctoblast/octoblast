#version 450
// 3.7 Y-PS4GPU probe check shader (not from the app): three textures, so the converter's extended-user-data path (textures 1
// and 2: T# and S# loaded through the s[2:3] pointer Piglet fills) is tested before the filters that need it (xBRZ pass 2/3,
// HQx pass 1/2: two or three textures). Output = (red of texture 0, green of texture 1, blue of texture 2) x vertex colour,
// sampled (T# + S#) for textures 0 and 1 and fetched (T# only) for texture 2.
layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_texCoord;
layout(set = 0, binding = 0) uniform sampler2D u_tex0;
layout(set = 0, binding = 1) uniform sampler2D u_tex1;
layout(set = 0, binding = 2) uniform sampler2D u_tex2;
layout(location = 0) out vec4 frag;
void main() {
    float r = texture(u_tex0, v_texCoord).r;
    float g = texture(u_tex1, v_texCoord).g;
    float b = texelFetch(u_tex2, ivec2(v_texCoord * vec2(64.0, 16.0)), 0).b;
    frag = vec4(r, g, b, 1.0) * v_color;
}
