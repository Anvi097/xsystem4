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

#include <math.h>
#include "system4.h"

#include "asset_manager.h"
#include "audio.h"
#include "input.h"
#include "xsystem4.h"
#include "parts_internal.h"
#ifdef __vita__
#include "system4/string.h"
#include "system4/utfsjis.h"

// Parts the game hit-tests itself (Parts_IsCursorIn): its buttons.
#define VITA_QUERIED 64
static struct { int no; uint32_t time; } vita_queried[VITA_QUERIED];

static void vita_note_query(int parts_no)
{
	uint32_t now = SDL_GetTicks();
	int slot = 0;
	for (int i = 0; i < VITA_QUERIED; i++) {
		if (vita_queried[i].no == parts_no) {
			vita_queried[i].time = now;
			return;
		}
		if ((int32_t)(vita_queried[i].time - vita_queried[slot].time) < 0)
			slot = i;
	}
	vita_queried[slot].no = parts_no;
	vita_queried[slot].time = now;
}

static bool vita_recently_queried(int parts_no)
{
	uint32_t now = SDL_GetTicks();
	for (int i = 0; i < VITA_QUERIED; i++) {
		if (vita_queried[i].no == parts_no && now - vita_queried[i].time < 1000)
			return true;
	}
	return false;
}
#endif

// true between calls to BeginClick and EndClick
bool parts_began_click = false;

// the mouse position at last update
static Point parts_prev_pos = {0};
// true when the left mouse button was down last update
static bool prev_clicking = false;
// the last (fully) clicked parts number
static int clicked_parts = 0;
// the current (partially) clicked parts number
static int click_down_parts = 0;

// drag state
static struct parts *drag_parts = NULL;
static bool is_dragging = false;
static Point drag_initial_pos;
static Point drag_start_cursor;
static struct parts *drop_target = NULL;

#ifdef __vita__
// the port draws some parts bigger or moved (see vita_parts_xform)
static void vita_xform_rect(struct parts *parts, Rectangle *r)
{
	extern bool vita_parts_xform(struct parts *parts, float *s, float *tx, float *ty);
	float s, tx, ty;
	if (vita_parts_xform(parts, &s, &tx, &ty)) {
		r->x = r->x * s + tx;
		r->y = r->y * s + ty;
		r->w *= s;
		r->h *= s;
	}
}
#endif

static bool parts_hittest(struct parts *parts, int state, Point pos)
{
	Rectangle hitbox = parts->sprites[state].common.hitbox;
	if (parts->parent) {
		hitbox.x += parts->parent->global.pos.x;
		hitbox.y += parts->parent->global.pos.y;
	}
#ifdef __vita__
	vita_xform_rect(parts, &hitbox);
#endif
	return SDL_PointInRect(&pos, &hitbox);
}

static void drag_state_reset(void)
{
	drag_parts = NULL;
	is_dragging = false;
	drop_target = NULL;
}

void parts_input_reset_drag(struct parts *parts)
{
	if (parts == drag_parts)
		drag_state_reset();
	else if (parts == drop_target)
		drop_target = NULL;
}

