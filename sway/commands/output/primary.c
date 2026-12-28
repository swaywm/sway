#include <string.h>
#include <strings.h>
#include "sway/commands.h"
#include "sway/config.h"
#include "util.h"

struct cmd_results *output_cmd_primary(int argc, char **argv) {
	struct output_config *oc = config->handler_context.output_config;
	if (!oc) {
		return cmd_results_new(CMD_FAILURE, "Missing output config");
	}
	if (argc == 0) {
		return cmd_results_new(CMD_INVALID, "Missing primary argument");
	}
	if (strcasecmp(argv[0], "toggle") == 0) {
		return cmd_results_new(CMD_INVALID,
			"Expected 'output <name> primary on|off'");
	}

	if (parse_boolean(argv[0], false)) {
		if (strcmp(oc->name, "*") == 0) {
			return cmd_results_new(CMD_INVALID,
				"Only one output can be primary");
		}
		oc->primary = 1;
	} else {
		oc->primary = 0;
	}

	config->handler_context.leftovers.argc = argc - 1;
	config->handler_context.leftovers.argv = argv + 1;
	return NULL;
}
