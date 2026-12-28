#include <float.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/xwayland.h>
#include <xcb/xcb_icccm.h>
#include "list.h"
#include "log.h"
#include "sway/commands.h"
#include "sway/desktop/transaction.h"
#include "sway/input/cursor.h"
#include "sway/input/input-manager.h"
#include "sway/input/seat.h"
#include "sway/ipc-server.h"
#include "sway/output.h"
#include "sway/scene_descriptor.h"
#include "sway/tree/arrange.h"
#include "sway/tree/container.h"
#include "sway/tree/root.h"
#include "sway/server.h"
#include "sway/tree/view.h"
#include "sway/tree/workspace.h"

static const char *atom_map[ATOM_LAST] = {
	[NET_WM_WINDOW_TYPE_NORMAL] = "_NET_WM_WINDOW_TYPE_NORMAL",
	[NET_WM_WINDOW_TYPE_DIALOG] = "_NET_WM_WINDOW_TYPE_DIALOG",
	[NET_WM_WINDOW_TYPE_UTILITY] = "_NET_WM_WINDOW_TYPE_UTILITY",
	[NET_WM_WINDOW_TYPE_TOOLBAR] = "_NET_WM_WINDOW_TYPE_TOOLBAR",
	[NET_WM_WINDOW_TYPE_SPLASH] = "_NET_WM_WINDOW_TYPE_SPLASH",
	[NET_WM_WINDOW_TYPE_MENU] = "_NET_WM_WINDOW_TYPE_MENU",
	[NET_WM_WINDOW_TYPE_DROPDOWN_MENU] = "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU",
	[NET_WM_WINDOW_TYPE_POPUP_MENU] = "_NET_WM_WINDOW_TYPE_POPUP_MENU",
	[NET_WM_WINDOW_TYPE_TOOLTIP] = "_NET_WM_WINDOW_TYPE_TOOLTIP",
	[NET_WM_WINDOW_TYPE_NOTIFICATION] = "_NET_WM_WINDOW_TYPE_NOTIFICATION",
	[NET_WM_STATE_MODAL] = "_NET_WM_STATE_MODAL",
	[NET_SUPPORTED] = "_NET_SUPPORTED",
	[NET_NUMBER_OF_DESKTOPS] = "_NET_NUMBER_OF_DESKTOPS",
	[NET_DESKTOP_NAMES] = "_NET_DESKTOP_NAMES",
	[NET_CURRENT_DESKTOP] = "_NET_CURRENT_DESKTOP",
	[NET_DESKTOP_VIEWPORT] = "_NET_DESKTOP_VIEWPORT",
	[NET_WM_DESKTOP] = "_NET_WM_DESKTOP",
	[UTF8_STRING] = "UTF8_STRING",
};

// _NET_WM_DESKTOP value for windows shown on all desktops
#define NET_WM_DESKTOP_ALL 0xFFFFFFFF

static void unmanaged_handle_request_configure(struct wl_listener *listener,
		void *data) {
	struct sway_xwayland_unmanaged *surface =
		wl_container_of(listener, surface, request_configure);
	struct wlr_xwayland_surface *xsurface = surface->wlr_xwayland_surface;
	struct wlr_xwayland_surface_configure_event *ev = data;
	wlr_xwayland_surface_configure(xsurface, ev->x, ev->y,
		ev->width, ev->height);
}

static void unmanaged_handle_set_geometry(struct wl_listener *listener, void *data) {
	struct sway_xwayland_unmanaged *surface =
		wl_container_of(listener, surface, set_geometry);
	struct wlr_xwayland_surface *xsurface = surface->wlr_xwayland_surface;

	wlr_scene_node_set_position(&surface->surface_scene->buffer->node, xsurface->x, xsurface->y);
}

static void unmanaged_handle_map(struct wl_listener *listener, void *data) {
	struct sway_xwayland_unmanaged *surface =
		wl_container_of(listener, surface, map);
	struct wlr_xwayland_surface *xsurface = surface->wlr_xwayland_surface;

	surface->surface_scene = wlr_scene_surface_create(root->layers.unmanaged,
		xsurface->surface);

	if (surface->surface_scene) {
		scene_descriptor_assign(&surface->surface_scene->buffer->node,
			SWAY_SCENE_DESC_XWAYLAND_UNMANAGED, surface);
		wlr_scene_node_set_position(&surface->surface_scene->buffer->node,
			xsurface->x, xsurface->y);

		wl_signal_add(&xsurface->events.set_geometry, &surface->set_geometry);
		surface->set_geometry.notify = unmanaged_handle_set_geometry;
	}

	if (wlr_xwayland_surface_override_redirect_wants_focus(xsurface)) {
		struct sway_seat *seat = input_manager_current_seat();
		struct wlr_xwayland *xwayland = server.xwayland.wlr_xwayland;
		wlr_xwayland_set_seat(xwayland, seat->wlr_seat);
		seat_set_focus_surface(seat, xsurface->surface, false);
	}
}

static void unmanaged_handle_unmap(struct wl_listener *listener, void *data) {
	struct sway_xwayland_unmanaged *surface =
		wl_container_of(listener, surface, unmap);
	struct wlr_xwayland_surface *xsurface = surface->wlr_xwayland_surface;

	if (surface->surface_scene) {
		wl_list_remove(&surface->set_geometry.link);

		wlr_scene_node_destroy(&surface->surface_scene->buffer->node);
		surface->surface_scene = NULL;
	}

	struct sway_seat *seat = input_manager_current_seat();
	if (seat->wlr_seat->keyboard_state.focused_surface == xsurface->surface) {
		// This simply returns focus to the parent surface if there's one available.
		// This seems to handle JetBrains issues.
		if (xsurface->parent && xsurface->parent->surface
				&& wlr_xwayland_surface_override_redirect_wants_focus(xsurface->parent)) {
			seat_set_focus_surface(seat, xsurface->parent->surface, false);
			return;
		}

		// Restore focus
		struct sway_node *previous = seat_get_focus_inactive(seat, &root->node);
		if (previous) {
			// Hack to get seat to re-focus the return value of get_focus
			seat_set_focus(seat, NULL);
			seat_set_focus(seat, previous);
		}
	}
}

