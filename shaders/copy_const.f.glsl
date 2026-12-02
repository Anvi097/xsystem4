uniform sampler2D tex;
uniform vec4 bconst;
uniform float bmode;

in vec2 tex_coord;
out vec4 frag_color;

void main() {
        vec4 c = texture(tex, tex_coord);
        if (bmode < 1.5) {
                frag_color = c * bconst;
        } else if (bmode < 2.5) {
                frag_color = vec4(c.rgb, bconst.a);
        } else if (bmode < 3.5) {
                frag_color = vec4(c.rgb * bconst.rgb, bconst.a);
        } else {
                frag_color = vec4(bconst.rgb, 1.0);
        }
}
