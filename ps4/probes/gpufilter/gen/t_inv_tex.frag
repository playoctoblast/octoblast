#version 450
// 3.7 Y-PSBC probe shader 2: samples the game texture and inverts its colours (alpha forced to 1).
// Binding 0 = combined image sampler (opengnm-psbc descriptor table: T# at byte 0, S# at byte 32); psbc_wrap.py moves
// both into user SGPRs (IMM_RESOURCE s[4:11], IMM_SAMPLER s[12:15]) for Piglet.
layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_texCoord;
layout(set = 0, binding = 0) uniform sampler2D u_texture;
layout(location = 0) out vec4 frag;
void main() {
    vec4 t = texture(u_texture, v_texCoord);
    frag = vec4(1.0 - t.rgb, 1.0) * v_color;
}
