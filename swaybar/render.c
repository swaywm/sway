#include <assert.h>
#include <linux/input-event-codes.h>
#include <limits.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "cairo_util.h"
#include "pango.h"
#include "pool-buffer.h"
#include "swaybar/bar.h"
#include "swaybar/config.h"
#include "swaybar/i3bar.h"
#include "swaybar/ipc.h"
#include "swaybar/render.h"
#include "swaybar/status_line.h"
#if HAVE_TRAY
#include "swaybar/tray/tray.h"
#endif
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

static const int WS_HORIZONTAL_PADDING = 5;
static const double WS_VERTICAL_PADDING = 1.5;
static const int BORDER_WIDTH = 1;

struct render_context {
	cairo_t *cairo;
	struct swaybar_output *output;
	cairo_font_options_t *textaa_sharp;
	cairo_font_options_t *textaa_safe;
	uint32_t background_color;
	bool has_transparency;
};

static void choose_text_aa_mode(struct render_context *ctx, uint32_t fontcolor) {
	uint32_t salpha = fontcolor & 0xFF;
	uint32_t balpha = ctx->background_color & 0xFF;

	// Subpixel antialiasing requires blend be done in cairo, not compositor
	cairo_font_options_t *fo = salpha == balpha ?
			ctx->textaa_sharp : ctx->textaa_safe;
	cairo_set_font_options(ctx->cairo, fo);

	// Color emojis, being semitransparent bitmaps, are leaky with 'SOURCE'
	cairo_operator_t op = salpha == 0xFF ?
			CAIRO_OPERATOR_OVER : CAIRO_OPERATOR_SOURCE;
	cairo_set_operator(ctx->cairo, op);
}

static uint32_t render_status_line_error(struct render_context *ctx, double *x) {
	struct swaybar_output *output = ctx->output;
	const char *error = output->bar->status->text;
	if (!error) {
		return 0;
	}

	uint32_t height = output->height;

	cairo_t *cairo = ctx->cairo;
	cairo_set_source_u32(cairo, 0xFF0000FF);

	int margin = 3;
	double ws_vertical_padding = output->bar->config->status_padding;

	PangoFontDescription *font = output->bar->config->font_description;
	int text_width, text_height;
	get_text_size(cairo, font, &text_width, &text_height, NULL,
			1, false, "%s", error);

	uint32_t ideal_height = text_height + ws_vertical_padding * 2;
	uint32_t ideal_surface_height = ideal_height;
	if (!output->bar->config->height &&
			output->height < ideal_surface_height) {
		return ideal_surface_height;
	}
	*x -= text_width + margin;

	double text_y = height / 2.0 - text_height / 2.0;
	cairo_move_to(cairo, *x, (int)floor(text_y));
	choose_text_aa_mode(ctx, 0xFF0000FF);
	render_text(cairo, font, 1, false, "%s", error);
	*x -= margin;
	return output->height;
}

static uint32_t render_status_line_text(struct render_context *ctx, double *x) {
	struct swaybar_output *output = ctx->output;
	const char *text = output->bar->status->text;
	if (!text) {
		return 0;
	}

	cairo_t *cairo = ctx->cairo;
	struct swaybar_config *config = output->bar->config;
	uint32_t fontcolor = output->focused ?
			config->colors.focused_statusline : config->colors.statusline;
	cairo_set_source_u32(cairo, fontcolor);

	int text_width, text_height;
	get_text_size(cairo, config->font_description, &text_width, &text_height, NULL,
			1, config->pango_markup, "%s", text);

	double ws_vertical_padding = config->status_padding;
	int margin = 3;

	uint32_t ideal_height = text_height + ws_vertical_padding * 2;
	uint32_t ideal_surface_height = ideal_height;
	if (!output->bar->config->height &&
			output->height < ideal_surface_height) {
		return ideal_surface_height;
	}

	*x -= text_width + margin;
	uint32_t height = output->height;
	double text_y = height / 2.0 - text_height / 2.0;
	cairo_move_to(cairo, *x, (int)floor(text_y));
	choose_text_aa_mode(ctx, fontcolor);
	render_text(cairo, config->font_description, 1, config->pango_markup, "%s", text);
	*x -= margin;
	return output->height;
}

