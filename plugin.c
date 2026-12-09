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

#include "common.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int set_cloexec(int fd) {
    int flags = fcntl(fd, F_GETFD);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

static char *read_file_all(const char *path, size_t max_bytes, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz < 0 || (size_t)sz > max_bytes) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);

    char *buf = malloc((size_t)sz + 1);
    if (!buf) {
        fclose(fp);
        return NULL;
    }

    size_t n = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

static int ends_with(const char *s, const char *suffix) {
    size_t slen = strlen(s);
    size_t flen = strlen(suffix);
    if (slen < flen) return 0;
    return strcmp(s + (slen - flen), suffix) == 0;
}

static int is_regular_file(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return S_ISREG(st.st_mode);
}

void init_config(AppConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->port             = 8000;
    cfg->max_body_bytes   = 2 * 1024 * 1024;
    cfg->tool_timeout_ms  = 15000;
    cfg->max_output_bytes = 1024 * 1024;
    cfg->bind_ip          = "127.0.0.1";
    cfg->base_dir         = ".";
    cfg->server_name      = MCP_SERVER_NAME;

    const char *env_port = getenv("PORT");
    if (env_port) {
        int p = atoi(env_port);
        if (p > 0 && p <= 65535) {
            cfg->port = p;
        }
    }
}

int load_plugins(const char *base_dir, PluginRegistry *reg) {
    memset(reg, 0, sizeof(*reg));

    char clean_base[512];
    snprintf(clean_base, sizeof(clean_base), "%s",
             (base_dir && *base_dir) ? base_dir : ".");
    size_t blen = strlen(clean_base);
    while (blen > 1 && clean_base[blen - 1] == '/') {
        clean_base[--blen] = '\0';
    }

    char tools_dir[1024];
    int tn = snprintf(tools_dir, sizeof(tools_dir), "%s/tools", clean_base);
    if (tn < 0 || (size_t)tn >= sizeof(tools_dir)) {
        fprintf(stderr, "[PLUGIN] base path to long: %s\n", clean_base);
        return -1;
    }

    DIR *dir = opendir(tools_dir);
    if (!dir) {
        fprintf(stderr, "[PLUGIN] directory %s not found: %s\n", tools_dir, strerror(errno));
        return 0;
    }

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (!ends_with(ent->d_name, ".json")) continue;

        char json_path[2048];
        int pn = snprintf(json_path, sizeof(json_path), "%s/%s", tools_dir, ent->d_name);
        if (pn < 0 || (size_t)pn >= sizeof(json_path)) continue;

        size_t len = 0;
        char *raw = read_file_all(json_path, 1024 * 1024, &len);
        if (!raw) {
            fprintf(stderr, "[PLUGIN] Cant read %s \n", json_path);
            continue;
        }

        cJSON *def = cJSON_ParseWithLength(raw, len);
        free(raw);
        if (!def || !cJSON_IsObject(def)) {
            fprintf(stderr, "[PLUGIN] Invalid JSON in %s\n", json_path);
            cJSON_Delete(def);
            continue;
        }

        cJSON *j_name   = cJSON_GetObjectItemCaseSensitive(def, "name");
        cJSON *j_desc   = cJSON_GetObjectItemCaseSensitive(def, "description");
        cJSON *j_schema = cJSON_GetObjectItemCaseSensitive(def, "inputSchema");

        if (!cJSON_IsString(j_name) || !j_name->valuestring[0] ||
            !cJSON_IsString(j_desc) ||
            !cJSON_IsObject(j_schema)) {
            fprintf(stderr, "[PLUGIN] Ignoring %s: name, description oder inputSchema missing\n", ent->d_name);
            cJSON_Delete(def);
            continue;
        }

        char handler_buf[2048];
        int hn = -1;
        cJSON *j_handler = cJSON_GetObjectItemCaseSensitive(def, "handler");
        if (cJSON_IsString(j_handler) && j_handler->valuestring[0]) {
            if (strstr(j_handler->valuestring, "..") != NULL) {
                fprintf(stderr, "[PLUGIN] Ingnored unsafe handler path in %s \n", ent->d_name);
                cJSON_Delete(def);
                continue;
            }
            if (j_handler->valuestring[0] == '/') {
                hn = snprintf(handler_buf, sizeof(handler_buf), "%s", j_handler->valuestring);
            } else {
                hn = snprintf(handler_buf, sizeof(handler_buf), "%s/%s", clean_base, j_handler->valuestring);
            }
        } else {
            hn = snprintf(handler_buf, sizeof(handler_buf), "%s/handlers/%s.sh",
                          clean_base, j_name->valuestring);
        }

        if (hn < 0 || (size_t)hn >= sizeof(handler_buf)) {
            fprintf(stderr, "[PLUGIN] Handler paht to long in %s\n", ent->d_name);
            cJSON_Delete(def);
            continue;
        }

        if (!is_regular_file(handler_buf)) {
            fprintf(stderr, "[PLUGIN] Handler not found: %s (Tool: %s)\n", handler_buf, j_name->valuestring);
            cJSON_Delete(def);
            continue;
        }

        ToolDef *grown = realloc(reg->tools, (reg->count + 1) * sizeof(ToolDef));
        if (!grown) {
            cJSON_Delete(def);
            closedir(dir);
            return -1;
        }
        reg->tools = grown;

        ToolDef *t = &reg->tools[reg->count];
        memset(t, 0, sizeof(*t));
        t->name         = strdup(j_name->valuestring);
        t->description  = strdup(j_desc->valuestring);
        t->handler_path = strdup(handler_buf);

        cJSON *j_title = cJSON_GetObjectItemCaseSensitive(def, "title");
        if (cJSON_IsString(j_title)) t->title = strdup(j_title->valuestring);

        t->input_schema = cJSON_Duplicate(j_schema, 1);

        cJSON *j_out = cJSON_GetObjectItemCaseSensitive(def, "outputSchema");
        if (cJSON_IsObject(j_out)) t->output_schema = cJSON_Duplicate(j_out, 1);

        cJSON *j_ann = cJSON_GetObjectItemCaseSensitive(def, "annotations");
        if (cJSON_IsObject(j_ann)) t->annotations = cJSON_Duplicate(j_ann, 1);

        reg->count++;
        fprintf(stderr, "[PLUGIN] Tool loaded: %s -> %s\n", t->name, t->handler_path);
        cJSON_Delete(def);
    }

    closedir(dir);
    fprintf(stderr, "[PLUGIN] Tools loaded: %zu tools\n", reg->count);
    return 0;
}