static void unmanaged_handle_request_activate(struct wl_listener *listener, void *data) {
	struct sway_xwayland_unmanaged *surface =
		wl_container_of(listener, surface, request_activate);
	struct wlr_xwayland_surface *xsurface = surface->wlr_xwayland_surface;
	if (xsurface->surface == NULL || !xsurface->surface->mapped) {
		return;
	}
	struct sway_seat *seat = input_manager_current_seat();
	struct sway_container *focus = seat_get_focused_container(seat);
	if (focus && focus->view && focus->view->pid != xsurface->pid) {
		return;
	}

	seat_set_focus_surface(seat, xsurface->surface, false);
}

static void unmanaged_handle_associate(struct wl_listener *listener, void *data) {
	struct sway_xwayland_unmanaged *surface =
		wl_container_of(listener, surface, associate);
	struct wlr_xwayland_surface *xsurface = surface->wlr_xwayland_surface;
	wl_signal_add(&xsurface->surface->events.map, &surface->map);
	surface->map.notify = unmanaged_handle_map;
	wl_signal_add(&xsurface->surface->events.unmap, &surface->unmap);
	surface->unmap.notify = unmanaged_handle_unmap;
}

static void unmanaged_handle_dissociate(struct wl_listener *listener, void *data) {
	struct sway_xwayland_unmanaged *surface =
		wl_container_of(listener, surface, dissociate);
	wl_list_remove(&surface->map.link);
	wl_list_remove(&surface->unmap.link);
}

static void unmanaged_handle_destroy(struct wl_listener *listener, void *data) {
	struct sway_xwayland_unmanaged *surface =
		wl_container_of(listener, surface, destroy);
	wl_list_remove(&surface->request_configure.link);
	wl_list_remove(&surface->associate.link);
	wl_list_remove(&surface->dissociate.link);
	wl_list_remove(&surface->destroy.link);
	wl_list_remove(&surface->override_redirect.link);
	wl_list_remove(&surface->request_activate.link);
	free(surface);
}

static void handle_map(struct wl_listener *listener, void *data);
static void handle_associate(struct wl_listener *listener, void *data);

struct sway_xwayland_view *create_xwayland_view(struct wlr_xwayland_surface *xsurface);

static void unmanaged_handle_override_redirect(struct wl_listener *listener, void *data) {
	struct sway_xwayland_unmanaged *surface =
		wl_container_of(listener, surface, override_redirect);
	struct wlr_xwayland_surface *xsurface = surface->wlr_xwayland_surface;

	bool associated = xsurface->surface != NULL;
	bool mapped = associated && xsurface->surface->mapped;
	if (mapped) {
		unmanaged_handle_unmap(&surface->unmap, NULL);
	}
	if (associated) {
		unmanaged_handle_dissociate(&surface->dissociate, NULL);
	}

	unmanaged_handle_destroy(&surface->destroy, NULL);
	xsurface->data = NULL;

	struct sway_xwayland_view *xwayland_view = create_xwayland_view(xsurface);
	if (associated) {
		handle_associate(&xwayland_view->associate, NULL);
	}
	if (mapped) {
		handle_map(&xwayland_view->map, xsurface);
	}
}

static struct sway_xwayland_unmanaged *create_unmanaged(
		struct wlr_xwayland_surface *xsurface) {
	struct sway_xwayland_unmanaged *surface =
		calloc(1, sizeof(struct sway_xwayland_unmanaged));
	if (surface == NULL) {
		sway_log(SWAY_ERROR, "Allocation failed");
		return NULL;
	}

	surface->wlr_xwayland_surface = xsurface;

	wl_signal_add(&xsurface->events.request_configure,
		&surface->request_configure);
	surface->request_configure.notify = unmanaged_handle_request_configure;
	wl_signal_add(&xsurface->events.associate, &surface->associate);
	surface->associate.notify = unmanaged_handle_associate;
	wl_signal_add(&xsurface->events.dissociate, &surface->dissociate);
	surface->dissociate.notify = unmanaged_handle_dissociate;
	wl_signal_add(&xsurface->events.destroy, &surface->destroy);
	surface->destroy.notify = unmanaged_handle_destroy;
	wl_signal_add(&xsurface->events.set_override_redirect, &surface->override_redirect);
	surface->override_redirect.notify = unmanaged_handle_override_redirect;
	wl_signal_add(&xsurface->events.request_activate, &surface->request_activate);
	surface->request_activate.notify = unmanaged_handle_request_activate;

	return surface;
}

static struct sway_xwayland_view *xwayland_view_from_view(
		struct sway_view *view) {
	if (!sway_assert(view->type == SWAY_VIEW_XWAYLAND,
			"Expected xwayland view")) {
		return NULL;
	}
	return (struct sway_xwayland_view *)view;
}

static const char *get_string_prop(struct sway_view *view, enum sway_view_prop prop) {
	if (xwayland_view_from_view(view) == NULL) {
		return NULL;
	}
	switch (prop) {
	case VIEW_PROP_TITLE:
		return view->wlr_xwayland_surface->title;
	case VIEW_PROP_CLASS:
		return view->wlr_xwayland_surface->class;
	case VIEW_PROP_INSTANCE:
		return view->wlr_xwayland_surface->instance;
	case VIEW_PROP_WINDOW_ROLE:
		return view->wlr_xwayland_surface->role;
	default:
		return NULL;
	}
}

static uint32_t get_int_prop(struct sway_view *view, enum sway_view_prop prop) {
	if (xwayland_view_from_view(view) == NULL) {
		return 0;
	}
	switch (prop) {
	case VIEW_PROP_X11_WINDOW_ID:
		return view->wlr_xwayland_surface->window_id;
	case VIEW_PROP_X11_PARENT_ID:
		if (view->wlr_xwayland_surface->parent) {
			return view->wlr_xwayland_surface->parent->window_id;
		}
		return 0;
	case VIEW_PROP_WINDOW_TYPE:
		if (view->wlr_xwayland_surface->window_type_len == 0) {
			return 0;
		}
		return view->wlr_xwayland_surface->window_type[0];
	default:
		return 0;
	}
}

static uint32_t configure(struct sway_view *view, double lx, double ly, int width,
		int height) {
	struct sway_xwayland_view *xwayland_view = xwayland_view_from_view(view);
	if (xwayland_view == NULL) {
		return 0;
	}
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;

	wlr_xwayland_surface_configure(xsurface, lx, ly, width, height);

	// xwayland doesn't give us a serial for the configure
	return 0;
}

