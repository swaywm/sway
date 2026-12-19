#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/backend/headless.h>
#include <wlr/backend/multi.h>
#include <wlr/config.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_alpha_modifier_v1.h>
#include <wlr/types/wlr_color_management_v1.h>
#include <wlr/types/wlr_color_representation_v1.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_content_type_v1.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_ext_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_export_dmabuf_v1.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_fixes.h>
#include <wlr/types/wlr_foreign_toplevel_management_v1.h>
#include <wlr/types/wlr_ext_image_capture_source_v1.h>
#include <wlr/types/wlr_ext_image_copy_capture_v1.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_output_management_v1.h>
#include <wlr/types/wlr_output_power_management_v1.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_security_context_v1.h>
#include <wlr/types/wlr_server_decoration.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_tablet_v2.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_foreign_registry.h>
#include <wlr/types/wlr_xdg_foreign_v1.h>
#include <wlr/types/wlr_xdg_foreign_v2.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_toplevel_tag_v1.h>
#include <xf86drm.h>
#include "config.h"
#include "list.h"
#include "log.h"
#include "sway/config.h"
#include "sway/desktop/idle_inhibit_v1.h"
#include "sway/input/input-manager.h"
#include "sway/output.h"
#include "sway/server.h"
#include "sway/input/cursor.h"
#include "sway/tree/root.h"
#include "sway/tree/workspace.h"

#if WLR_HAS_XWAYLAND
#include <wlr/xwayland/shell.h>
#include "sway/xwayland.h"
#endif

#if WLR_HAS_DRM_BACKEND
#include <wlr/types/wlr_drm_lease_v1.h>
#endif

#define SWAY_XDG_SHELL_VERSION 5
#define SWAY_LAYER_SHELL_VERSION 5
#define SWAY_FOREIGN_TOPLEVEL_LIST_VERSION 1
#define SWAY_PRESENTATION_VERSION 2
#define SWAY_XDG_DECORATION_VERSION 2

bool unsupported_gpu_detected = false;

#if WLR_HAS_DRM_BACKEND
static void handle_drm_lease_request(struct wl_listener *listener, void *data) {
	/* We only offer non-desktop outputs, but in the future we might want to do
	 * more logic here. */

	struct wlr_drm_lease_request_v1 *req = data;
	struct wlr_drm_lease_v1 *lease = wlr_drm_lease_request_v1_grant(req);
	if (!lease) {
		sway_log(SWAY_ERROR, "Failed to grant lease request");
		wlr_drm_lease_request_v1_reject(req);
	}
}
#endif

static bool is_privileged(const struct wl_global *global) {
#if WLR_HAS_DRM_BACKEND
	if (server.drm_lease_manager != NULL) {
		struct wlr_drm_lease_device_v1 *drm_lease_dev;
		wl_list_for_each(drm_lease_dev, &server.drm_lease_manager->devices, link) {
			if (drm_lease_dev->global == global) {
				return true;
			}
		}
	}
#endif

	return
		global == server.output_manager_v1->global ||
		global == server.output_power_manager_v1->global ||
		global == server.input_method->global ||
		global == server.foreign_toplevel_list->global ||
		global == server.foreign_toplevel_manager->global ||
		global == server.wlr_data_control_manager_v1->global ||
		global == server.ext_data_control_manager_v1->global ||
		global == server.screencopy_manager_v1->global ||
		global == server.ext_image_copy_capture_manager_v1->global ||
		global == server.export_dmabuf_manager_v1->global ||
		global == server.security_context_manager_v1->global ||
		global == server.gamma_control_manager_v1->global ||
		global == server.layer_shell->global ||
		global == server.session_lock.manager->global ||
		global == server.input->keyboard_shortcuts_inhibit->global ||
		global == server.input->virtual_keyboard->global ||
		global == server.input->virtual_pointer->global ||
		global == server.input->transient_seat_manager->global ||
		global == server.xdg_output_manager_v1->global ||
		global == server.workspace_manager_v1->global;
}

struct security_context_allow {
	char *app_id;
	char *protocol;
};

static void security_context_allow_destroy(
		struct security_context_allow *rule) {
	if (rule == NULL) {
		return;
	}
	free(rule->app_id);
	free(rule->protocol);
	free(rule);
}

