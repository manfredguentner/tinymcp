/* Copyright (c) 2026, Manfred Güntner */
/* SPDX-License-Identifier: MIT */

/* This software includes cJSON.
   Copyright (c) 2009-2017 Dave Gamble and cJSON contributors */

/*
  Permission is hereby granted, free of charge, to any person obtaining a copy
  of this software and associated documentation files (the "Software"), to deal
  in the Software without restriction, including without limitation the rights
  to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
  copies of the Software, and to permit persons to whom the Software is
  furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in
  all copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
  THE SOFTWARE.
*/

/* tinymcp */
/* MCP 2.0 tool server with plugin support */
/* MCP 2.0 and cJSON integration supported by AI */

#ifndef COMMON_H
#define COMMON_H

#include <stddef.h>
#include "cJSON.h"

#define MCP_PROTOCOL_VERSION "2026-07-28"
#define MCP_SERVER_NAME      "tinymcp"
#define MCP_SERVER_VERSION   "0.6-c99"

typedef struct {
    int         port;
    size_t      max_body_bytes;
    int         tool_timeout_ms;
    size_t      max_output_bytes;
    const char *bind_ip;
    const char *base_dir;
    const char *server_name;
} AppConfig;

typedef struct {
    char  *name;
    char  *title;
    char  *description;
    char  *handler_path;
    cJSON *input_schema;
    cJSON *output_schema;
    cJSON *annotations;
} ToolDef;

typedef struct {
    ToolDef *tools;
    size_t   count;
} PluginRegistry;

typedef struct {
    char  *stdout_buf;
    size_t stdout_len;
    char  *stderr_buf;
    size_t stderr_len;
    int    exit_code;
    int    timed_out;
    int    truncated;
} RunResult;

/* plugin.c */
void init_config(AppConfig *cfg);

int  load_plugins(const char *base_dir, PluginRegistry *reg);
void free_plugins(PluginRegistry *reg);
const ToolDef *find_tool(const PluginRegistry *reg, const char *name);
cJSON *build_tools_list_array(const PluginRegistry *reg);

/* runner.c */
int  run_sh_handler(const char *script_path,
                    const cJSON *args_obj,
                    const AppConfig *cfg,
                    RunResult *res);
void free_run_result(RunResult *res);

/* helper funktion (defined in plugin.c) */
int set_cloexec(int fd);

#endif /* COMMON_H */