static void set_activated(struct sway_view *view, bool activated) {
	if (xwayland_view_from_view(view) == NULL) {
		return;
	}
	struct wlr_xwayland_surface *surface = view->wlr_xwayland_surface;

	if (activated && surface->minimized) {
		wlr_xwayland_surface_set_minimized(surface, false);
	}

	wlr_xwayland_surface_activate(surface, activated);
}

static void set_tiled(struct sway_view *view, bool tiled) {
	if (xwayland_view_from_view(view) == NULL) {
		return;
	}
	struct wlr_xwayland_surface *surface = view->wlr_xwayland_surface;
	wlr_xwayland_surface_set_maximized(surface, tiled, tiled);
}

static void set_fullscreen(struct sway_view *view, bool fullscreen) {
	if (xwayland_view_from_view(view) == NULL) {
		return;
	}
	struct wlr_xwayland_surface *surface = view->wlr_xwayland_surface;
	wlr_xwayland_surface_set_fullscreen(surface, fullscreen);
}

static bool wants_floating(struct sway_view *view) {
	if (xwayland_view_from_view(view) == NULL) {
		return false;
	}
	struct wlr_xwayland_surface *surface = view->wlr_xwayland_surface;
	struct sway_xwayland *xwayland = &server.xwayland;

	if (surface->modal || surface->parent) {
		return true;
	}

	for (size_t i = 0; i < surface->window_type_len; ++i) {
		xcb_atom_t type = surface->window_type[i];
		if (type == xwayland->atoms[NET_WM_WINDOW_TYPE_DIALOG] ||
				type == xwayland->atoms[NET_WM_WINDOW_TYPE_UTILITY] ||
				type == xwayland->atoms[NET_WM_WINDOW_TYPE_TOOLBAR] ||
				type == xwayland->atoms[NET_WM_WINDOW_TYPE_SPLASH]) {
			return true;
		}
	}

	xcb_size_hints_t *size_hints = surface->size_hints;
	if (size_hints != NULL &&
			size_hints->min_width > 0 && size_hints->min_height > 0 &&
			(size_hints->max_width == size_hints->min_width ||
			size_hints->max_height == size_hints->min_height)) {
		return true;
	}

	return false;
}

static void handle_set_decorations(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, set_decorations);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;

	bool csd = xsurface->decorations != WLR_XWAYLAND_SURFACE_DECORATIONS_ALL;
	view_update_csd_from_client(view, csd);
}

static bool is_transient_for(struct sway_view *child,
		struct sway_view *ancestor) {
	if (xwayland_view_from_view(child) == NULL) {
		return false;
	}
	struct wlr_xwayland_surface *surface = child->wlr_xwayland_surface;
	while (surface) {
		if (surface->parent == ancestor->wlr_xwayland_surface) {
			return true;
		}
		surface = surface->parent;
	}
	return false;
}

static void _close(struct sway_view *view) {
	if (xwayland_view_from_view(view) == NULL) {
		return;
	}
	wlr_xwayland_surface_close(view->wlr_xwayland_surface);
}

static void destroy(struct sway_view *view) {
	struct sway_xwayland_view *xwayland_view = xwayland_view_from_view(view);
	if (xwayland_view == NULL) {
		return;
	}
	free(xwayland_view);
}

static void get_constraints(struct sway_view *view, double *min_width,
		double *max_width, double *min_height, double *max_height) {
	struct wlr_xwayland_surface *surface = view->wlr_xwayland_surface;
	xcb_size_hints_t *size_hints = surface->size_hints;

	if (size_hints == NULL) {
		*min_width = DBL_MIN;
		*max_width = DBL_MAX;
		*min_height = DBL_MIN;
		*max_height = DBL_MAX;
		return;
	}

	*min_width = size_hints->min_width > 0 ? size_hints->min_width : DBL_MIN;
	*max_width = size_hints->max_width > 0 ? size_hints->max_width : DBL_MAX;
	*min_height = size_hints->min_height > 0 ? size_hints->min_height : DBL_MIN;
	*max_height = size_hints->max_height > 0 ? size_hints->max_height : DBL_MAX;
}

static const struct sway_view_impl view_impl = {
	.get_constraints = get_constraints,
	.get_string_prop = get_string_prop,
	.get_int_prop = get_int_prop,
	.configure = configure,
	.set_activated = set_activated,
	.set_tiled = set_tiled,
	.set_fullscreen = set_fullscreen,
	.wants_floating = wants_floating,
	.is_transient_for = is_transient_for,
	.close = _close,
	.destroy = destroy,
};

static void handle_commit(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, commit);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;
	struct wlr_surface_state *state = &xsurface->surface->current;

	struct wlr_box new_geo = {0};
	new_geo.width = state->width;
	new_geo.height = state->height;

	bool new_size = new_geo.width != view->geometry.width ||
			new_geo.height != view->geometry.height;

	if (new_size) {
		// The client changed its surface size in this commit. For floating
		// containers, we resize the container to match. For tiling containers,
		// we only recenter the surface.
		memcpy(&view->geometry, &new_geo, sizeof(struct wlr_box));
		if (container_is_floating(view->container)) {
			view_update_size(view);
			transaction_commit_dirty_client();
		}

		view_center_and_clip_surface(view);
	}

	if (view->container->node.instruction) {
		bool successful = transaction_notify_view_ready_by_geometry(view,
				xsurface->x, xsurface->y, state->width, state->height);

		// If we saved the view and this commit isn't what we're looking for
		// that means the user will never actually see the buffers submitted to
		// us here. Just send frame done events to these surfaces so they can
		// commit another time for us.
		if (view->saved_surface_tree && !successful) {
			view_send_frame_done(view);
		}
	}
}

static void handle_destroy(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, destroy);
	struct sway_view *view = &xwayland_view->view;

	if (view->surface) {
		view_unmap(view);
		wl_list_remove(&xwayland_view->commit.link);
	}

	xwayland_view->view.wlr_xwayland_surface = NULL;

	wl_list_remove(&xwayland_view->destroy.link);
	wl_list_remove(&xwayland_view->request_configure.link);
	wl_list_remove(&xwayland_view->request_fullscreen.link);
	wl_list_remove(&xwayland_view->request_minimize.link);
	wl_list_remove(&xwayland_view->request_move.link);
	wl_list_remove(&xwayland_view->request_resize.link);
	wl_list_remove(&xwayland_view->request_activate.link);
	wl_list_remove(&xwayland_view->request_close.link);
	wl_list_remove(&xwayland_view->set_title.link);
	wl_list_remove(&xwayland_view->set_class.link);
	wl_list_remove(&xwayland_view->set_role.link);
	wl_list_remove(&xwayland_view->set_startup_id.link);
	wl_list_remove(&xwayland_view->set_window_type.link);
	wl_list_remove(&xwayland_view->set_hints.link);
	wl_list_remove(&xwayland_view->set_decorations.link);
	wl_list_remove(&xwayland_view->associate.link);
	wl_list_remove(&xwayland_view->dissociate.link);
	wl_list_remove(&xwayland_view->override_redirect.link);
	wl_list_remove(&xwayland_view->map_request.link);
	view_begin_destroy(&xwayland_view->view);
}