bool server_add_security_context_allow(const char *arg) {
	const char *colon = strchr(arg, ':');
	if (colon == NULL || colon == arg || colon[1] == '\0') {
		sway_log(SWAY_ERROR, "Invalid --security-context-allow \"%s\": "
			"expected <app_id>:<protocol>[,<protocol>...]", arg);
		return false;
	}

	size_t app_id_len = colon - arg;
	if (app_id_len == 1 && arg[0] == '*') {
		sway_log(SWAY_ERROR, "Invalid --security-context-allow \"%s\": "
			"wildcards are not supported", arg);
		return false;
	}

	if (server.security_context_allows == NULL) {
		server.security_context_allows = create_list();
		if (server.security_context_allows == NULL) {
			return false;
		}
	}

	const char *proto = colon + 1;
	while (proto != NULL) {
		const char *comma = strchr(proto, ',');
		size_t len = comma != NULL ? (size_t)(comma - proto) : strlen(proto);
		if (len == 0) {
			sway_log(SWAY_ERROR, "Invalid --security-context-allow \"%s\": "
				"empty protocol name", arg);
			return false;
		}
		struct security_context_allow *rule =
			calloc(1, sizeof(struct security_context_allow));
		if (rule == NULL) {
			return false;
		}
		rule->app_id = strndup(arg, app_id_len);
		rule->protocol = strndup(proto, len);
		if (rule->app_id == NULL || rule->protocol == NULL) {
			security_context_allow_destroy(rule);
			return false;
		}
		list_add(server.security_context_allows, rule);
		sway_log(SWAY_DEBUG, "Allowing app id \"%s\" to bind %s",
			rule->app_id, rule->protocol);
		proto = comma != NULL ? comma + 1 : NULL;
	}

	return true;
}

static bool security_context_allows_global(
		const struct wlr_security_context_v1_state *security_context,
		const struct wl_global *global) {
	if (server.security_context_allows == NULL ||
			security_context->app_id == NULL) {
		return false;
	}
	const char *protocol = wl_global_get_interface(global)->name;
	for (int i = 0; i < server.security_context_allows->length; i++) {
		struct security_context_allow *rule =
			server.security_context_allows->items[i];
		if (strcmp(rule->app_id, security_context->app_id) == 0 &&
				strcmp(rule->protocol, protocol) == 0) {
			return true;
		}
	}
	return false;
}

static bool filter_global(const struct wl_client *client,
		const struct wl_global *global, void *data) {
#if WLR_HAS_XWAYLAND
	struct wlr_xwayland *xwayland = server.xwayland.wlr_xwayland;
	if (xwayland && global == xwayland->shell_v1->global) {
		return xwayland->server != NULL && client == xwayland->server->client;
	}
#endif

	// Restrict usage of privileged protocols to unsandboxed clients,
	// except where --security-context-allow names the app id
	const struct wlr_security_context_v1_state *security_context =
		wlr_security_context_manager_v1_lookup_client(
		server.security_context_manager_v1, (struct wl_client *)client);
	if (is_privileged(global)) {
		return security_context == NULL ||
			security_context_allows_global(security_context, global);
	}

	return true;
}

static void detect_proprietary(struct wlr_backend *backend, void *data) {
	int drm_fd = wlr_backend_get_drm_fd(backend);
	if (drm_fd < 0) {
		return;
	}

	drmVersion *version = drmGetVersion(drm_fd);
	if (version == NULL) {
		sway_log(SWAY_ERROR, "drmGetVersion() failed");
		return;
	}

	if (strcmp(version->name, "nvidia-drm") == 0) {
		unsupported_gpu_detected = true;
		sway_log(SWAY_ERROR, "!!! Proprietary Nvidia drivers are in use !!!");
	}

	if (strcmp(version->name, "evdi") == 0) {
		unsupported_gpu_detected = true;
		sway_log(SWAY_ERROR, "!!! Proprietary DisplayLink drivers are in use !!!");
	}

	drmFreeVersion(version);
}