static void parts_update_mouse(struct parts *parts, Point cur_pos, bool cur_clicking,
		int passed_time, bool *hover_consumed, bool *click_consumed)
{
	// Always use DEFAULT state hitbox regardless of the current display state.
	bool is_hovered = parts_is_visible(parts)
		&& parts_hittest(parts, PARTS_STATE_DEFAULT, cur_pos)
		&& !*hover_consumed;

	bool was_hovered = parts->is_hovered;
	parts->is_hovered = is_hovered;

	// !pass_cursor parts consume the cursor for parts behind them
	if (is_hovered && !parts->pass_cursor)
		*hover_consumed = true;

	if (parts->linked_from >= 0 && is_hovered != was_hovered) {
		parts_dirty(parts_get(parts->linked_from));
	}
	if (parts_is_scrollbar(parts)) {
		bool trigger = parts_began_click && cur_clicking && !prev_clicking && !*click_consumed;
		parts_scrollbar_mouse(parts, cur_pos, cur_clicking, trigger, is_hovered, passed_time);
		if (trigger && is_hovered)
			*click_consumed = true;
		return;
	}

	if (!parts_began_click)
		return;

	if (is_hovered && !was_hovered) {
		parts_msg_push(parts, PARTS_MSG_MOUSE_ENTER, "ii", cur_pos.x, cur_pos.y);
		parts->hover_time = 0;
	}
	if (!is_hovered && was_hovered) {
		parts_msg_push(parts, PARTS_MSG_MOUSE_LEAVE, "ii", cur_pos.x, cur_pos.y);
	}

	if (is_hovered) {
		// MOUSE_ON message fires every frame while hovering
		parts_msg_push(parts, PARTS_MSG_MOUSE_ON,
				"iii", cur_pos.x, cur_pos.y, parts->hover_time);
		parts->hover_time += passed_time;

		// MOUSE_MOVE message fires when cursor moves while hovering
		if (cur_pos.x != parts_prev_pos.x || cur_pos.y != parts_prev_pos.y) {
			parts_msg_push(parts, PARTS_MSG_MOUSE_MOVE, "ii", cur_pos.x, cur_pos.y);
		}
	}

	if (!is_hovered) {
		parts_set_state(parts, PARTS_STATE_DEFAULT);
		return;
	}

	bool click_eligible = parts_is_button(parts) || parts->clickable || !parts->pass_cursor;
	if (!click_eligible || *click_consumed) {
		if (!was_hovered)
			audio_play_sound(parts->on_cursor_sound);
		parts_set_state(parts, PARTS_STATE_HOVERED);
		return;
	}

	// click down: first eligible part captures the click
	if (cur_clicking && !prev_clicking) {
		click_down_parts = parts->no;
		*click_consumed = true;

		drag_parts = parts;
		drag_initial_pos = parts->local.pos;
		drag_start_cursor = cur_pos;

		// KEY_TRIGGER message fires on press transition
		parts_msg_push(parts, PARTS_MSG_KEY_TRIGGER, "i", VK_LBUTTON);
	}

	// KEY_DOWN message fires every frame while held (not first frame)
	if (prev_clicking && cur_clicking && click_down_parts == parts->no) {
		parts_msg_push(parts, PARTS_MSG_KEY_DOWN, "i", VK_LBUTTON);
	}

	if (cur_clicking && click_down_parts == parts->no) {
		parts_set_state(parts, PARTS_STATE_CLICKED);
	} else {
		if (!was_hovered) {
			audio_play_sound(parts->on_cursor_sound);
		}
		parts_set_state(parts, PARTS_STATE_HOVERED);
	}

	// click event: only if the click down event had same parts number
	if ((parts_is_button(parts) || parts->clickable) && prev_clicking && !cur_clicking
			&& click_down_parts == parts->no) {
		audio_play_sound(parts->on_click_sound);
		// Button widgets do not publish their click numbers through GetClickNumber.
		if (!parts_is_button(parts))
			clicked_parts = parts->no;

		if (parts->type != PARTS_TYPE_BUTTON || parts->widget.button->enabled)
			parts_msg_push(parts, PARTS_MSG_MOUSE_CLICK,
					"iii", cur_pos.x, cur_pos.y, VK_LBUTTON);
		parts_msg_push(parts, PARTS_MSG_KEY_UP, "i", VK_LBUTTON);
	}
	// A checkbox toggles on left-button release while hovered.
	if (parts->type == PARTS_TYPE_CHECKBOX && prev_clicking && !cur_clicking
			&& click_down_parts == parts->no)
		parts_checkbox_click(parts, cur_pos);
}

#ifdef __vita__
// Would a click at POS reach TARGET? Same rules as parts_update_mouse.
static bool vita_nav_reachable(struct parts *target, Point pos)
{
	struct parts *parts;
	PARTS_LIST_FOREACH_REVERSE(parts) {
		if (!parts_is_visible(parts) || !parts_hittest(parts, PARTS_STATE_DEFAULT, pos))
			continue;
		if (parts == target)
			return true;
		if (!parts->pass_cursor)
			return false;
	}
	return false;
}

/*
 * D-pad navigation: find the nearest clickable part from (*x, *y) in the
 * direction (dx, dy) and return a point on it.
 */