static void render_sharp_rectangle(cairo_t *cairo, uint32_t color,
		double x, double y, double width, double height) {
	cairo_save(cairo);
	cairo_set_operator(cairo, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_u32(cairo, color);
	cairo_set_antialias(cairo, CAIRO_ANTIALIAS_NONE);
	cairo_rectangle(cairo, x, y, width, height);
	cairo_fill(cairo);
	cairo_restore(cairo);
}

static void render_sharp_line(cairo_t *cairo, uint32_t color,
		double x, double y, double width, double height) {
	if (width > 1 && height > 1) {
		render_sharp_rectangle(cairo, color, x, y, width, height);
	} else {
		cairo_save(cairo);
		cairo_set_operator(cairo, CAIRO_OPERATOR_SOURCE);
		cairo_set_source_u32(cairo, color);
		cairo_set_antialias(cairo, CAIRO_ANTIALIAS_NONE);
		if (width == 1) {
			x += 0.5;
			height += y;
			width = x;
		}
		if (height == 1) {
			y += 0.5;
			width += x;
			height = y;
		}
		cairo_move_to(cairo, x, y);
		cairo_set_line_width(cairo, 1.0);
		cairo_line_to(cairo, width, height);
		cairo_stroke(cairo);
		cairo_restore(cairo);
	}
}

static enum hotspot_event_handling block_hotspot_callback(
		struct swaybar_output *output, struct swaybar_hotspot *hotspot,
		double x, double y, uint32_t button, bool released, void *data) {
	struct i3bar_block *block = data;
	struct status_line *status = output->bar->status;

	// Only presses are reported, so only they need the bar's position
	double output_x = x, output_y = y;
	if (!released && status->click_events) {
		double origin_x, origin_y;
		bar_surface_origin(output, &origin_x, &origin_y);
		output_x += origin_x;
		output_y += origin_y;
	}

	return i3bar_block_send_click(status, block,
			output->output_x + output_x, output->output_y + output_y,
			output_x, output_y,
			x - (double)hotspot->x,
			y - (double)hotspot->y,
			(double)hotspot->width,
			(double)hotspot->height,
			output->scale, button, released);
}

static void i3bar_block_unref_callback(void *data) {
	i3bar_block_unref(data);
}

static uint32_t render_status_block(struct render_context *ctx,
		struct i3bar_block *block, double *x, bool edge, bool use_short_text) {
	if (!block->full_text || !*block->full_text) {
		return 0;
	}

	char* text = block->full_text;
	if (use_short_text && block->short_text && *block->short_text) {
		text = block->short_text;
	}

	cairo_t *cairo = ctx->cairo;
	struct swaybar_output *output = ctx->output;
	struct swaybar_config *config = output->bar->config;
	int text_width, text_height;
	get_text_size(cairo, config->font_description, &text_width, &text_height, NULL, 1,
			block->markup, "%s", text);

	int margin = 3;
	double ws_vertical_padding = config->status_padding;

	int width = text_width;
	if (block->min_width_str) {
		int w;
		get_text_size(cairo, config->font_description, &w, NULL, NULL, 1, block->markup,
				"%s", block->min_width_str);
		block->min_width = w;
	}
	if (width < block->min_width) {
		width = block->min_width;
	}

	double block_width = width;
	uint32_t ideal_height = text_height + ws_vertical_padding * 2;
	uint32_t ideal_surface_height = ideal_height;
	if (!output->bar->config->height &&
			output->height < ideal_surface_height) {
		return ideal_surface_height;
	}

	*x -= width;
	if ((block->border_set || block->urgent) && block->border_left > 0) {
		*x -= (block->border_left + margin);
		block_width += block->border_left + margin;
	}
	if ((block->border_set || block->urgent) && block->border_right > 0) {
		*x -= (block->border_right + margin);
		block_width += block->border_right + margin;
	}

	int sep_width, sep_height;
	int sep_block_width = block->separator_block_width;
	if (!edge) {
		if (config->sep_symbol) {
			get_text_size(cairo, config->font_description, &sep_width, &sep_height, NULL,
					1, false, "%s", config->sep_symbol);
			uint32_t _ideal_height = sep_height + ws_vertical_padding * 2;
			uint32_t _ideal_surface_height = _ideal_height;
			if (!output->bar->config->height &&
					output->height < _ideal_surface_height) {
				return _ideal_surface_height;
			}
			if (block->separator && sep_width > sep_block_width) {
				sep_block_width = sep_width + margin * 2;
			}
		}
		*x -= sep_block_width;
	} else if (config->status_edge_padding) {
		*x -= config->status_edge_padding;
	}

	uint32_t height = output->height;
	if (output->bar->status->click_events) {
		struct swaybar_hotspot *hotspot = calloc(1, sizeof(struct swaybar_hotspot));
		hotspot->x = *x;
		hotspot->y = 0;
		// The whole drawn block: min_width padding, borders and their margins
		hotspot->width = block_width;
		hotspot->height = height;
		hotspot->callback = block_hotspot_callback;
		hotspot->destroy = i3bar_block_unref_callback;
		hotspot->data = block;
		block->ref_count++;
		wl_list_insert(&output->hotspots, &hotspot->link);
	}

	double x_pos = *x;
	double y_pos = ws_vertical_padding;
	double render_height = height - ws_vertical_padding * 2;

	uint32_t bg_color = block->urgent
		? config->colors.urgent_workspace.background : block->background;
	ctx->has_transparency |= (bg_color & 0xFF) != 0xFF;
	if (bg_color) {
		render_sharp_rectangle(cairo, bg_color, x_pos, y_pos,
				block_width, render_height);
		ctx->background_color = bg_color;
	}

	uint32_t border_color = block->urgent
		? config->colors.urgent_workspace.border : block->border;
	if (block->border_set || block->urgent) {
		if (block->border_top > 0) {
			render_sharp_line(cairo, border_color, x_pos, y_pos,
					block_width, block->border_top);
		}
		if (block->border_bottom > 0) {
			render_sharp_line(cairo, border_color, x_pos,
					y_pos + render_height - block->border_bottom,
					block_width, block->border_bottom);
		}
		if (block->border_left > 0) {
			render_sharp_line(cairo, border_color, x_pos, y_pos,
					block->border_left, render_height);
		}
		x_pos += block->border_left + margin;
	}

	double offset = 0;
	if (has_prefix(block->align, "left")) {
		offset = x_pos;
	} else if (has_prefix(block->align, "right")) {
		offset = x_pos + width - text_width;
	} else if (has_prefix(block->align, "center")) {
		offset = x_pos + (width - text_width) / 2;
	}
	double text_y = height / 2.0 - text_height / 2.0;
	cairo_move_to(cairo, offset, (int)floor(text_y));
	uint32_t color = output->focused ?
		config->colors.focused_statusline : config->colors.statusline;
	color = block->color_set ? block->color : color;
	color = block->urgent ? config->colors.urgent_workspace.text : color;
	cairo_set_source_u32(cairo, color);
	choose_text_aa_mode(ctx, color);
	render_text(cairo, config->font_description, 1, block->markup, "%s", text);
	x_pos += width;

	if (block->border_set || block->urgent) {
		x_pos += margin;
		if (block->border_right > 0) {
			render_sharp_line(cairo, border_color, x_pos, y_pos,
					block->border_right, render_height);
		}
		x_pos += block->border_right;
	}

	if (!edge && block->separator) {
		if (output->focused) {
			color = config->colors.focused_separator;
		} else {
			color = config->colors.separator;
		}
		cairo_set_source_u32(cairo, color);
		if (config->sep_symbol) {
			offset = x_pos + (sep_block_width - sep_width) / 2;
			double sep_y = height / 2.0 - sep_height / 2.0;
			cairo_move_to(cairo, offset, (int)floor(sep_y));
			choose_text_aa_mode(ctx, color);
			render_text(cairo, config->font_description, 1, false,
					"%s", config->sep_symbol);
		} else {
			cairo_set_operator(cairo, CAIRO_OPERATOR_SOURCE);
			cairo_set_line_width(cairo, 1);
			cairo_move_to(cairo, x_pos + sep_block_width / 2, margin);
			cairo_line_to(cairo, x_pos + sep_block_width / 2, height - margin);
			cairo_stroke(cairo);
		}
	}
	return output->height;
}

static void predict_status_block_pos(cairo_t *cairo,
		struct swaybar_output *output, struct i3bar_block *block, double *x,
		bool edge) {
	if (!block->full_text || !*block->full_text) {
		return;
	}

	struct swaybar_config *config = output->bar->config;

	int text_width, text_height;
	get_text_size(cairo, config->font_description, &text_width, &text_height, NULL, 1,
			block->markup, "%s", block->full_text);

	int margin = 3;
	double ws_vertical_padding = config->status_padding;

	int width = text_width;

	if (block->min_width_str) {
		int w;
		get_text_size(cairo, config->font_description, &w, NULL, NULL,
				1, block->markup, "%s", block->min_width_str);
		block->min_width = w;
	}
	if (width < block->min_width) {
		width = block->min_width;
	}

	uint32_t ideal_height = text_height + ws_vertical_padding * 2;
	uint32_t ideal_surface_height = ideal_height;
	if (!output->bar->config->height &&
			output->height < ideal_surface_height) {
		return;
	}

	*x -= width;
	if ((block->border_set || block->urgent) && block->border_left > 0) {
		*x -= (block->border_left + margin);
	}
	if ((block->border_set || block->urgent) && block->border_right > 0) {
		*x -= (block->border_right + margin);
	}

	int sep_width, sep_height;
	int sep_block_width = block->separator_block_width;
	if (!edge) {
		if (config->sep_symbol) {
			get_text_size(cairo, config->font_description, &sep_width, &sep_height, NULL,
					1, false, "%s", config->sep_symbol);
			uint32_t _ideal_height = sep_height + ws_vertical_padding * 2;
			uint32_t _ideal_surface_height = _ideal_height;
			if (!output->bar->config->height &&
					output->height < _ideal_surface_height) {
				return;
			}
			if (sep_width > sep_block_width) {
				sep_block_width = sep_width + margin * 2;
			}
		}
		*x -= sep_block_width;
	} else if (config->status_edge_padding) {
		*x -= config->status_edge_padding;
	}
}

static double predict_status_line_pos(cairo_t *cairo,
		struct swaybar_output *output, double x) {
	bool edge = x == output->width;
	struct i3bar_block *block;
	wl_list_for_each(block, &output->bar->status->blocks, link) {
		predict_status_block_pos(cairo, output, block, &x, edge);
		edge = false;
	}
	return x;
}

static uint32_t predict_workspace_button_length(cairo_t *cairo,
		struct swaybar_output *output,
		struct swaybar_workspace *ws) {
	struct swaybar_config *config = output->bar->config;

	int text_width, text_height;
	get_text_size(cairo, config->font_description, &text_width, &text_height, NULL, 1,
			config->pango_markup, "%s", ws->label);

	int ws_vertical_padding = WS_VERTICAL_PADDING;
	int ws_horizontal_padding = WS_HORIZONTAL_PADDING;
	int border_width = BORDER_WIDTH;

	uint32_t ideal_height = ws_vertical_padding * 2 + text_height
		+ border_width * 2;
	uint32_t ideal_surface_height = ideal_height;
	if (!output->bar->config->height &&
			output->height < ideal_surface_height) {
		return 0;
	}

	uint32_t width = text_width + ws_horizontal_padding * 2 + border_width * 2;
	if (width < config->workspace_min_width) {
		width = config->workspace_min_width;
	}
	return width;
}

static uint32_t predict_workspace_buttons_length(cairo_t *cairo,
		struct swaybar_output *output) {
	uint32_t width = 0;
	if (output->bar->config->workspace_buttons) {
		struct swaybar_workspace *ws;
		wl_list_for_each(ws, &output->workspaces, link) {
			width += predict_workspace_button_length(cairo, output, ws);
		}
	}
	return width;
}

static uint32_t predict_binding_mode_indicator_length(cairo_t *cairo,
		struct swaybar_output *output) {
	const char *mode = output->bar->mode;
	if (!mode) {
		return 0;
	}

	struct swaybar_config *config = output->bar->config;

	if (!config->binding_mode_indicator) {
		return 0;
	}

	int text_width, text_height;
	get_text_size(cairo, config->font_description, &text_width, &text_height, NULL,
			1, output->bar->mode_pango_markup,
			"%s", mode);

	int ws_vertical_padding = WS_VERTICAL_PADDING;
	int ws_horizontal_padding = WS_HORIZONTAL_PADDING;
	int border_width = BORDER_WIDTH;

	uint32_t ideal_height = text_height + ws_vertical_padding * 2
		+ border_width * 2;
	uint32_t ideal_surface_height = ideal_height;
	if (!output->bar->config->height &&
			output->height < ideal_surface_height) {
		return 0;
	}
	uint32_t width = text_width + ws_horizontal_padding * 2 + border_width * 2;
	if (width < config->workspace_min_width) {
		width = config->workspace_min_width;
	}
	return width;
}

static uint32_t render_status_line_i3bar(struct render_context *ctx, double *x) {
	struct swaybar_output *output = ctx->output;
	uint32_t max_height = 0;
	bool edge = *x == output->width;
	struct i3bar_block *block;
	bool use_short_text = false;

	cairo_t *cairo = ctx->cairo;
	double reserved_width =
			predict_workspace_buttons_length(cairo, output) +
			predict_binding_mode_indicator_length(cairo, output) +
			3; // require a bit of space for margin

	double predicted_full_pos =
			predict_status_line_pos(cairo, output, *x);

	if (predicted_full_pos < reserved_width) {
		use_short_text = true;
	}

	wl_list_for_each(block, &output->bar->status->blocks, link) {
		uint32_t h = render_status_block(ctx, block, x, edge,
					use_short_text);
		max_height = h > max_height ? h : max_height;
		edge = false;
	}
	return max_height;
}

static uint32_t render_status_line(struct render_context *ctx, double *x) {
	struct status_line *status = ctx->output->bar->status;
	switch (status->protocol) {
	case PROTOCOL_ERROR:
		return render_status_line_error(ctx, x);
	case PROTOCOL_TEXT:
		return render_status_line_text(ctx, x);
	case PROTOCOL_I3BAR:
		return render_status_line_i3bar(ctx, x);
	case PROTOCOL_UNDEF:
		return 0;
	}
	return 0;
}

static struct box_size render_box(struct render_context *ctx, double x,
		struct box_colors colors, const char *label, bool pango_markup) {
	struct swaybar_output *output = ctx->output;
	struct swaybar_config *config = output->bar->config;
	cairo_t *cairo = ctx->cairo;

	int text_width, text_height;
	get_text_size(cairo, config->font_description, &text_width, &text_height, NULL,
			1, pango_markup, "%s", label);

	uint32_t width = text_width + WS_HORIZONTAL_PADDING * 2 + BORDER_WIDTH * 2;
	if (width < config->workspace_min_width) {
		width = config->workspace_min_width;
	}

	uint32_t ideal_height = text_height + WS_VERTICAL_PADDING * 2
		+ BORDER_WIDTH * 2;
	uint32_t ideal_surface_height = ideal_height;
	if (!output->bar->config->height &&
			output->height < ideal_surface_height) {
		return (struct box_size) {
			.width = width,
			.height = ideal_surface_height,
		};
	}

	uint32_t height = output->height;
	cairo_set_operator(cairo, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_u32(cairo, colors.background);
	ctx->background_color = colors.background;
	ctx->has_transparency |= (colors.background & 0xFF) != 0xFF;
	cairo_rectangle(cairo, x, 0, width, height);
	cairo_fill(cairo);

	cairo_set_source_u32(cairo, colors.border);
	cairo_rectangle(cairo, x, 0, width, BORDER_WIDTH);
	cairo_fill(cairo);
	cairo_rectangle(cairo, x, 0, BORDER_WIDTH, height);
	cairo_fill(cairo);
	cairo_rectangle(cairo, x + width - BORDER_WIDTH, 0, BORDER_WIDTH, height);
	cairo_fill(cairo);
	cairo_rectangle(cairo, x, height - BORDER_WIDTH, width, BORDER_WIDTH);
	cairo_fill(cairo);

	double text_y = height / 2.0 - text_height / 2.0;
	cairo_set_source_u32(cairo, colors.text);
	cairo_move_to(cairo, x + width / 2 - text_width / 2, (int)floor(text_y));
	choose_text_aa_mode(ctx, colors.text);
	render_text(cairo, config->font_description, 1, pango_markup,
			"%s", label);

	return (struct box_size) {
		.width = width,
		.height = output->height,
	};
}

static enum hotspot_event_handling binding_mode_indicator_hotspot_callback(
		struct swaybar_output *output, struct swaybar_hotspot *hotspot,
		double x, double y, uint32_t button, bool released, void *data) {
	// The indicator has no action of its own: input over it goes to the bar
	// bindings and scrolling, never to a status block drawn beneath it
	return HOTSPOT_PROCESS;
}

static uint32_t render_binding_mode_indicator(struct render_context *ctx,
		double x) {
	struct swaybar_output *output = ctx->output;
	const char *mode = output->bar->mode;
	if (!mode) {
		return 0;
	}

	struct box_size size = render_box(ctx, x, output->bar->config->colors.binding_mode,
			mode, output->bar->mode_pango_markup);

	struct swaybar_hotspot *hotspot = calloc(1, sizeof(struct swaybar_hotspot));
	hotspot->x = x;
	hotspot->y = 0;
	hotspot->width = size.width;
	hotspot->height = size.height;
	hotspot->callback = binding_mode_indicator_hotspot_callback;
	hotspot->owns_area = true;
	wl_list_insert(&output->hotspots, &hotspot->link);
	return size.height;
}

static enum hotspot_event_handling workspace_hotspot_callback(
		struct swaybar_output *output, struct swaybar_hotspot *hotspot,
		double x, double y, uint32_t button, bool released, void *data) {
	if (button != BTN_LEFT || released) {
		// Release events fall through so that release bindings still run on
		// top of the built-in action of the press
		return HOTSPOT_PROCESS;
	}
	ipc_send_workspace_command(output->bar, (const char *)data);
	return HOTSPOT_IGNORE;
}

static uint32_t render_workspace_button(struct render_context *ctx,
		struct swaybar_workspace *ws, double *x) {
	struct swaybar_output *output = ctx->output;
	struct swaybar_config *config = output->bar->config;

	struct box_colors box_colors;
	if (ws->urgent) {
		box_colors = config->colors.urgent_workspace;
	} else if (ws->focused) {
		box_colors = config->colors.focused_workspace;
	} else if (ws->visible) {
		box_colors = config->colors.active_workspace;
	} else {
		box_colors = config->colors.inactive_workspace;
	}

	struct box_size size = render_box(ctx, *x, box_colors,
			ws->label, config->pango_markup);

	struct swaybar_hotspot *hotspot = calloc(1, sizeof(struct swaybar_hotspot));
	hotspot->x = *x;
	hotspot->y = 0;
	hotspot->width = size.width;
	hotspot->height = size.height;
	hotspot->callback = workspace_hotspot_callback;
	hotspot->destroy = free;
	hotspot->data = strdup(ws->name);
	hotspot->overridable = true;
	// A long status line may reach beneath the buttons; they keep their area
	hotspot->owns_area = true;
	wl_list_insert(&output->hotspots, &hotspot->link);

	*x += size.width;
	return size.height;
}

static enum hotspot_event_handling status_line_hotspot_callback(
		struct swaybar_output *output, struct swaybar_hotspot *hotspot,
		double x, double y, uint32_t button, bool released, void *data) {
	// Input landing in the status line's area but not on a block (separators,
	// gaps, edge padding) is swallowed, as in i3bar
	return HOTSPOT_IGNORE;
}

static void add_status_line_hotspot(struct swaybar_output *output, double x) {
	struct status_line *status = output->bar->status;
	if (!status || status->protocol != PROTOCOL_I3BAR ||
			!status->click_events || x >= output->width) {
		return;
	}
	// While click events are enabled, the status line owns the region from
	// its first block to the end of the bar, across the full bar height
	struct swaybar_hotspot *hotspot = calloc(1, sizeof(struct swaybar_hotspot));
	hotspot->x = x;
	hotspot->y = 0;
	hotspot->width = output->width - hotspot->x;
	hotspot->height = output->height;
	hotspot->callback = status_line_hotspot_callback;
	// Appended so that blocks, tray items and workspace buttons are matched
	// before it
	wl_list_insert(output->hotspots.prev, &hotspot->link);
}

static uint32_t render_to_cairo(struct render_context *ctx) {
	cairo_t *cairo = ctx->cairo;
	struct swaybar_output *output = ctx->output;
	struct swaybar *bar = output->bar;
	struct swaybar_config *config = bar->config;

	int th;
	get_text_size(cairo, config->font_description, NULL, &th, NULL, 1, false, "");
	uint32_t max_height = (th + WS_VERTICAL_PADDING * 4);
	/*
	 * Each render_* function takes the actual height of the bar, and returns
	 * the ideal height. If the actual height is too short, the render function
	 * can do whatever it wants - the buffer won't be committed. If the actual
	 * height is too tall, the render function should adapt its drawing to
	 * utilize the available space.
	 */
	double x = output->width;
#if HAVE_TRAY
	if (bar->tray) {
		uint32_t h = render_tray(cairo, output, &x);
		max_height = h > max_height ? h : max_height;
	}
#endif
	double status_line_x = output->width;
	if (bar->status) {
		double status_line_end = x;
		uint32_t h = render_status_line(ctx, &x);
		max_height = h > max_height ? h : max_height;
		if (x < status_line_end) {
			status_line_x = x;
		}
	}
	x = 0;
	if (config->workspace_buttons) {
		struct swaybar_workspace *ws;
		wl_list_for_each(ws, &output->workspaces, link) {
			uint32_t h = render_workspace_button(ctx, ws, &x);
			max_height = h > max_height ? h : max_height;
		}
	}
	if (config->binding_mode_indicator) {
		uint32_t h = render_binding_mode_indicator(ctx, x);
		max_height = h > max_height ? h : max_height;
		x += predict_binding_mode_indicator_length(cairo, output);
	}
	if (status_line_x < output->width) {
		add_status_line_hotspot(output,
				status_line_x > x ? status_line_x : x);
	}

	return max_height > output->height ? max_height : output->height;
}

static void output_frame_handle_done(void *data, struct wl_callback *callback,
		uint32_t time) {
	wl_callback_destroy(callback);
	struct swaybar_output *output = data;
	output->frame_scheduled = false;
	if (output->dirty) {
		render_frame(output);
		output->dirty = false;
	}
}

static const struct wl_callback_listener output_frame_listener = {
	.done = output_frame_handle_done
};

void render_frame(struct swaybar_output *output) {
	assert(output->surface != NULL);
	if (!output->layer_surface) {
		return;
	}

	free_hotspots(&output->hotspots);

	uint32_t background_color;
	if (output->focused) {
		background_color = output->bar->config->colors.focused_background;
	} else {
		background_color = output->bar->config->colors.background;
	}

	struct render_context ctx = {
		.output = output,
		// initial background color used for deciding the best way to antialias text
		.background_color = background_color,
		.has_transparency = (background_color & 0xFF) != 0xFF,
	};

	cairo_surface_t *recorder = cairo_recording_surface_create(
			CAIRO_CONTENT_COLOR_ALPHA, NULL);
	cairo_t *cairo = cairo_create(recorder);
	cairo_scale(cairo, output->scale, output->scale);
	cairo_set_antialias(cairo, CAIRO_ANTIALIAS_BEST);
	ctx.cairo = cairo;

	cairo_font_options_t *fo = cairo_font_options_create();
	cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
	ctx.textaa_safe = fo;
	if (output->subpixel == WL_OUTPUT_SUBPIXEL_NONE) {
		ctx.textaa_sharp = ctx.textaa_safe;
	} else {
		fo = cairo_font_options_create();
		cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_SUBPIXEL);
		cairo_font_options_set_subpixel_order(fo,
			to_cairo_subpixel_order(output->subpixel));
		ctx.textaa_sharp = fo;
	}


	cairo_set_operator(cairo, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_u32(cairo, background_color);
	cairo_paint(cairo);

	uint32_t height = render_to_cairo(&ctx);
	int config_height = output->bar->config->height;
	if (config_height > 0) {
		height = config_height;
	}
	if (height != output->height || output->width == 0) {
		// Reconfigure surface
		zwlr_layer_surface_v1_set_size(output->layer_surface, 0, height);
		zwlr_layer_surface_v1_set_margin(output->layer_surface,
				output->bar->config->gaps.top,
				output->bar->config->gaps.right,
				output->bar->config->gaps.bottom,
				output->bar->config->gaps.left);
		if (strcmp(output->bar->config->mode, "dock") == 0) {
			zwlr_layer_surface_v1_set_exclusive_zone(output->layer_surface, height);
		}
		// TODO: this could infinite loop if the compositor assigns us a
		// different height than what we asked for
		wl_surface_commit(output->surface);
	} else if (height > 0) {
		// Replay recording into shm and send it off
		output->current_buffer = get_next_buffer(output->bar->shm,
				output->buffers,
				output->width * output->scale,
				output->height * output->scale);
		if (!output->current_buffer) {
			goto cleanup;
		}
		cairo_t *shm = output->current_buffer->cairo;

		cairo_save(shm);
		cairo_set_operator(shm, CAIRO_OPERATOR_CLEAR);
		cairo_paint(shm);
		cairo_restore(shm);

		cairo_set_source_surface(shm, recorder, 0.0, 0.0);
		cairo_paint(shm);

		wl_surface_set_buffer_scale(output->surface, output->scale);
		wl_surface_attach(output->surface,
				output->current_buffer->buffer, 0, 0);
		wl_surface_damage(output->surface, 0, 0,
				output->width, output->height);

		if (!ctx.has_transparency) {
			struct wl_region *region =
				wl_compositor_create_region(output->bar->compositor);
			wl_region_add(region, 0, 0, INT32_MAX, INT32_MAX);
			wl_surface_set_opaque_region(output->surface, region);
			wl_region_destroy(region);
		} else {
			wl_surface_set_opaque_region(output->surface, NULL);
		}

		struct wl_callback *frame_callback = wl_surface_frame(output->surface);
		wl_callback_add_listener(frame_callback, &output_frame_listener, output);
		output->frame_scheduled = true;

		wl_surface_commit(output->surface);
	}

cleanup:
	if (ctx.textaa_sharp != ctx.textaa_safe) {
		cairo_font_options_destroy(ctx.textaa_sharp);
	}
	cairo_font_options_destroy(ctx.textaa_safe);
	cairo_surface_destroy(recorder);
	cairo_destroy(cairo);
}
