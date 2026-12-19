#include "lsp_server.h"

#include <stdio.h>
#include <string.h>

/**
 * Entry point for the C23 vex-lsp Language Server Protocol binary.
 * @param argc argument count
 * @param argv argument vector
 * @return exit status (0 on clean LSP shutdown)
 */
int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
            printf("vex-lsp 0.1.0\n");
            return 0;
        }
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("usage: vex-lsp [--version | --help]\n");
            printf("Runs the Vex Language Server Protocol server over stdio.\n");
            return 0;
        }
    }

    VexLspServer server;
    if (!vex_lsp_server_init(&server)) {
        return 1;
    }

    int rc = vex_lsp_server_run(&server, stdin, stdout);
    vex_lsp_server_destroy(&server);
    return rc;
}