bool vita_nav_find(int dx, int dy, int *x, int *y)
{
	float best = 1e9f;
	int nr_targets = 0;
	bool found = false;
	const Point cur = { *x, *y };
	struct parts *parts;
	extern bool vita_parts_is_place(struct parts *parts);
	Rectangle here[8];
	int nr_here = 0;
	PARTS_LIST_FOREACH(parts) {
		if (nr_here >= 8 || !parts_is_visible(parts) || !vita_parts_is_place(parts))
			continue;
		Rectangle r = parts->sprites[PARTS_STATE_DEFAULT].common.hitbox;
		if (parts->parent) {
			r.x += parts->parent->global.pos.x;
			r.y += parts->parent->global.pos.y;
		}
		vita_xform_rect(parts, &r);
		if (SDL_PointInRect(&cur, &r))
			here[nr_here++] = r;
	}
	PARTS_LIST_FOREACH_REVERSE(parts) {
		const bool queried = vita_recently_queried(parts->no);
		if (!queried && !parts_is_button(parts) && !parts->clickable
				&& parts->type != PARTS_TYPE_CHECKBOX && parts->on_cursor_sound < 0)
			continue;
		if (!parts_is_visible(parts))
			continue;
		Rectangle r = parts->sprites[PARTS_STATE_DEFAULT].common.hitbox;
		if (parts->parent) {
			r.x += parts->parent->global.pos.x;
			r.y += parts->parent->global.pos.y;
		}
		vita_xform_rect(parts, &r);
		// only the part on the screen; skip full-screen click areas
		Rectangle screen = { 0, 0, config.view_width, config.view_height };
		if (!SDL_IntersectRect(&r, &screen, &r) || r.w < 4 || r.h < 4
				|| r.w * r.h > screen.w * screen.h * 2 / 5)
			continue;
		nr_targets++;
		if (SDL_PointInRect(&cur, &r))
			continue;
		if (nr_here && vita_parts_is_place(parts)) {
			// the other half (tag or area) of the place under the cursor
			Rectangle grown = { r.x - 8, r.y - 8, r.w + 16, r.h + 16 };
			bool same = false;
			for (int i = 0; i < nr_here && !same; i++)
				same = SDL_HasIntersection(&grown, &here[i]);
			if (same)
				continue;
		}

		const float cx = r.x + r.w / 2.f, cy = r.y + r.h / 2.f;
		const float fwd = dx ? (cx - cur.x) * dx : (cy - cur.y) * dy;
		const float side = fabsf(dx ? cy - cur.y : cx - cur.x);
		if (fwd < 4.f || fwd < side * 0.4f)
			continue;
		const float score = fwd + side * (dy ? 0.5f : 2.f);
		if (score >= best)
			continue;

		const Point points[] = {
			{ r.x + r.w / 2, r.y + r.h / 2 },
			{ r.x + r.w / 4, r.y + r.h / 2 },
			{ r.x + r.w * 3 / 4, r.y + r.h / 2 },
			{ r.x + r.w / 2, r.y + r.h / 4 },
			{ r.x + r.w / 2, r.y + r.h * 3 / 4 },
		};
		for (unsigned i = 0; i < sizeof(points) / sizeof(*points); i++) {
			// the game tests its own buttons; for the rest, follow the engine's rules
			if (queried || vita_nav_reachable(parts, points[i])) {
				best = score;
				*x = points[i].x;
				*y = points[i].y;
				found = true;
				break;
			}
		}
	}
	return found;
}

#endif

void PE_UpdateInputState(int passed_time)
{
	Point cur_pos;
	bool cur_clicking = key_is_down(VK_LBUTTON);
	mouse_get_pos(&cur_pos.x, &cur_pos.y);

	bool hover_consumed = false;
	bool click_consumed = false;
	struct parts *parts;
	// Iterate front-to-back (highest z first) for proper cursor consumption
	PARTS_LIST_FOREACH_REVERSE(parts) {
		parts_update_mouse(parts, cur_pos, cur_clicking, passed_time,
				&hover_consumed, &click_consumed);
	}

	// Drag movement processing
	if (drag_parts && cur_clicking) {
		bool cursor_moved = (cur_pos.x != parts_prev_pos.x ||
				cur_pos.y != parts_prev_pos.y);
		if (cursor_moved && drag_parts->draggable) {
			Point new_pos = {
				drag_initial_pos.x + (cur_pos.x - drag_start_cursor.x),
				drag_initial_pos.y + (cur_pos.y - drag_start_cursor.y)
			};
			parts_set_pos(drag_parts, new_pos);
			if (!is_dragging) {
				parts_msg_push(drag_parts, PARTS_MSG_DRAG_BEGIN, "");
			}
			parts_msg_push(drag_parts, PARTS_MSG_DRAGGING, "iiii",
					drag_start_cursor.x, drag_start_cursor.y, cur_pos.x, cur_pos.y);
			is_dragging = true;
		}

		// Drop target tracking
		if (cursor_moved && is_dragging) {
			struct parts *new_drop = NULL;
			PARTS_LIST_FOREACH_REVERSE(parts) {
				if (parts == drag_parts)
					continue;
				if (parts_hittest(parts, PARTS_STATE_DEFAULT, cur_pos)) {
					new_drop = parts;
					if (!parts->pass_cursor)
						break;
				}
			}
			if (new_drop != drop_target) {
				if (drop_target) {
					parts_msg_push(drop_target, PARTS_MSG_DROP_LEAVE,
							"i", drag_parts->no);
				}
				if (new_drop) {
					parts_msg_push(new_drop, PARTS_MSG_DROP_ENTER,
							"i", drag_parts->no);
				}
				drop_target = new_drop;
			} else if (drop_target) {
				parts_msg_push(drop_target, PARTS_MSG_DROP_ON,
						"iii", drag_parts->no, cur_pos.x, cur_pos.y);
			}
		}
	}

	// Release handling
	if (prev_clicking && !cur_clicking) {
		if (is_dragging && drag_parts && drag_parts->draggable) {
			parts_msg_push(drag_parts, PARTS_MSG_DRAG_END, "");
		}
		if (drop_target && drag_parts) {
			parts_msg_push(drop_target, PARTS_MSG_DROPPED,
					"iii", drag_parts->no, cur_pos.x, cur_pos.y);
			parts_msg_push(drop_target, PARTS_MSG_DROP_LEAVE, "i", drag_parts->no);
		}
		drag_state_reset();

		if (!click_down_parts) {
			// TODO: play misclick sound
		}
		click_down_parts = 0;
	}

	prev_clicking = cur_clicking;
	parts_prev_pos = cur_pos;
}