void free_plugins(PluginRegistry *reg) {
    if (!reg) return;
    for (size_t i = 0; i < reg->count; i++) {
        free(reg->tools[i].name);
        free(reg->tools[i].title);
        free(reg->tools[i].description);
        free(reg->tools[i].handler_path);
        cJSON_Delete(reg->tools[i].input_schema);
        cJSON_Delete(reg->tools[i].output_schema);
        cJSON_Delete(reg->tools[i].annotations);
    }
    free(reg->tools);
    reg->tools = NULL;
    reg->count = 0;
}

const ToolDef *find_tool(const PluginRegistry *reg, const char *name) {
    if (!reg || !name) return NULL;
    for (size_t i = 0; i < reg->count; i++) {
        if (strcmp(reg->tools[i].name, name) == 0) {
            return &reg->tools[i];
        }
    }
    return NULL;
}

cJSON *build_tools_list_array(const PluginRegistry *reg) {
    cJSON *arr = cJSON_CreateArray();
    if (!arr) return NULL;

    for (size_t i = 0; i < reg->count; i++) {
        const ToolDef *t = &reg->tools[i];
        cJSON *obj = cJSON_CreateObject();
        cJSON_AddStringToObject(obj, "name", t->name);
        if (t->title) cJSON_AddStringToObject(obj, "title", t->title);
        cJSON_AddStringToObject(obj, "description", t->description);
        cJSON_AddItemToObject(obj, "inputSchema", cJSON_Duplicate(t->input_schema, 1));
        if (t->output_schema) {
            cJSON_AddItemToObject(obj, "outputSchema", cJSON_Duplicate(t->output_schema, 1));
        }
        if (t->annotations) {
            cJSON_AddItemToObject(obj, "annotations", cJSON_Duplicate(t->annotations, 1));
        }
        cJSON_AddItemToArray(arr, obj);
    }
    return arr;
}

