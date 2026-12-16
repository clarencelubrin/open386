// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Entry Point *********************************************
 * @file main.c
 * @author Lubrin, Clarence, U.
 * @details Entry point. Parses the configuration, builds the machine, runs it.
 *          Target command line (PLAN.md §1.3): open386 -fda ics-os/ics-os/ics-os-demo-floppy.img -m 64
 */
#include <stdio.h>
#include <stdlib.h>
#include "util/config.h"
#include "util/log.h"
#include "machine/machine.h"

int main(int argc, char **argv) {
    Config cfg;
    config_set_defaults(&cfg);
    if (config_parse_args(&cfg, argc, argv) != 0 || config_validate(&cfg) != 0) {
        config_print_usage(argv[0]);
        return EXIT_FAILURE;
    }
    Machine *m = calloc(1, sizeof(*m));
    if(m == NULL) {
        return EXIT_FAILURE;
    }
    if (machine_create(m, &cfg)) {
        free(m);
        return EXIT_FAILURE;
    }
    machine_reset(m);
    int rc = machine_run(m);
    machine_destroy(m);
    free(m);
    return rc;
}