void PE_SetPassCursor(int parts_no, bool pass)
{
	parts_get(parts_no)->pass_cursor = !!pass;
}

bool PE_GetPartsPassCursor(int parts_no)
{
	return parts_get(parts_no)->pass_cursor;
}

void PE_SetClickable(int parts_no, bool clickable)
{
	parts_get(parts_no)->clickable = !!clickable;
}

bool PE_GetPartsClickable(int parts_no)
{
	return parts_get(parts_no)->clickable;
}

void PE_SetPartsGroupDecideOnCursor(possibly_unused int group_no, possibly_unused bool decide_on_cursor)
{
	UNIMPLEMENTED("(%d, %s)", group_no, decide_on_cursor ? "true" : "false");
}

void PE_SetPartsGroupDecideClick(possibly_unused int group_no, possibly_unused bool decide_click)
{
	UNIMPLEMENTED("(%d, %s)", group_no, decide_click ? "true" : "false");
}

void PE_SetOnCursorShowLinkPartsNumber(int parts_no, int link_parts_no)
{
	struct parts *parts = parts_get(parts_no);
	struct parts *link_parts = parts_get(link_parts_no);
	parts->linked_to = link_parts_no;
	link_parts->linked_from = parts_no;
}

int PE_GetOnCursorShowLinkPartsNumber(int parts_no)
{
	return parts_get(parts_no)->linked_to;
}

bool PE_SetPartsOnCursorSoundNumber(int parts_no, int sound_no)
{
	if (!asset_exists(ASSET_SOUND, sound_no)) {
		WARNING("Invalid sound number: %d", sound_no);
		return false;
	}

	struct parts *parts = parts_get(parts_no);
	parts->on_cursor_sound = sound_no;
	return true;
}

bool PE_SetPartsClickSoundNumber(int parts_no, int sound_no)
{
	if (!asset_exists(ASSET_SOUND, sound_no)) {
		WARNING("Invalid sound number: %d", sound_no);
		return false;
	}

	struct parts *parts = parts_get(parts_no);
	parts->on_click_sound = sound_no;
	return true;
}

bool PE_SetClickMissSoundNumber(possibly_unused int sound_no)
{
	UNIMPLEMENTED("(%d)", sound_no);
	return true;
}

void PE_BeginInput(void)
{
	parts_began_click = true;
}

void PE_EndInput(void)
{
	parts_began_click = false;
	struct parts *parts;
	PARTS_LIST_FOREACH(parts) {
		parts_widget_end_input(parts);
	}
	clicked_parts = 0;
	drag_state_reset();
}

void PE_SetDrag(int parts_no, bool enable)
{
	parts_get(parts_no)->draggable = !!enable;
}

int PE_GetClickPartsNumber(void)
{
	return clicked_parts;
}

bool PE_IsCursorIn(int parts_no, int mouse_x, int mouse_y, int state)
{
#ifdef __vita__
	vita_note_query(parts_no);
#endif
	if (!parts_state_valid(--state))
		return false;

	struct parts *parts = parts_try_get(parts_no);
	if (!parts)
		return false;

	Point mouse_pos = { mouse_x, mouse_y };
	return parts_hittest(parts, state, mouse_pos);
}
