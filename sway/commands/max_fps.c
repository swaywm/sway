#include <stdlib.h>
#include "sway/commands.h"
#include "sway/config.h"
#include "sway/tree/container.h"
#include "sway/tree/view.h"

struct cmd_results *cmd_max_fps(int argc, char **argv) {
	struct cmd_results *error = NULL;
	if ((error = checkarg(argc, "max_fps", EXPECTED_EQUAL_TO, 1))) {
		return error;
	}
	struct sway_container *con = config->handler_context.container;
	if (!con || !con->view) {
		return cmd_results_new(CMD_INVALID, "Only views can have a max_fps");
	}
	char *end;
	long fps = strtol(argv[0], &end, 10);
	if (*end || end == argv[0] || fps < 0 || fps > 1000) {
		return cmd_results_new(CMD_INVALID, "Expected: max_fps <0..1000>");
	}
	con->view->max_fps = fps;
	return cmd_results_new(CMD_SUCCESS, NULL);
}
