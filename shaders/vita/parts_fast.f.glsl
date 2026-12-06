/* Copyright (C) 2019 Nunuhara Cabbage <nunuhara@haniwa.technology>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://gnu.org/licenses/>.
 */

// parts.f.glsl without the rectangle test, clipper and draw filters

uniform sampler2D tex;
uniform float blend_rate;
uniform vec3 add_color;
uniform vec3 multiply_color;

varying vec2 tex_coord;

void main() {
	vec4 c = texture2D(tex, tex_coord);
	gl_FragColor = vec4((c.rgb + add_color) * multiply_color, c.a * blend_rate);
}
