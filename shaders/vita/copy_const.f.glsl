uniform sampler2D tex;
uniform vec4 bconst;
uniform float bmode;

varying vec2 tex_coord;

void main() {
        vec4 c = texture2D(tex, tex_coord);
        if (bmode < 1.5) {
                gl_FragColor = c * bconst;
        } else if (bmode < 2.5) {
                gl_FragColor = vec4(c.rgb, bconst.a);
        } else if (bmode < 3.5) {
                gl_FragColor = vec4(c.rgb * bconst.rgb, bconst.a);
        } else {
                gl_FragColor = vec4(bconst.rgb, 1.0);
        }
}