static void handle_unmap(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, unmap);
	struct sway_view *view = &xwayland_view->view;

	if (!sway_assert(view->surface, "Cannot unmap unmapped view")) {
		return;
	}

	wl_list_remove(&xwayland_view->commit.link);
	wl_list_remove(&xwayland_view->surface_tree_destroy.link);

	wlr_scene_node_destroy(&xwayland_view->image_capture_scene_surface->buffer->node);
	xwayland_view->image_capture_scene_surface = NULL;

	if (xwayland_view->surface_tree) {
		wlr_scene_node_destroy(&xwayland_view->surface_tree->node);
		xwayland_view->surface_tree = NULL;
	}

	// A withdrawn window has no desktop
	struct sway_xwayland *xwayland = &server.xwayland;
	xcb_connection_t *xcb_conn =
		wlr_xwayland_get_xwm_connection(xwayland->wlr_xwayland);
	if (xwayland_view->desktop_published && xcb_conn) {
		xcb_void_cookie_t cookie = xcb_delete_property_checked(xcb_conn,
			view->wlr_xwayland_surface->window_id,
			xwayland->atoms[NET_WM_DESKTOP]);
		xcb_discard_reply(xcb_conn, cookie.sequence);
		xcb_flush(xcb_conn);
	}
	xwayland_view->desktop_published = false;
	xwayland_view->initial_desktop_set = false;

	view_unmap(view);
}

static void handle_surface_tree_destroy(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view = wl_container_of(listener, xwayland_view,
		surface_tree_destroy);
	xwayland_view->surface_tree = NULL;
}

static void handle_map(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, map);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;

	view->natural_width = xsurface->width;
	view->natural_height = xsurface->height;

	// Wire up the commit listener here, because xwayland map/unmap can change
	// the underlying wlr_surface
	wl_signal_add(&xsurface->surface->events.commit, &xwayland_view->commit);
	xwayland_view->commit.notify = handle_commit;

	// Put it back into the tree
	view_map(view, xsurface->surface, xsurface->fullscreen, NULL, false);

	xwayland_view->surface_tree = wlr_scene_subsurface_tree_create(
		xwayland_view->view.content_tree, xsurface->surface);

	if (xwayland_view->surface_tree) {
		xwayland_view->surface_tree_destroy.notify = handle_surface_tree_destroy;
		wl_signal_add(&xwayland_view->surface_tree->node.events.destroy,
			&xwayland_view->surface_tree_destroy);
	}

	xwayland_view->image_capture_scene_surface =
		wlr_scene_surface_create(&xwayland_view->view.image_capture_scene->tree, xsurface->surface);

	transaction_commit_dirty();
}

static void handle_dissociate(struct wl_listener *listener, void *data);

static void handle_override_redirect(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, override_redirect);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;

	bool associated = xsurface->surface != NULL;
	bool mapped = associated && xsurface->surface->mapped;
	if (mapped) {
		handle_unmap(&xwayland_view->unmap, NULL);
	}
	if (associated) {
		handle_dissociate(&xwayland_view->dissociate, NULL);
	}

	handle_destroy(&xwayland_view->destroy, view);
	xsurface->data = NULL;

	struct sway_xwayland_unmanaged *unmanaged = create_unmanaged(xsurface);
	if (associated) {
		unmanaged_handle_associate(&unmanaged->associate, NULL);
	}
	if (mapped) {
		unmanaged_handle_map(&unmanaged->map, xsurface);
	}
}

static void handle_request_configure(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, request_configure);
	struct wlr_xwayland_surface_configure_event *ev = data;
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;
	if (xsurface->surface == NULL || !xsurface->surface->mapped) {
		wlr_xwayland_surface_configure(xsurface, ev->x, ev->y,
			ev->width, ev->height);
		return;
	}
	if (container_is_floating(view->container)) {
		// Respect minimum and maximum sizes
		view->natural_width = ev->width;
		view->natural_height = ev->height;
		container_floating_resize_and_center(view->container);

		configure(view, view->container->pending.content_x,
				view->container->pending.content_y,
				view->container->pending.content_width,
				view->container->pending.content_height);
		node_set_dirty(&view->container->node);
	} else {
		configure(view, view->container->current.content_x,
				view->container->current.content_y,
				view->container->current.content_width,
				view->container->current.content_height);
	}
}

static void handle_request_fullscreen(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, request_fullscreen);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;
	if (xsurface->surface == NULL || !xsurface->surface->mapped) {
		return;
	}
	container_set_fullscreen(view->container, xsurface->fullscreen);

	arrange_root();
	transaction_commit_dirty();
}

static void handle_request_minimize(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, request_minimize);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;
	if (xsurface->surface == NULL || !xsurface->surface->mapped) {
		return;
	}

	struct wlr_xwayland_minimize_event *e = data;
	struct sway_seat *seat = input_manager_current_seat();
	bool focused = seat_get_focus(seat) == &view->container->node;
	wlr_xwayland_surface_set_minimized(xsurface, !focused && e->minimize);
}

static void handle_request_move(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, request_move);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;
	if (xsurface->surface == NULL || !xsurface->surface->mapped) {
		return;
	}
	if (!container_is_floating(view->container) ||
			view->container->pending.fullscreen_mode) {
		return;
	}
	struct sway_seat *seat = input_manager_current_seat();
	seatop_begin_move_floating(seat, view->container);
}

static void handle_request_resize(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, request_resize);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;
	if (xsurface->surface == NULL || !xsurface->surface->mapped) {
		return;
	}
	if (!container_is_floating(view->container)) {
		return;
	}
	struct wlr_xwayland_resize_event *e = data;
	struct sway_seat *seat = input_manager_current_seat();
	seatop_begin_resize_floating(seat, view->container, e->edges);
}

static void handle_request_activate(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, request_activate);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;
	if (xsurface->surface == NULL || !xsurface->surface->mapped) {
		return;
	}
	view_request_activate(view, NULL);

	transaction_commit_dirty();
}