static void do_renderer_recreate(void *data) {
	struct sway_server *server = data;
	server->recreating_renderer = NULL;

	sway_log(SWAY_INFO, "Re-creating renderer after GPU reset");
	struct wlr_renderer *renderer = wlr_renderer_autocreate(server->backend);
	if (renderer == NULL) {
		sway_log(SWAY_ERROR, "Unable to create renderer");
		return;
	}

	struct wlr_allocator *allocator =
		wlr_allocator_autocreate(server->backend, renderer);
	if (allocator == NULL) {
		sway_log(SWAY_ERROR, "Unable to create allocator");
		wlr_renderer_destroy(renderer);
		return;
	}

	struct wlr_renderer *old_renderer = server->renderer;
	struct wlr_allocator *old_allocator = server->allocator;
	server->renderer = renderer;
	server->allocator = allocator;

	wl_list_remove(&server->renderer_lost.link);
	wl_signal_add(&server->renderer->events.lost, &server->renderer_lost);

	wlr_compositor_set_renderer(server->compositor, renderer);

	struct sway_output *output;
	wl_list_for_each(output, &root->all_outputs, link) {
		wlr_output_init_render(output->wlr_output,
			server->allocator, server->renderer);
	}

	wlr_allocator_destroy(old_allocator);
	wlr_renderer_destroy(old_renderer);
}

static void handle_renderer_lost(struct wl_listener *listener, void *data) {
	struct sway_server *server = wl_container_of(listener, server, renderer_lost);

	if (server->recreating_renderer != NULL) {
		sway_log(SWAY_DEBUG, "Re-creation of renderer already scheduled");
		return;
	}

	sway_log(SWAY_INFO, "Scheduling re-creation of renderer after GPU reset");
	server->recreating_renderer = wl_event_loop_add_idle(server->wl_event_loop, do_renderer_recreate, server);
}

static void handle_new_foreign_toplevel_capture_request(struct wl_listener *listener, void *data) {
	struct wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_event *request = data;
	struct sway_view *view = request->toplevel_handle->data;

	if (view->image_capture_source == NULL) {
		view->image_capture_source = wlr_ext_image_capture_source_v1_create_with_scene_node(
			&view->image_capture_scene->tree.node, server.wl_event_loop, server.allocator, server.renderer);
		if (view->image_capture_source == NULL) {
			wl_client_post_no_memory(request->client);
			return;
		}
	}

	wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, view->image_capture_source);
}

static void handle_new_output_capture_request(struct wl_listener *listener, void *data) {
	struct wlr_ext_output_image_capture_source_manager_v1_request_event *request = data;

	struct wlr_ext_image_capture_source_v1 *source =
		wlr_ext_image_capture_source_v1_create_with_raw_output(request->output);
	if (source == NULL) {
		wl_client_post_no_memory(request->client);
		return;
	}

	wlr_ext_output_image_capture_source_manager_v1_request_accept(request, source);
}

