/*
 * See LICENSE and NOTICE for copyright and license details.
 *
 * Dragging the master/stack edge, as tide's SPEC §6.6 has it: a plain left
 * press within resize_grab pixels either side of the edge between the
 * masters and the stack starts a drag, and the edge follows the pointer,
 * setting mfact, until a button comes up. The edges are tile's, twocol's,
 * and threecol's with one stack window; with stacks either side of
 * threecol's centered master, either of its sides drags it, and it grows
 * or shrinks both ways. A lone window's left and right sides drag its
 * width, and it stays centered: that width is its part's own, in place of
 * the single_window rules, until single_width reset. A stack's rows are
 * equal, and twocol's masters share their side equally, so there's no
 * edge between them.
 *
 * A shadow across an edge is part of its zone, as far as it reaches. With
 * shadows active, that's the focused tile's, on its neighbor's side of
 * the edge and only beside that tile; with shadows all, both sides, down
 * the whole edge. A lone window's shadow drags its width likewise.
 * resize_grab 0 still turns the drag off.
 *
 * Anything over the edge takes the press as usual: a floating window or
 * its resize zone (floating.h), a layer surface, as the bar, a notification or a popup of one, or a
 * window's popup. So does a press on a monitor that isn't focused, under
 * a fullscreen or maximized window, or while a popup grabs the pointer,
 * as a menu does, or a focus grab holds: then a press outside it closes
 * it rather than dragging. The pointer shows a resize cursor over the
 * edge, where the windows don't get it.
 *
 * Super and the right button, a floating_modifier resize, drag a tile's
 * nearest edge the same way, as Hyprland's own resize does, wherever on
 * the tile the press is. A tile with no edge floats, as dwl's does.
 */

enum { EdgeSplit, EdgeCol, EdgeLone }; /* SplitEdge.kind */

typedef struct {
	int x; /* layout-relative */
	int kind; /* EdgeSplit: mfact is its share of the width from the left;
	           * EdgeCol: boundary between column col and col + 1 of ncols;
	           * EdgeLone: a side of a lone window */
	int right; /* EdgeLone: the right side */
	int col, ncols; /* EdgeCol: left column index and total columns */
	/* A shadow across it (split_shadows): how far it reaches left and
	 * right of the edge, from top to bottom */
	int before, after, top, bottom;
} SplitEdge;

/* The drag on, while cursor_mode is CurEdge */
static struct {
	Monitor *m; /* NULL once its monitor goes */
	Workspace *ws;
	const Layout *lt;
	SplitEdge edge;
	double offset; /* the pointer's from the edge, which it keeps */
	double start; /* the pointer's x at the press */
	int moved; /* the pointer has moved from it: until then nothing's set */
} split_drag;

/* How many pixels either side of an edge a press drags it from: the
 * config file's resize_grab, else config.h's */
static int
split_grab(void)
{
	return settings && settings->resize_grab >= 0 ? settings->resize_grab : resize_grab;
}

static int shadow_mode(void);
static int shadow_range(void);
static int fl_reach(void);

/* m's interior vertical edges as its layout places its tiles now, into
 * out, which holds 16. Returns how many. Screen edges are never returned. */
static int
split_edges(Monitor *m, SplitEdge *out)
{
	void (*fn)(Monitor *) = m->lt[m->sellt]->arrange;
	int n = lt_count(m), nm, k, i;
	struct wlr_box box, cols[16];
	double w[16];
	if (!fn || !n)
		return 0;
	if (n == 1) {
		box = lt_single_box(m);
		if (box.width >= m->w.width)
			return 0;
		out[0] = (SplitEdge){.x = box.x, .kind = EdgeLone, .right = 0};
		out[1] = (SplitEdge){.x = box.x + box.width, .kind = EdgeLone, .right = 1};
		return 2;
	}
	if (fn == tile) {
		if (m->nmaster <= 0 || n <= m->nmaster)
			return 0;
		/* As tile() rounds the masters' width */
		out[0] = (SplitEdge){
			.x = m->w.x + (int)roundf((float)m->w.width * m->mfact),
			.kind = EdgeSplit,
		};
		return 1;
	}
	if (fn == threecol) {
		nm = MIN(MAX(m->nmaster, 1), n);
		if (n - nm == 0)
			return 0;
		if (n - nm == 1) {
			lt_columns(m->w, (double[]){m->mfact, 1 - m->mfact}, 2, cols);
			out[0] = (SplitEdge){.x = cols[1].x, .kind = EdgeSplit};
			return 1;
		}
		k = lt_col_weights(m, n, w);
		lt_columns(m->w, w, k, cols);
		for (i = 0; i < k - 1; i++)
			out[i] = (SplitEdge){.x = cols[i + 1].x, .kind = EdgeCol, .col = i, .ncols = k};
		return k - 1;
	}
	if (fn == twocol) {
		k = lt_col_weights(m, n, w);
		if (k < 2)
			return 0;
		lt_columns(m->w, w, k, cols);
		for (i = 0; i < k - 1; i++)
			out[i] = (SplitEdge){.x = cols[i + 1].x, .kind = EdgeCol, .col = i, .ncols = k};
		return k - 1;
	}
	return 0;
}

