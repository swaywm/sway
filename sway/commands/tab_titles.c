#include <strings.h>
#include "sway/commands.h"
#include "sway/config.h"
#include "sway/tree/arrange.h"

struct cmd_results *cmd_tab_titles(int argc, char **argv) {
	struct cmd_results *error = checkarg(argc, "tab_titles", EXPECTED_EQUAL_TO, 1);
	if (error) {
		return error;
	}

	if (strcasecmp(argv[0], "all") == 0) {
		config->tab_titles = TAB_TITLES_ALL;
	} else if (strcasecmp(argv[0], "nested_only") == 0) {
		config->tab_titles = TAB_TITLES_NESTED_ONLY;
	} else if (strcasecmp(argv[0], "none") == 0) {
		config->tab_titles = TAB_TITLES_NONE;
	} else {
		return cmd_results_new(CMD_INVALID,
			"Expected 'tab_titles all|nested_only|none'");
	}

	arrange_root();
	return cmd_results_new(CMD_SUCCESS, NULL);
}
