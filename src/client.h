/* client: the commands (start, stop, status, set...) as requests to the engine, which is started when needed. */
#ifndef TB_CLIENT_H
#define TB_CLIENT_H

#include <stdio.h>

/* argv: the command and its words (after the program name). The process' exit status. */
int tb_client_main(int argc, char **argv);

/* the list of commands, to `to`: the exit status that goes with it (0 when asked for on stdout, 2 otherwise) */
int tb_client_usage(FILE *to);

#endif