/* Notes the shadow that falls across each of m's n edges, which widens
 * its zone: every tile's with shadows all, or with shadows active the
 * focused tile's, out from its own sides and beside it */
static void
split_shadows(Monitor *m, SplitEdge *edges, int n)
{
	int mode = shadow_mode(), r = shadow_range(), i;
	Client *c = focused_client;
	if (r <= 0 || (mode != ShadowsActive && mode != ShadowsAll))
		return;
	if (mode == ShadowsActive && (!c || c->isfloating || !VISIBLEON(c, m)))
		return;
	for (i = 0; i < n; i++) {
		if (mode == ShadowsAll) {
			edges[i].before = edges[i].after = r;
			edges[i].top = m->w.y;
			edges[i].bottom = m->w.y + m->w.height;
			continue;
		}
		if (edges[i].x == c->geom.x)
			edges[i].before = r;
		if (edges[i].x == c->geom.x + c->geom.width)
			edges[i].after = r;
		edges[i].top = c->geom.y - r;
		edges[i].bottom = c->geom.y + c->geom.height + r;
	}
}

/* Whether m shows a fullscreen or maximized window, which covers its edges */
static int
split_covered(Monitor *m)
{
	Client *c;
	wl_list_for_each(c, &clients, link)
		if (VISIBLEON(c, m) && (c->isfullscreen || c->ismaximized))
			return 1;
	return 0;
}

/* The monitor whose edge a plain press at x, y would drag, with the edge
 * in *found, or NULL if the press goes on as usual */
static Monitor *
split_edge_at(double x, double y, SplitEdge *found)
{
	Monitor *m = xytomon(x, y);
	SplitEdge edges[16];
	struct wlr_surface *surface = NULL;
	Client *c = NULL, *f;
	LayerSurface *l = NULL;
	int grab = split_grab(), reach = fl_reach(), before, after, n, i, best = -1;
	double dist, best_dist = 0;
	/* A popup's pointer grab, a menu's, or a focus grab: a press outside
	 * it closes it */
	if (grab <= 0 || locked || !m || m != selmon || !m->lt_settled || seat->drag
			|| active_constraint || grab_active
			|| seat->pointer_state.grab != seat->pointer_state.default_grab)
		return NULL;
	if (y < m->w.y || y >= m->w.y + m->w.height || split_covered(m))
		return NULL;
	n = split_edges(m, edges);
	split_shadows(m, edges, n);
	for (i = 0; i < n; i++) {
		before = after = grab;
		if (y >= edges[i].top && y < edges[i].bottom) {
			before = MAX(grab, edges[i].before);
			after = MAX(grab, edges[i].after);
		}
		if (x >= edges[i].x - before && x < edges[i].x + after) {
			dist = fabs(x - edges[i].x);
			if (best < 0 || dist < best_dist) {
				best = i;
				best_dist = dist;
			}
		}
	}
	if (best < 0)
		return NULL;
	/* What's over the tiles there takes the press: a top or overlay layer
	 * surface or any layer popup, a floating or unmanaged window, or a
	 * window's popup. Background and bottom layers (wallpapers) sit under
	 * the tiles, so a lone window's shadow over one still drags. */
	xytonode(x, y, &surface, &c, &l, NULL, NULL);
	if ((l && (l->layer_surface->current.layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP
			|| (surface && wlr_surface_get_root_surface(surface) != l->layer_surface->surface)))
			|| (c && (c->isfloating || client_is_unmanaged(c)
			|| wlr_surface_get_root_surface(surface) != client_surface(c))))
		return NULL;
	/* A floating window's border, which isn't a surface, and the zone
	 * round it that resizes it */
	wl_list_for_each(f, &clients, link)
		if (VISIBLEON(f, m) && f->isfloating && x >= f->geom.x - reach
				&& y >= f->geom.y - reach && x < f->geom.x + f->geom.width + reach
				&& y < f->geom.y + f->geom.height + reach)
			return NULL;
	*found = edges[best];
	return m;
}