static void handle_request_close(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, request_close);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;

	if (xsurface->surface == NULL || !xsurface->surface->mapped) {
		return;
	}

	view_close(view);
}

static void handle_set_title(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, set_title);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;
	if (xsurface->surface == NULL || !xsurface->surface->mapped) {
		return;
	}
	view_update_title(view, false);
	view_execute_criteria(view);
	transaction_commit_dirty();
}

static void handle_set_class(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, set_class);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;
	if (xsurface->surface == NULL || !xsurface->surface->mapped) {
		return;
	}
	view_execute_criteria(view);
	transaction_commit_dirty();
}

static void handle_set_role(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, set_role);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;
	if (xsurface->surface == NULL || !xsurface->surface->mapped) {
		return;
	}
	view_execute_criteria(view);
	transaction_commit_dirty();
}

static void handle_set_startup_id(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, set_startup_id);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;
	if (xsurface->startup_id == NULL) {
		return;
	}

	struct wlr_xdg_activation_token_v1 *token =
		wlr_xdg_activation_v1_find_token(
				server.xdg_activation_v1, xsurface->startup_id);
	if (token == NULL) {
		// Tried to activate with an unknown or expired token
		return;
	}

	struct launcher_ctx *ctx = token->data;
	if (token->data == NULL) {
		// TODO: support external launchers in X
		return;
	}
	view_assign_ctx(view, ctx);
}

static void handle_set_window_type(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, set_window_type);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;
	if (xsurface->surface == NULL || !xsurface->surface->mapped) {
		return;
	}
	view_execute_criteria(view);
	transaction_commit_dirty();
}

static void handle_set_hints(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, set_hints);
	struct sway_view *view = &xwayland_view->view;
	struct wlr_xwayland_surface *xsurface = view->wlr_xwayland_surface;
	if (xsurface->surface == NULL || !xsurface->surface->mapped) {
		return;
	}
	const bool hints_urgency = xsurface->hints &&
		xcb_icccm_wm_hints_get_urgency(xsurface->hints);
	if (!hints_urgency && view->urgent_timer) {
		// The view is in the timeout period. We'll ignore the request to
		// unset urgency so that the view remains urgent until the timer clears
		// it.
		return;
	}
	if (view->allow_request_urgent) {
		view_set_urgent(view, hints_urgency);
	}
}

static void handle_associate(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, associate);
	struct wlr_xwayland_surface *xsurface =
		xwayland_view->view.wlr_xwayland_surface;
	wl_signal_add(&xsurface->surface->events.unmap, &xwayland_view->unmap);
	xwayland_view->unmap.notify = handle_unmap;
	wl_signal_add(&xsurface->surface->events.map, &xwayland_view->map);
	xwayland_view->map.notify = handle_map;
}

static void handle_dissociate(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, dissociate);
	wl_list_remove(&xwayland_view->map.link);
	wl_list_remove(&xwayland_view->unmap.link);
}

static void handle_map_request(struct wl_listener *listener, void *data) {
	struct sway_xwayland_view *xwayland_view =
		wl_container_of(listener, xwayland_view, map_request);
	xwayland_view->initial_desktop_set = false;

	// The client may have named its desktop before asking to be mapped. This
	// signal is emitted from the X window manager's event loop: events that
	// arrive while waiting for the reply are queued by XCB and handled by
	// that loop once this returns.
	struct sway_xwayland *xwayland = &server.xwayland;
	xcb_connection_t *xcb_conn =
		wlr_xwayland_get_xwm_connection(xwayland->wlr_xwayland);
	if (!xcb_conn || xwayland->root == XCB_WINDOW_NONE) {
		return;
	}
	xcb_get_property_cookie_t cookie = xcb_get_property(xcb_conn, 0,
		xwayland_view->view.wlr_xwayland_surface->window_id,
		xwayland->atoms[NET_WM_DESKTOP], XCB_ATOM_CARDINAL, 0, 1);
	xcb_get_property_reply_t *reply =
		xcb_get_property_reply(xcb_conn, cookie, NULL);
	if (reply && reply->type == XCB_ATOM_CARDINAL && reply->format == 32 &&
			xcb_get_property_value_length(reply) >= (int)sizeof(uint32_t)) {
		xwayland_view->initial_desktop =
			*(uint32_t *)xcb_get_property_value(reply);
		xwayland_view->initial_desktop_set = true;
	}
	free(reply);
}

struct sway_view *view_from_wlr_xwayland_surface(
		struct wlr_xwayland_surface *xsurface) {
	return xsurface->data;
}

struct sway_xwayland_view *create_xwayland_view(struct wlr_xwayland_surface *xsurface) {
	sway_log(SWAY_DEBUG, "New xwayland surface title='%s' class='%s'",
		xsurface->title, xsurface->class);

	struct sway_xwayland_view *xwayland_view =
		calloc(1, sizeof(struct sway_xwayland_view));
	if (!sway_assert(xwayland_view, "Failed to allocate view")) {
		return NULL;
	}

	if (!view_init(&xwayland_view->view, SWAY_VIEW_XWAYLAND, &view_impl)) {
		free(xwayland_view);
		return NULL;
	}
	xwayland_view->view.wlr_xwayland_surface = xsurface;

	wl_signal_add(&xsurface->events.destroy, &xwayland_view->destroy);
	xwayland_view->destroy.notify = handle_destroy;

	wl_signal_add(&xsurface->events.request_configure,
		&xwayland_view->request_configure);
	xwayland_view->request_configure.notify = handle_request_configure;

	wl_signal_add(&xsurface->events.request_fullscreen,
		&xwayland_view->request_fullscreen);
	xwayland_view->request_fullscreen.notify = handle_request_fullscreen;

	wl_signal_add(&xsurface->events.request_minimize,
		&xwayland_view->request_minimize);
	xwayland_view->request_minimize.notify = handle_request_minimize;

	wl_signal_add(&xsurface->events.request_activate,
		&xwayland_view->request_activate);
	xwayland_view->request_activate.notify = handle_request_activate;

	wl_signal_add(&xsurface->events.request_close,
		&xwayland_view->request_close);
	xwayland_view->request_close.notify = handle_request_close;

	wl_signal_add(&xsurface->events.request_move,
		&xwayland_view->request_move);
	xwayland_view->request_move.notify = handle_request_move;