bool server_init(struct sway_server *server) {
	sway_log(SWAY_DEBUG, "Initializing Wayland server");
	server->wl_display = wl_display_create();
	if (!server->wl_display) {
		sway_log(SWAY_ERROR, "Failed to create wl_display");
		return false;
	}
	server->wl_event_loop = wl_display_get_event_loop(server->wl_display);

	wl_display_set_global_filter(server->wl_display, filter_global, NULL);
	wl_display_set_default_max_buffer_size(server->wl_display, 1024 * 1024);

	if (!wlr_fixes_create(server->wl_display, 1)) {
		sway_log(SWAY_ERROR, "Failed to create wp_fixes global");
		return false;
	}
	root = root_create(server->wl_display);
	if (!root) {
		sway_log(SWAY_ERROR, "Failed to create root");
		wl_display_destroy(server->wl_display);
		return false;
	}

	server->backend = wlr_backend_autocreate(server->wl_event_loop, &server->session);
	if (!server->backend) {
		sway_log(SWAY_ERROR, "Unable to create backend");
		return false;
	}

	wlr_multi_for_each_backend(server->backend, detect_proprietary, NULL);

	server->renderer = wlr_renderer_autocreate(server->backend);
	if (!server->renderer) {
		sway_log(SWAY_ERROR, "Failed to create renderer");
		return false;
	}

	server->renderer_lost.notify = handle_renderer_lost;
	wl_signal_add(&server->renderer->events.lost, &server->renderer_lost);

	wlr_renderer_init_wl_shm(server->renderer, server->wl_display);

	if (wlr_renderer_get_drm_fd(server->renderer) >= 0 &&
			wlr_renderer_get_texture_formats(server->renderer, WLR_BUFFER_CAP_DMABUF) != NULL) {
		server->linux_dmabuf_v1 = wlr_linux_dmabuf_v1_create_with_renderer(
			server->wl_display, 5, server->renderer);
		if (!server->linux_dmabuf_v1) {
			sway_log(SWAY_ERROR, "Failed to create linux-dmabuf v1");
			return false;
		}
	}
	if (wlr_renderer_get_drm_fd(server->renderer) >= 0 &&
			server->renderer->features.timeline &&
			server->backend->features.timeline) {
		wlr_linux_drm_syncobj_manager_v1_create(server->wl_display, 1,
				wlr_renderer_get_drm_fd(server->renderer));
	}

	server->allocator = wlr_allocator_autocreate(server->backend,
		server->renderer);
	if (!server->allocator) {
		sway_log(SWAY_ERROR, "Failed to create allocator");
		return false;
	}

	server->compositor = wlr_compositor_create(server->wl_display, 6,
		server->renderer);
	if (!server->compositor) {
		sway_log(SWAY_ERROR, "Failed to create compositor");
		return false;
	}

	if (!wlr_subcompositor_create(server->wl_display)) {
		sway_log(SWAY_ERROR, "Failed to create subcompositor");
		return false;
	}

	server->data_device_manager =
		wlr_data_device_manager_create(server->wl_display);
	if (!server->data_device_manager) {
		sway_log(SWAY_ERROR, "Failed to create data device manager");
		return false;
	}

	server->gamma_control_manager_v1 =
		wlr_gamma_control_manager_v1_create(server->wl_display);
	if (!server->gamma_control_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create gamma control manager");
		return false;
	}

	server->gamma_control_manager_v1->fallback_gamma_size = 512;
	wlr_scene_set_gamma_control_manager_v1(root->root_scene,
		server->gamma_control_manager_v1);

	server->new_output.notify = handle_new_output;
	wl_signal_add(&server->backend->events.new_output, &server->new_output);

	server->xdg_output_manager_v1 =
		wlr_xdg_output_manager_v1_create(server->wl_display, root->output_layout);
	if (!server->xdg_output_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create XDG output manager");
		return false;
	}

	server->idle_notifier_v1 = wlr_idle_notifier_v1_create(server->wl_display);
	if (!server->idle_notifier_v1) {
		sway_log(SWAY_ERROR, "Failed to create idle notifier");
		return false;
	}
	if (!sway_idle_inhibit_manager_v1_init()) {
		sway_log(SWAY_ERROR, "Failed to init idle inhibit manager");
		return false;
	}

	server->layer_shell = wlr_layer_shell_v1_create(server->wl_display,
		SWAY_LAYER_SHELL_VERSION);
	if (!server->layer_shell) {
		sway_log(SWAY_ERROR, "Failed to create layer shell");
		return false;
	}
	wl_signal_add(&server->layer_shell->events.new_surface,
		&server->layer_shell_surface);
	server->layer_shell_surface.notify = handle_layer_shell_surface;

	server->xdg_shell = wlr_xdg_shell_create(server->wl_display,
		SWAY_XDG_SHELL_VERSION);
	if (!server->xdg_shell) {
		sway_log(SWAY_ERROR, "Failed to create XDG shell");
		return false;
	}
	wl_signal_add(&server->xdg_shell->events.new_toplevel,
		&server->xdg_shell_toplevel);
	server->xdg_shell_toplevel.notify = handle_xdg_shell_toplevel;

	server->tablet_v2 = wlr_tablet_v2_create(server->wl_display);
	if (!server->tablet_v2) {
		sway_log(SWAY_ERROR, "Failed to create tablet manager");
		return false;
	}

	server->server_decoration_manager =
		wlr_server_decoration_manager_create(server->wl_display);
	if (!server->server_decoration_manager) {
		sway_log(SWAY_ERROR, "Failed to create server decoration manager");
		return false;
	}
	wlr_server_decoration_manager_set_default_mode(
		server->server_decoration_manager,
		WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
	wl_signal_add(&server->server_decoration_manager->events.new_decoration,
		&server->server_decoration);
	server->server_decoration.notify = handle_server_decoration;
	wl_list_init(&server->decorations);

	server->xdg_decoration_manager =
		wlr_xdg_decoration_manager_v1_create(server->wl_display,
			SWAY_XDG_DECORATION_VERSION);
	if (!server->xdg_decoration_manager) {
		sway_log(SWAY_ERROR, "Failed to create XDG decoration manager");
		return false;
	}
	wl_signal_add(
			&server->xdg_decoration_manager->events.new_toplevel_decoration,
			&server->xdg_decoration);
	server->xdg_decoration.notify = handle_xdg_decoration;
	wl_list_init(&server->xdg_decorations);

	server->relative_pointer_manager =
		wlr_relative_pointer_manager_v1_create(server->wl_display);
	if (!server->relative_pointer_manager) {
		sway_log(SWAY_ERROR, "Failed to create relative pointer manager");
		return false;
	}

	server->pointer_constraints =
		wlr_pointer_constraints_v1_create(server->wl_display);
	if (!server->pointer_constraints) {
		sway_log(SWAY_ERROR, "Failed to create pointer constraints");
		return false;
	}
	server->pointer_constraint.notify = handle_pointer_constraint;
	wl_signal_add(&server->pointer_constraints->events.new_constraint,
		&server->pointer_constraint);

	if (!wlr_presentation_create(server->wl_display, server->backend, SWAY_PRESENTATION_VERSION)) {
		sway_log(SWAY_ERROR, "Failed to create presentation");
		return false;
	}
	if (!wlr_alpha_modifier_v1_create(server->wl_display)) {
		sway_log(SWAY_ERROR, "Failed to create alpha modifier");
		return false;
	}

	server->output_manager_v1 =
		wlr_output_manager_v1_create(server->wl_display);
	if (!server->output_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create output manager");
		return false;
	}
	server->output_manager_apply.notify = handle_output_manager_apply;
	wl_signal_add(&server->output_manager_v1->events.apply,
		&server->output_manager_apply);
	server->output_manager_test.notify = handle_output_manager_test;
	wl_signal_add(&server->output_manager_v1->events.test,
		&server->output_manager_test);

	server->output_power_manager_v1 =
		wlr_output_power_manager_v1_create(server->wl_display);
	if (!server->output_power_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create output power manager");
		return false;
	}
	server->output_power_manager_set_mode.notify =
		handle_output_power_manager_set_mode;
	wl_signal_add(&server->output_power_manager_v1->events.set_mode,
		&server->output_power_manager_set_mode);
	server->input_method = wlr_input_method_manager_v2_create(server->wl_display);
	if (!server->input_method) {
		sway_log(SWAY_ERROR, "Failed to create input method manager");
		return false;
	}
	server->text_input = wlr_text_input_manager_v3_create(server->wl_display);
	if (!server->text_input) {
		sway_log(SWAY_ERROR, "Failed to create text input manager");
		return false;
	}
	server->foreign_toplevel_list =
		wlr_ext_foreign_toplevel_list_v1_create(server->wl_display, SWAY_FOREIGN_TOPLEVEL_LIST_VERSION);
	if (!server->foreign_toplevel_list) {
		sway_log(SWAY_ERROR, "Failed to create foreign toplevel list");
		return false;
	}
	server->foreign_toplevel_manager =
		wlr_foreign_toplevel_manager_v1_create(server->wl_display);
	if (!server->foreign_toplevel_manager) {
		sway_log(SWAY_ERROR, "Failed to create foreign toplevel manager");
		return false;
	}

	if (!sway_session_lock_init()) {
		return false;
	}
	if (!sway_ext_workspace_init()) {
		return false;
	}

#if WLR_HAS_DRM_BACKEND
	server->drm_lease_manager=
		wlr_drm_lease_v1_manager_create(server->wl_display, server->backend);
	if (server->drm_lease_manager) {
		server->drm_lease_request.notify = handle_drm_lease_request;
		wl_signal_add(&server->drm_lease_manager->events.request,
				&server->drm_lease_request);
	} else {
		sway_log(SWAY_DEBUG, "Failed to create wlr_drm_lease_device_v1");
		sway_log(SWAY_INFO, "VR will not be available");
	}
#endif

	server->export_dmabuf_manager_v1 = wlr_export_dmabuf_manager_v1_create(server->wl_display);
	if (!server->export_dmabuf_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create export dmabuf manager");
		return false;
	}
	server->screencopy_manager_v1 = wlr_screencopy_manager_v1_create(server->wl_display);
	if (!server->screencopy_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create screencopy manager");
		return false;
	}
	server->ext_image_copy_capture_manager_v1 = wlr_ext_image_copy_capture_manager_v1_create(server->wl_display, 1);
	if (!server->ext_image_copy_capture_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create ext image copy capture manager");
		return false;
	}
	server->wlr_data_control_manager_v1 = wlr_data_control_manager_v1_create(server->wl_display);
	if (!server->wlr_data_control_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create data control manager");
		return false;
	}
	server->ext_data_control_manager_v1 = wlr_ext_data_control_manager_v1_create(server->wl_display, 1);
	if (!server->ext_data_control_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create ext data control manager");
		return false;
	}
	server->security_context_manager_v1 = wlr_security_context_manager_v1_create(server->wl_display);
	if (!server->security_context_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create security context manager");
		return false;
	}
	if (!wlr_viewporter_create(server->wl_display)) {
		sway_log(SWAY_ERROR, "Failed to create viewporter");
		return false;
	}
	if (!wlr_single_pixel_buffer_manager_v1_create(server->wl_display)) {
		sway_log(SWAY_ERROR, "Failed to create single pixel buffer manager");
		return false;
	}
	server->content_type_manager_v1 =
		wlr_content_type_manager_v1_create(server->wl_display, 1);
	if (!server->content_type_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create content type manager");
		return false;
	}
	if (!wlr_fractional_scale_manager_v1_create(server->wl_display, 1)) {
		sway_log(SWAY_ERROR, "Failed to create fractional scale manager");
		return false;
	}

	server->ext_output_image_capture_source_manager_v1 = wlr_ext_output_image_capture_source_manager_v1_create(server->wl_display, 1);
	if (!server->ext_output_image_capture_source_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create ext output image capture source manager");
		return false;
	}
	server->new_output_capture_request.notify = handle_new_output_capture_request;
	wl_signal_add(&server->ext_output_image_capture_source_manager_v1->events.capture_request,
		&server->new_output_capture_request);

	server->ext_foreign_toplevel_image_capture_source_manager_v1 =
		wlr_ext_foreign_toplevel_image_capture_source_manager_v1_create(server->wl_display, 1);
	if (!server->ext_foreign_toplevel_image_capture_source_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create ext foreign toplevel image capture source manager");
		return false;
	}
	server->new_foreign_toplevel_capture_request.notify = handle_new_foreign_toplevel_capture_request;
	wl_signal_add(&server->ext_foreign_toplevel_image_capture_source_manager_v1->events.capture_request,
		&server->new_foreign_toplevel_capture_request);

	server->tearing_control_v1 =
		wlr_tearing_control_manager_v1_create(server->wl_display, 1);
	if (!server->tearing_control_v1) {
		sway_log(SWAY_ERROR, "Failed to create tearing control manager");
		return false;
	}
	server->tearing_control_new_object.notify = handle_new_tearing_hint;
	wl_signal_add(&server->tearing_control_v1->events.new_object,
		&server->tearing_control_new_object);
	wl_list_init(&server->tearing_controllers);

	struct wlr_xdg_foreign_registry *foreign_registry =
		wlr_xdg_foreign_registry_create(server->wl_display);
	if (!foreign_registry) {
		sway_log(SWAY_ERROR, "Failed to create XDG foreign registry");
		return false;
	}
	if (!wlr_xdg_foreign_v1_create(server->wl_display, foreign_registry)) {
		sway_log(SWAY_ERROR, "Failed to create XDG foreign v1");
		return false;
	}
	if (!wlr_xdg_foreign_v2_create(server->wl_display, foreign_registry)) {
		sway_log(SWAY_ERROR, "Failed to create XDG foreign v2");
		return false;
	}

	server->xdg_activation_v1 = wlr_xdg_activation_v1_create(server->wl_display);
	if (!server->xdg_activation_v1) {
		sway_log(SWAY_ERROR, "Failed to create XDG activation");
		return false;
	}
	server->xdg_activation_v1_request_activate.notify =
		xdg_activation_v1_handle_request_activate;
	wl_signal_add(&server->xdg_activation_v1->events.request_activate,
		&server->xdg_activation_v1_request_activate);
	server->xdg_activation_v1_new_token.notify =
		xdg_activation_v1_handle_new_token;
	wl_signal_add(&server->xdg_activation_v1->events.new_token,
		&server->xdg_activation_v1_new_token);

	struct wlr_xdg_toplevel_tag_manager_v1 *xdg_toplevel_tag_manager_v1 =
		wlr_xdg_toplevel_tag_manager_v1_create(server->wl_display, 1);
	if (!xdg_toplevel_tag_manager_v1) {
		sway_log(SWAY_ERROR, "Failed to create XDG toplevel tag manager");
		return false;
	}
	server->xdg_toplevel_tag_manager_v1_set_tag.notify =
		xdg_toplevel_tag_manager_v1_handle_set_tag;
	wl_signal_add(&xdg_toplevel_tag_manager_v1->events.set_tag,
		&server->xdg_toplevel_tag_manager_v1_set_tag);

	struct wlr_cursor_shape_manager_v1 *cursor_shape_manager =
		wlr_cursor_shape_manager_v1_create(server->wl_display, 2);
	if (!cursor_shape_manager) {
		sway_log(SWAY_ERROR, "Failed to create cursor shape manager");
		return false;
	}
	server->request_set_cursor_shape.notify = handle_request_set_cursor_shape;
	wl_signal_add(&cursor_shape_manager->events.request_set_shape, &server->request_set_cursor_shape);

	if (server->renderer->features.input_color_transform) {
		const enum wp_color_manager_v1_render_intent render_intents[] = {
			WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL,
		};
		size_t transfer_functions_len = 0;
		enum wp_color_manager_v1_transfer_function *transfer_functions =
			wlr_color_manager_v1_transfer_function_list_from_renderer(server->renderer, &transfer_functions_len);
		size_t primaries_len = 0;
		enum wp_color_manager_v1_primaries *primaries =
			wlr_color_manager_v1_primaries_list_from_renderer(server->renderer, &primaries_len);
		struct wlr_color_manager_v1 *cm = wlr_color_manager_v1_create(
				server->wl_display, 2, &(struct wlr_color_manager_v1_options){
			.features = {
				.parametric = true,
				.set_mastering_display_primaries = true,
			},
			.render_intents = render_intents,
			.render_intents_len = sizeof(render_intents) / sizeof(render_intents[0]),
			.transfer_functions = transfer_functions,
			.transfer_functions_len = transfer_functions_len,
			.primaries = primaries,
			.primaries_len = primaries_len,
		});
		free(transfer_functions);
		free(primaries);
		if (!cm) {
			sway_log(SWAY_ERROR, "Failed to create color manager");
			return false;
		}
		wlr_scene_set_color_manager_v1(root->root_scene, cm);
	}

	if (!wlr_color_representation_manager_v1_create_with_renderer(
			server->wl_display, 1, server->renderer)) {
		sway_log(SWAY_ERROR, "Failed to create color representation manager");
		return false;
	}

	wl_list_init(&server->pending_launcher_ctxs);

	// Avoid using "wayland-0" as display socket
	char name_candidate[16];
	for (unsigned int i = 1; i <= 32; ++i) {
		snprintf(name_candidate, sizeof(name_candidate), "wayland-%u", i);
		if (wl_display_add_socket(server->wl_display, name_candidate) >= 0) {
			server->socket = strdup(name_candidate);
			break;
		}
	}

	if (!server->socket) {
		sway_log(SWAY_ERROR, "Unable to open wayland socket");
		wlr_backend_destroy(server->backend);
		return false;
	}

	server->headless_backend = wlr_headless_backend_create(server->wl_event_loop);
	if (!server->headless_backend) {
		sway_log(SWAY_ERROR, "Failed to create secondary headless backend");
		wlr_backend_destroy(server->backend);
		return false;
	} else {
		wlr_multi_backend_add(server->backend, server->headless_backend);
	}

	struct wlr_output *wlr_output =
			wlr_headless_add_output(server->headless_backend, 800, 600);
	wlr_output_set_name(wlr_output, "FALLBACK");
	root->fallback_output = output_create(wlr_output);

	// This may have been set already via -Dtxn-timeout
	if (!server->txn_timeout_ms) {
		server->txn_timeout_ms = 200;
	}

	server->dirty_nodes = create_list();
	if (!server->dirty_nodes) {
		sway_log(SWAY_ERROR, "Failed to create dirty nodes list");
		return false;
	}

	server->input = input_manager_create(server);
	if (!server->input) {
		sway_log(SWAY_ERROR, "Failed to create input manager");
		return false;
	}
	input_manager_get_default_seat(); // create seat0

	return true;
}

void server_fini(struct sway_server *server) {
	// remove listeners
	wl_list_remove(&server->renderer_lost.link);
	wl_list_remove(&server->new_output.link);
	wl_list_remove(&server->layer_shell_surface.link);
	wl_list_remove(&server->xdg_shell_toplevel.link);
	wl_list_remove(&server->server_decoration.link);
	wl_list_remove(&server->xdg_decoration.link);
	wl_list_remove(&server->pointer_constraint.link);
	wl_list_remove(&server->output_manager_apply.link);
	wl_list_remove(&server->output_manager_test.link);
	wl_list_remove(&server->output_power_manager_set_mode.link);
#if WLR_HAS_DRM_BACKEND
	if (server->drm_lease_manager) {
		wl_list_remove(&server->drm_lease_request.link);
	}
#endif
	wl_list_remove(&server->tearing_control_new_object.link);
	wl_list_remove(&server->xdg_activation_v1_request_activate.link);
	wl_list_remove(&server->xdg_activation_v1_new_token.link);
	wl_list_remove(&server->xdg_toplevel_tag_manager_v1_set_tag.link);
	wl_list_remove(&server->request_set_cursor_shape.link);
	wl_list_remove(&server->new_output_capture_request.link);
	wl_list_remove(&server->new_foreign_toplevel_capture_request.link);
	wl_list_remove(&server->workspace_manager_v1_commit.link);
	input_manager_finish(server->input);

	// TODO: free sway-specific resources
#if WLR_HAS_XWAYLAND
	if (server->xwayland.wlr_xwayland != NULL) {
		wl_list_remove(&server->xwayland_surface.link);
		wl_list_remove(&server->xwayland_ready.link);
		wlr_xwayland_destroy(server->xwayland.wlr_xwayland);
	}
#endif
	wl_display_destroy_clients(server->wl_display);
	wlr_backend_destroy(server->backend);
	wl_display_destroy(server->wl_display);
	list_free(server->dirty_nodes);
	if (server->security_context_allows != NULL) {
		for (int i = 0; i < server->security_context_allows->length; i++) {
			security_context_allow_destroy(
				server->security_context_allows->items[i]);
		}
		list_free(server->security_context_allows);
	}
	free(server->socket);
}

bool server_start(struct sway_server *server) {
#if WLR_HAS_XWAYLAND
	if (config->xwayland != XWAYLAND_MODE_DISABLED) {
		sway_log(SWAY_DEBUG, "Initializing Xwayland (lazy=%d)",
				config->xwayland == XWAYLAND_MODE_LAZY);
		server->xwayland.wlr_xwayland =
			wlr_xwayland_create(server->wl_display, server->compositor,
					config->xwayland == XWAYLAND_MODE_LAZY);
		if (!server->xwayland.wlr_xwayland) {
			sway_log(SWAY_ERROR, "Failed to start Xwayland");
			unsetenv("DISPLAY");
		} else {
			wl_signal_add(&server->xwayland.wlr_xwayland->events.new_surface,
				&server->xwayland_surface);
			server->xwayland_surface.notify = handle_xwayland_surface;
			wl_signal_add(&server->xwayland.wlr_xwayland->events.ready,
				&server->xwayland_ready);
			server->xwayland_ready.notify = handle_xwayland_ready;

			setenv("DISPLAY", server->xwayland.wlr_xwayland->display_name, true);

			/* xcursor configured by the default seat */
		}
	}
#endif

	if (config->primary_selection) {
		wlr_primary_selection_v1_device_manager_create(server->wl_display);
	}

	sway_log(SWAY_INFO, "Starting backend on wayland display '%s'",
			server->socket);
	if (!wlr_backend_start(server->backend)) {
		sway_log(SWAY_ERROR, "Failed to start backend");
		wlr_backend_destroy(server->backend);
		return false;
	}

	return true;
}

void server_run(struct sway_server *server) {
	sway_log(SWAY_INFO, "Running compositor on wayland display '%s'",
			server->socket);
	wl_display_run(server->wl_display);
}