/* Starts dragging m's edge e from the pointer at x */
static void
split_start(Monitor *m, const SplitEdge *e, double x)
{
	split_drag.m = m;
	split_drag.ws = curws;
	split_drag.lt = m->lt[m->sellt];
	split_drag.edge = *e;
	split_drag.offset = x - e->x;
	split_drag.start = x;
	split_drag.moved = 0;
	cursor_mode = CurEdge;
	/* The windows don't see the drag */
	wlr_seat_pointer_clear_focus(seat);
	wlr_cursor_set_xcursor(cursor, cursor_mgr, "ew-resize");
}

/* Super and the right button on tiled c, at x: drags its monitor's edge
 * nearest the pointer. Returns whether it has one. */
static int
split_start_tile(Client *c, double x)
{
	SplitEdge edges[16];
	int n, i, best = 0;
	if (!c->mon || c->isfloating || c->isfullscreen || c->ismaximized
			|| !VISIBLEON(c, c->mon) || split_covered(c->mon)
			|| !(n = split_edges(c->mon, edges)))
		return 0;
	for (i = 1; i < n; i++)
		if (fabs(edges[i].x - x) < fabs(edges[best].x - x))
			best = i;
	split_start(c->mon, &edges[best], x);
	return 1;
}

/* The pointer at x, during a drag: moves only the dragged edge, keeping
 * its offset. While the workspace or the layout isn't the one dragged,
 * nothing changes. */
static void
split_follow(double x)
{
	Monitor *m = split_drag.m;
	double v, w[16], prefix = 0, pair, min_w, left_w, sum = 0;
	float f;
	int n, k, c, nm, i;
	if (x != split_drag.start)
		split_drag.moved = 1;
	if (!m || !split_drag.moved || curws != split_drag.ws || !m->lt_settled
			|| m->lt[m->sellt] != split_drag.lt || m->w.width <= 0)
		return;
	x -= split_drag.offset;
	if (split_drag.edge.kind == EdgeLone) {
		v = 2 * (x - (m->w.x + m->w.width / 2.0)) / m->w.width;
		if (!split_drag.edge.right)
			v = -v;
		v = MAX(0.1, MIN(v, 1));
		if (v == m->single)
			return;
		m->single = v;
	} else if (split_drag.edge.kind == EdgeCol) {
		n = lt_count(m);
		k = lt_col_weights(m, n, w);
		c = split_drag.edge.col;
		if (k != split_drag.edge.ncols || c < 0 || c + 1 >= k)
			return;
		for (i = 0; i < c; i++)
			prefix += w[i];
		pair = w[c] + w[c + 1];
		/* Valid mfact in [0.1, 0.9] can give columns as narrow as
		 * 0.1 / (k - 1); half that keeps every edge movable without jumping. */
		min_w = k == 2 ? 0.1 : 0.05 / (k - 1);
		if (min_w > pair / 2.0)
			min_w = pair / 2.0;
		v = (x - m->w.x) / (double)m->w.width;
		left_w = MAX(min_w, MIN(v - prefix, pair - min_w));
		if (left_w == w[c] && m->col_n == k)
			return;
		w[c] = left_w;
		w[c + 1] = pair - left_w;
		memcpy(m->col_w, w, (size_t)k * sizeof(w[0]));
		m->col_n = k;
		if (m->lt[m->sellt]->arrange == threecol) {
			m->mfact = (float)MAX(0.1, MIN(w[1], 0.9));
		} else if (m->lt[m->sellt]->arrange == twocol) {
			nm = MIN(MAX(m->nmaster, 1), MIN(n, 15));
			if (nm < n) {
				for (i = 0; i < nm; i++)
					sum += w[i];
				m->mfact = (float)MAX(0.1, MIN(sum, 0.9));
			}
		}
	} else {
		v = (x - m->w.x) / (double)m->w.width;
		f = (float)MAX(0.1, MIN(v, 0.9));
		if (f == m->mfact && m->col_n == 0)
			return;
		m->mfact = f;
		m->col_n = 0;
	}
	arrange(m);
}

/* m goes: a drag of its edge does nothing more */
static void
split_unplug(Monitor *m)
{
	if (split_drag.m == m)
		split_drag.m = NULL;
}