	wl_signal_add(&xsurface->events.request_resize,
		&xwayland_view->request_resize);
	xwayland_view->request_resize.notify = handle_request_resize;

	wl_signal_add(&xsurface->events.set_title, &xwayland_view->set_title);
	xwayland_view->set_title.notify = handle_set_title;

	wl_signal_add(&xsurface->events.set_class, &xwayland_view->set_class);
	xwayland_view->set_class.notify = handle_set_class;

	wl_signal_add(&xsurface->events.set_role, &xwayland_view->set_role);
	xwayland_view->set_role.notify = handle_set_role;

	wl_signal_add(&xsurface->events.set_startup_id,
			&xwayland_view->set_startup_id);
	xwayland_view->set_startup_id.notify = handle_set_startup_id;

	wl_signal_add(&xsurface->events.set_window_type,
			&xwayland_view->set_window_type);
	xwayland_view->set_window_type.notify = handle_set_window_type;

	wl_signal_add(&xsurface->events.set_hints, &xwayland_view->set_hints);
	xwayland_view->set_hints.notify = handle_set_hints;

	wl_signal_add(&xsurface->events.set_decorations,
			&xwayland_view->set_decorations);
	xwayland_view->set_decorations.notify = handle_set_decorations;

	wl_signal_add(&xsurface->events.associate, &xwayland_view->associate);
	xwayland_view->associate.notify = handle_associate;

	wl_signal_add(&xsurface->events.dissociate, &xwayland_view->dissociate);
	xwayland_view->dissociate.notify = handle_dissociate;

	wl_signal_add(&xsurface->events.set_override_redirect,
			&xwayland_view->override_redirect);
	xwayland_view->override_redirect.notify = handle_override_redirect;

	wl_signal_add(&xsurface->events.map_request, &xwayland_view->map_request);
	xwayland_view->map_request.notify = handle_map_request;

	xsurface->data = xwayland_view;

	return xwayland_view;
}

void handle_xwayland_surface(struct wl_listener *listener, void *data) {
	struct wlr_xwayland_surface *xsurface = data;

	if (xsurface->override_redirect) {
		sway_log(SWAY_DEBUG, "New xwayland unmanaged surface");
		create_unmanaged(xsurface);
		return;
	}

	create_xwayland_view(xsurface);
}

static int output_position_cmp(const void *a, const void *b) {
	const struct sway_output *output_a = *(struct sway_output *const *)a;
	const struct sway_output *output_b = *(struct sway_output *const *)b;
	if (output_a->lx != output_b->lx) {
		return output_a->lx < output_b->lx ? -1 : 1;
	}
	if (output_a->ly != output_b->ly) {
		return output_a->ly < output_b->ly ? -1 : 1;
	}
	return 0;
}

/**
 * The EWMH desktops: every workspace, ordered by the layout position of its
 * output (left to right, then top to bottom), and within an output in the
 * output's own (IPC) order.
 */
static list_t *desktops_create(void) {
	list_t *outputs = create_list();
	list_cat(outputs, root->outputs);
	list_stable_sort(outputs, output_position_cmp);

	list_t *desktops = create_list();
	for (int i = 0; i < outputs->length; ++i) {
		struct sway_output *output = outputs->items[i];
		list_cat(desktops, output->workspaces);
	}
	list_free(outputs);
	return desktops;
}

struct sway_workspace *xwayland_view_initial_workspace(struct sway_view *view,
		bool *all_desktops) {
	struct sway_xwayland_view *xwayland_view = xwayland_view_from_view(view);
	if (!xwayland_view || !xwayland_view->initial_desktop_set) {
		return NULL;
	}
	uint32_t index = xwayland_view->initial_desktop;
	if (index == NET_WM_DESKTOP_ALL) {
		*all_desktops = true;
		return NULL;
	}

	list_t *desktops = desktops_create();
	struct sway_workspace *ws = NULL;
	if (index < (uint32_t)desktops->length) {
		ws = desktops->items[index];
	} else {
		sway_log(SWAY_DEBUG, "Ignoring unknown initial desktop %u of X11 "
			"window 0x%x", index, view->wlr_xwayland_surface->window_id);
	}
	list_free(desktops);
	return ws;
}

static void publish_root_desktops(struct sway_xwayland *xwayland,
		xcb_connection_t *xcb_conn, list_t *desktops) {
	uint32_t count = desktops->length;
	size_t names_len = 0;
	for (int i = 0; i < desktops->length; ++i) {
		struct sway_workspace *ws = desktops->items[i];
		names_len += strlen(ws->name) + 1;
	}
	char *names = malloc(names_len + 1);
	uint32_t *viewport = malloc(sizeof(uint32_t) * (2 * count + 1));
	if (!names || !viewport) {
		sway_log(SWAY_ERROR, "Unable to allocate EWMH desktop properties");
		free(names);
		free(viewport);
		return;
	}
	char *name = names;
	for (int i = 0; i < desktops->length; ++i) {
		struct sway_workspace *ws = desktops->items[i];
		size_t len = strlen(ws->name) + 1;
		memcpy(name, ws->name, len);
		name += len;
		struct sway_output *output = ws->output;
		viewport[2 * i] = output->lx;
		viewport[2 * i + 1] = output->ly;
	}

	struct sway_seat *seat = input_manager_current_seat();
	struct sway_workspace *focus = seat_get_focused_workspace(seat);
	int current = focus ? list_find(desktops, focus) : -1;

	bool published = xwayland->desktops.published;
	if (!published || xwayland->desktops.count != count) {
		xcb_change_property(xcb_conn, XCB_PROP_MODE_REPLACE, xwayland->root,
			xwayland->atoms[NET_NUMBER_OF_DESKTOPS], XCB_ATOM_CARDINAL, 32,
			1, &count);
	}
	if (!published || xwayland->desktops.names_len != names_len ||
			memcmp(xwayland->desktops.names, names, names_len) != 0) {
		xcb_change_property(xcb_conn, XCB_PROP_MODE_REPLACE, xwayland->root,
			xwayland->atoms[NET_DESKTOP_NAMES], xwayland->atoms[UTF8_STRING],
			8, names_len, names);
	}
	if (!published || xwayland->desktops.count != count ||
			memcmp(xwayland->desktops.viewport, viewport,
				sizeof(uint32_t) * 2 * count) != 0) {
		xcb_change_property(xcb_conn, XCB_PROP_MODE_REPLACE, xwayland->root,
			xwayland->atoms[NET_DESKTOP_VIEWPORT], XCB_ATOM_CARDINAL, 32,
			2 * count, viewport);
	}
	if (current >= 0 && (!published ||
			xwayland->desktops.current != (uint32_t)current)) {
		uint32_t value = current;
		xcb_change_property(xcb_conn, XCB_PROP_MODE_REPLACE, xwayland->root,
			xwayland->atoms[NET_CURRENT_DESKTOP], XCB_ATOM_CARDINAL, 32,
			1, &value);
		xwayland->desktops.current = value;
	}

	free(xwayland->desktops.names);
	free(xwayland->desktops.viewport);
	xwayland->desktops.published = true;
	xwayland->desktops.count = count;
	xwayland->desktops.names = names;
	xwayland->desktops.names_len = names_len;
	xwayland->desktops.viewport = viewport;
}

