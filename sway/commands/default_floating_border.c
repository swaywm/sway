#include "log.h"
#include "sway/commands.h"
#include "sway/config.h"
#include "sway/tree/container.h"

struct cmd_results *cmd_default_floating_border(int argc, char **argv) {
	struct cmd_results *error = NULL;
	if ((error = checkarg(argc, "default_floating_border",
					EXPECTED_AT_LEAST, 1))) {
		return error;
	}

	if (strcmp(argv[0], "none") == 0) {
		config->floating_border = B_NONE;
	} else if (strcmp(argv[0], "normal") == 0) {
		config->floating_border = B_NORMAL;
	} else if (strcmp(argv[0], "pixel") == 0) {
		config->floating_border = B_PIXEL;
	} else {
		return cmd_results_new(CMD_INVALID,
				"Expected 'default_floating_border <none|normal|pixel>' "
				"or 'default_floating_border <normal|pixel> <px>'");
	}
	if (argc == 2) {
		int thickness = atoi(argv[1]);
		if (thickness < 0) {
			return cmd_results_new(CMD_INVALID, "Border thickness can't be negative");
		}
		config->floating_border_thickness = thickness;
	}

	return cmd_results_new(CMD_SUCCESS, NULL);
}
