/* Buffer pacing for windows with `max_fps`.
 *
 * While such a window is unfocused or not visible, its commits that carry a
 * buffer are held and released max_fps times a second, so a client that
 * ignores frame callbacks runs out of buffers and waits. The focused, visible
 * window and windows without the setting are never held. */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <wlr/types/wlr_compositor.h>
#include "sway/input/input-manager.h"
#include "sway/input/seat.h"
#include "sway/server.h"
#include "sway/throttle.h"
#include "sway/tree/container.h"
#include "sway/tree/root.h"
#include "sway/tree/view.h"

/* Past this many held commits everything is released, to bound memory. */
#define MAX_HELD 16

struct paced_surface {
	struct wlr_surface *surface;
	uint32_t held[MAX_HELD]; /* oldest first */
	int count;
	int64_t next; /* when the following buffer is due */
	struct wl_listener client_commit;
	struct wl_listener destroy;
	struct wl_list link;
};

static struct wl_list surfaces;
static struct wl_listener new_surface_listener;
static struct wl_event_source *timer;
static bool timer_armed;

static int64_t now_ns(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

struct lookup {
	struct wlr_surface *surface;
	struct sway_view *view;
};

static void match_view(struct sway_container *con, void *data) {
	struct lookup *lookup = data;
	if (con->view && con->view->surface == lookup->surface) {
		lookup->view = con->view;
	}
}

static struct sway_view *find_view(struct wlr_surface *surface) {
	struct lookup lookup = { .surface = surface };
	root_for_each_container(match_view, &lookup);
	/* Hidden scratchpad windows are on no workspace. */
	for (int i = 0; !lookup.view && i < root->scratchpad->length; i++) {
		struct sway_container *con = root->scratchpad->items[i];
		match_view(con, &lookup);
		container_for_each_child(con, match_view, &lookup);
	}
	return lookup.view;
}

static bool is_focused(struct sway_view *view) {
	struct sway_seat *seat;
	wl_list_for_each(seat, &server.input->seats, link) {
		if (seat_get_focused_container(seat) == view->container) {
			return true;
		}
	}
	return false;
}

/* Minimum time between buffers, or 0 for no limit. */
static int64_t interval_ns(struct wlr_surface *surface) {
	struct sway_view *view = find_view(wlr_surface_get_root_surface(surface));
	if (!view || view->max_fps <= 0) {
		return 0;
	}
	if (view_is_visible(view) && is_focused(view)) {
		return 0;
	}
	return 1000000000 / view->max_fps;
}

/* An eighth of an interval early is allowed, so a client already running at
 * the limit is not pushed to the next slot. */
static bool slot_open(const struct paced_surface *p, int64_t interval) {
	return now_ns() >= p->next - interval / 8;
}

/* Step by whole intervals, so early releases and millisecond timer rounding do
 * not change the average rate. After a stall, start over. */
static void advance(struct paced_surface *p, int64_t interval) {
	int64_t now = now_ns();
	p->next += interval;
	if (p->next <= now || p->next > now + 2 * interval) {
		p->next = now + interval;
	}
}

static void release_oldest(struct paced_surface *p) {
	uint32_t seq = p->held[0];
	p->count--;
	for (int i = 0; i < p->count; i++) {
		p->held[i] = p->held[i + 1];
	}
	wlr_surface_unlock_cached(p->surface, seq);
}

static int throttle_handle_timer(void *data) {
	bool waiting = false;
	struct paced_surface *p;
	wl_list_for_each(p, &surfaces, link) {
		if (p->count == 0) {
			continue;
		}
		int64_t interval = interval_ns(p->surface);
		if (interval == 0) {
			while (p->count > 0) {
				release_oldest(p);
			}
		} else if (slot_open(p, interval)) {
			advance(p, interval);
			release_oldest(p);
		}
		waiting = waiting || p->count > 0;
	}
	timer_armed = waiting;
	if (waiting) {
		/* A short tick also picks up focus and workspace changes. */
		wl_event_source_timer_update(timer, 1);
	}
	return 0;
}

static void throttle_handle_client_commit(struct wl_listener *listener,
		void *data) {
	struct paced_surface *p = wl_container_of(listener, p, client_commit);
	struct wlr_surface *surface = p->surface;
	if (!(surface->pending.committed & WLR_SURFACE_STATE_BUFFER) ||
			!surface->pending.buffer) {
		return;
	}
	int64_t interval = interval_ns(surface);
	if (interval == 0) {
		return;
	}
	/* A client pacing itself passes without delay. */
	if (p->count == 0 && slot_open(p, interval)) {
		advance(p, interval);
		return;
	}
	if (p->count == MAX_HELD) {
		while (p->count > 0) {
			release_oldest(p);
		}
		return;
	}
	p->held[p->count++] = wlr_surface_lock_pending(surface);
	if (!timer_armed) {
		timer_armed = true;
		wl_event_source_timer_update(timer, 1);
	}
}

static void forget(struct paced_surface *p) {
	wl_list_remove(&p->client_commit.link);
	wl_list_remove(&p->destroy.link);
	wl_list_remove(&p->link);
	free(p);
}

static void throttle_handle_destroy(struct wl_listener *listener, void *data) {
	struct paced_surface *p = wl_container_of(listener, p, destroy);
	/* wlroots frees the held state along with the surface. */
	forget(p);
}

static void throttle_handle_new_surface(struct wl_listener *listener,
		void *data) {
	struct wlr_surface *surface = data;
	struct paced_surface *p = calloc(1, sizeof(*p));
	if (!p) {
		return;
	}
	p->surface = surface;
	p->client_commit.notify = throttle_handle_client_commit;
	wl_signal_add(&surface->events.client_commit, &p->client_commit);
	p->destroy.notify = throttle_handle_destroy;
	wl_signal_add(&surface->events.destroy, &p->destroy);
	wl_list_insert(&surfaces, &p->link);
}

void throttle_init(void) {
	wl_list_init(&surfaces);
	timer = wl_event_loop_add_timer(server.wl_event_loop,
		throttle_handle_timer, NULL);
	new_surface_listener.notify = throttle_handle_new_surface;
	wl_signal_add(&server.compositor->events.new_surface,
		&new_surface_listener);
}

void throttle_finish(void) {
	struct paced_surface *p, *tmp;
	wl_list_for_each_safe(p, tmp, &surfaces, link) {
		forget(p);
	}
	wl_list_remove(&new_surface_listener.link);
	wl_event_source_remove(timer);
}