struct window_desktops_data {
	struct sway_xwayland *xwayland;
	xcb_connection_t *xcb_conn;
	list_t *desktops;
};

static void publish_window_desktop(struct sway_container *con, void *data) {
	struct window_desktops_data *update = data;
	if (!con->view || con->view->type != SWAY_VIEW_XWAYLAND) {
		return;
	}
	struct sway_xwayland_view *xwayland_view = xwayland_view_from_view(con->view);

	uint32_t desktop;
	if (container_is_scratchpad_hidden_or_child(con) ||
			container_is_sticky_or_child(con)) {
		desktop = NET_WM_DESKTOP_ALL;
	} else {
		int index = list_find(update->desktops, con->pending.workspace);
		if (index < 0) {
			// Saved workspace, without an output
			return;
		}
		desktop = index;
	}
	if (xwayland_view->desktop_published && xwayland_view->desktop == desktop) {
		return;
	}

	// The client may have destroyed its window already; ignore the error
	xcb_void_cookie_t cookie = xcb_change_property_checked(update->xcb_conn,
		XCB_PROP_MODE_REPLACE, con->view->wlr_xwayland_surface->window_id,
		update->xwayland->atoms[NET_WM_DESKTOP], XCB_ATOM_CARDINAL, 32,
		1, &desktop);
	xcb_discard_reply(update->xcb_conn, cookie.sequence);
	xwayland_view->desktop_published = true;
	xwayland_view->desktop = desktop;
}

static void update_desktops(void *data) {
	struct sway_xwayland *xwayland = data;
	xwayland->desktops_idle = NULL;

	xcb_connection_t *xcb_conn =
		wlr_xwayland_get_xwm_connection(xwayland->wlr_xwayland);
	if (!xcb_conn || xwayland->root == XCB_WINDOW_NONE) {
		return;
	}

	list_t *desktops = desktops_create();
	publish_root_desktops(xwayland, xcb_conn, desktops);
	struct window_desktops_data update = {
		.xwayland = xwayland,
		.xcb_conn = xcb_conn,
		.desktops = desktops,
	};
	root_for_each_container(publish_window_desktop, &update);
	list_free(desktops);

	xcb_flush(xcb_conn);
}

void xwayland_schedule_desktops_update(void) {
	struct sway_xwayland *xwayland = &server.xwayland;
	if (!xwayland->wlr_xwayland || xwayland->root == XCB_WINDOW_NONE ||
			xwayland->desktops_idle) {
		return;
	}
	xwayland->desktops_idle = wl_event_loop_add_idle(server.wl_event_loop,
		update_desktops, xwayland);
}

void xwayland_desktops_finish(struct sway_xwayland *xwayland) {
	if (xwayland->desktops_idle) {
		wl_event_source_remove(xwayland->desktops_idle);
		xwayland->desktops_idle = NULL;
	}
	free(xwayland->desktops.names);
	free(xwayland->desktops.viewport);
	xwayland->desktops.names = NULL;
	xwayland->desktops.viewport = NULL;
	xwayland->desktops.published = false;
	xwayland->root = XCB_WINDOW_NONE;
}

static void desktops_init(struct sway_xwayland *xwayland) {
	xwayland_desktops_finish(xwayland);

	xcb_connection_t *xcb_conn =
		wlr_xwayland_get_xwm_connection(xwayland->wlr_xwayland);
	if (!xcb_conn) {
		return;
	}
	for (size_t i = NET_SUPPORTED; i < ATOM_LAST; i++) {
		if (xwayland->atoms[i] == XCB_ATOM_NONE) {
			return;
		}
	}

	xcb_screen_iterator_t screens = xcb_setup_roots_iterator(xcb_get_setup(xcb_conn));
	xwayland->root = screens.data->root;

	// Advertise the desktop hints next to those of the X window manager
	xcb_atom_t supported[] = {
		xwayland->atoms[NET_NUMBER_OF_DESKTOPS],
		xwayland->atoms[NET_DESKTOP_NAMES],
		xwayland->atoms[NET_CURRENT_DESKTOP],
		xwayland->atoms[NET_DESKTOP_VIEWPORT],
		xwayland->atoms[NET_WM_DESKTOP],
	};
	xcb_change_property(xcb_conn, XCB_PROP_MODE_APPEND, xwayland->root,
		xwayland->atoms[NET_SUPPORTED], XCB_ATOM_ATOM, 32,
		sizeof(supported) / sizeof(supported[0]), supported);
	xcb_flush(xcb_conn);

	xwayland_schedule_desktops_update();
}

static void handle_request_current_desktop(uint32_t index) {
	list_t *desktops = desktops_create();
	if (index < (uint32_t)desktops->length) {
		struct sway_workspace *ws = desktops->items[index];
		sway_log(SWAY_DEBUG, "X11 client switches to desktop %u (workspace %s)",
			index, ws->name);
		workspace_switch(ws);
		seat_consider_warp_to_focus(input_manager_current_seat());
		transaction_commit_dirty();
	} else {
		sway_log(SWAY_DEBUG, "Ignoring X11 request for unknown desktop %u",
			index);
	}
	list_free(desktops);
}

static bool container_has_x11_window(struct sway_container *con, void *data) {
	xcb_window_t *window = data;
	return con->view && con->view->type == SWAY_VIEW_XWAYLAND &&
		con->view->wlr_xwayland_surface->window_id == *window;
}

/**
 * Make a container that isn't floating floating and sticky, as `floating
 * enable` and `sticky enable` do. Only the container's own floating state
 * counts: a tiled container inside a floating one leaves it and floats on its
 * own, while the rest of the floating container stays as it was.
 */
