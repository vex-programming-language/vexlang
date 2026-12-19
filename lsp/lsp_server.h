#ifndef VEX_LSP_SERVER_H
#define VEX_LSP_SERVER_H

#include "vex_front.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/**
 * Open document entry tracked by VexLspServer.
 *
 * char *uri                 - LSP document URI (e.g. "file:///...")
 * char *path                - decoded local filesystem path
 * char *text                - latest full UTF-8 document text
 * size_t textLen            - byte length of text
 * int64_t version           - LSP document version
 * VexFrontAnalysis current  - latest frontend analysis (may have parse errors)
 * bool hasCurrent           - true when current is populated
 * VexFrontAnalysis lastGood - last parse-clean analysis for half-typed completion
 * bool hasLastGood          - true when lastGood is populated
 */
typedef struct VexLspDoc {
    char            *uri;
    char            *path;
    char            *text;
    size_t           textLen;
    int64_t          version;
    VexFrontAnalysis current;
    bool             hasCurrent;
    VexFrontAnalysis lastGood;
    bool             hasLastGood;
} VexLspDoc;

/**
 * Top-level state for the C23 vex-lsp language server.
 *
 * VexLspDoc *docs      - array of open documents
 * size_t docCount      - number of open documents
 * size_t docCap        - allocated capacity of docs
 * char **stdlibDirs    - workspace and stdlib search roots
 * size_t stdlibCount   - number of search roots
 * bool initialized     - true after initialize request
 * bool shutdownReq     - true after shutdown request
 */
typedef struct VexLspServer {
    VexLspDoc *docs;
    size_t     docCount;
    size_t     docCap;
    char     **stdlibDirs;
    size_t     stdlibCount;
    bool       initialized;
    bool       shutdownReq;
} VexLspServer;

/**
 * Initializes a VexLspServer instance.
 * @param server server struct to initialize
 * @return true on success
 */
bool vex_lsp_server_init(VexLspServer *server);

/**
 * Releases all open documents and workspace paths owned by server.
 * @param server server struct to destroy
 */
void vex_lsp_server_destroy(VexLspServer *server);

/**
 * Runs the blocking JSON-RPC event loop reading from in and writing to out until exit or EOF.
 * @param server initialized server state
 * @param in     input stream (stdin)
 * @param out    output stream (stdout)
 * @return process exit code (0 on clean shutdown, 1 on exit without shutdown)
 */
int vex_lsp_server_run(VexLspServer *server, FILE *in, FILE *out);

#endif