static void container_make_sticky(struct sway_container *con) {
	struct sway_workspace *ws = con->pending.workspace;
	container_set_floating(con, true);
	con->is_sticky = true;
	arrange_workspace(ws);

	// Sticky containers show on the workspace their output displays
	struct sway_workspace *active = output_get_active_workspace(ws->output);
	if (active && active != ws) {
		container_detach(con);
		workspace_add_floating(active, con);
		container_handle_fullscreen_reparent(con);
		arrange_workspace(active);
		workspace_consider_destroy(ws);
	}
}

/**
 * Move a sticky (floating) container to the workspace showing on an output,
 * as `move container to output` does, without changing focus. Nothing
 * happens if the container is on that output already.
 */
static void move_sticky_container(struct sway_container *con,
		struct sway_output *output) {
	struct sway_workspace *old_ws = con->pending.workspace;
	struct sway_workspace *ws =
		output ? output_get_active_workspace(output) : NULL;
	if (!old_ws || !ws || old_ws->output == output) {
		sway_log(SWAY_DEBUG, "Sticky container stays on its output");
		return;
	}
	sway_log(SWAY_DEBUG, "Moving sticky container to workspace %s on "
		"output %s", ws->name, output->wlr_output->name);

	struct sway_seat *seat = input_manager_current_seat();
	struct sway_container *focus = seat_get_focused_container(seat);
	bool had_focus = focus &&
		(focus == con || container_has_ancestor(focus, con));

	container_detach(con);
	workspace_add_floating(ws, con);
	container_handle_fullscreen_reparent(con);
	if (!con->pending.fullscreen_mode) {
		struct wlr_box box, old_box;
		workspace_get_box(ws, &box);
		workspace_get_box(old_ws, &old_box);
		floating_fix_coordinates(con, &old_box, &box);
	}
	if (con->view) {
		ipc_event_window(con, "move");
	}
	workspace_detect_urgent(old_ws);
	workspace_detect_urgent(ws);

	// Focus stays on the workspace it was on
	if (had_focus) {
		seat_set_focus(seat, seat_get_focus_inactive(seat, &old_ws->node));
	}
	arrange_workspace(old_ws);
	arrange_workspace(ws);
	workspace_consider_destroy(old_ws);
}

static void handle_request_wm_desktop(xcb_window_t window, uint32_t index) {
	struct sway_container *con =
		root_find_container(container_has_x11_window, &window);
	if (!con) {
		return;
	}

	if (index == NET_WM_DESKTOP_ALL) {
		// As in i3, only a window that isn't floating yet is turned into a
		// floating, sticky one. A window that already floats (a hidden
		// scratchpad window too) keeps its state: the request is dropped.
		if (container_is_floating(con) ||
				container_is_scratchpad_hidden_or_child(con) ||
				root->outputs->length == 0) {
			sway_log(SWAY_DEBUG, "Ignoring X11 request making window 0x%x "
				"sticky", window);
			return;
		}
		sway_log(SWAY_DEBUG, "X11 client makes window 0x%x sticky", window);
		container_make_sticky(con);
		transaction_commit_dirty();
		return;
	}

	list_t *desktops = desktops_create();
	struct sway_workspace *ws = index < (uint32_t)desktops->length ?
		desktops->items[index] : NULL;
	list_free(desktops);
	if (!ws) {
		sway_log(SWAY_DEBUG, "Ignoring X11 request moving window 0x%x to "
			"unknown desktop %u", window, index);
		return;
	}

	if (container_is_sticky_or_child(con)) {
		// Already on all desktops of its output. As in i3, it stays put
		// unless the desktop is on another output, where it shows on the
		// workspace showing there, still sticky.
		move_sticky_container(container_toplevel_ancestor(con), ws->output);
	} else {
		sway_log(SWAY_DEBUG, "X11 client moves window 0x%x to desktop %u "
			"(workspace %s)", window, index, ws->name);
		struct cmd_results *res = move_container_to_workspace(
			input_manager_current_seat(), con, ws);
		if (res->status != CMD_SUCCESS) {
			sway_log(SWAY_INFO, "Unable to move X11 window 0x%x: %s",
				window, res->error);
		}
		free_cmd_results(res);
	}
	transaction_commit_dirty();
}

bool handle_xwayland_event(struct wlr_xwayland *wlr_xwayland,
		xcb_generic_event_t *event) {
	struct sway_xwayland *xwayland = &server.xwayland;
	if ((event->response_type & ~0x80) != XCB_CLIENT_MESSAGE ||
			xwayland->root == XCB_WINDOW_NONE) {
		return false;
	}
	xcb_client_message_event_t *ev = (xcb_client_message_event_t *)event;
	if (ev->format != 32) {
		return false;
	}
	if (ev->type == xwayland->atoms[NET_CURRENT_DESKTOP]) {
		handle_request_current_desktop(ev->data.data32[0]);
		return true;
	} else if (ev->type == xwayland->atoms[NET_WM_DESKTOP]) {
		handle_request_wm_desktop(ev->window, ev->data.data32[0]);
		return true;
	}
	return false;
}

void handle_xwayland_ready(struct wl_listener *listener, void *data) {
	struct sway_server *server =
		wl_container_of(listener, server, xwayland_ready);
	struct sway_xwayland *xwayland = &server->xwayland;

	xcb_connection_t *xcb_conn = xcb_connect(NULL, NULL);
	int err = xcb_connection_has_error(xcb_conn);
	if (err) {
		sway_log(SWAY_ERROR, "XCB connect failed: %d", err);
		return;
	}

	xcb_intern_atom_cookie_t cookies[ATOM_LAST];
	for (size_t i = 0; i < ATOM_LAST; i++) {
		cookies[i] =
			xcb_intern_atom(xcb_conn, 0, strlen(atom_map[i]), atom_map[i]);
	}
	for (size_t i = 0; i < ATOM_LAST; i++) {
		xcb_generic_error_t *error = NULL;
		xcb_intern_atom_reply_t *reply =
			xcb_intern_atom_reply(xcb_conn, cookies[i], &error);
		if (reply != NULL && error == NULL) {
			xwayland->atoms[i] = reply->atom;
		}
		free(reply);

		if (error != NULL) {
			sway_log(SWAY_ERROR, "could not resolve atom %s, X11 error code %d",
				atom_map[i], error->error_code);
			free(error);
			break;
		}
	}

	xcb_disconnect(xcb_conn);

	desktops_init(xwayland);
}
