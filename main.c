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

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <getopt.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define MAX_HEADER_BYTES 16384
#define MAX_ACTIVE_CONNS 64

/* verbose is global */
int verbose = 0;

static volatile sig_atomic_t g_running = 1;
static AppConfig      g_cfg;
static PluginRegistry g_reg;

static pthread_mutex_t g_conn_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_active_conns = 0;

static void handle_signal(int sig) {
  (void)sig;
  g_running = 0;
}

static int send_all(int fd, const char *buf, size_t len) {
  size_t sent = 0;
  while (sent < len) {
    ssize_t n = send(fd, buf + sent, len - sent, 0);
    if (n > 0) {
      sent += (size_t)n;
    } else if (n < 0 && errno == EINTR) {
      continue;
    } else {
      return -1;
    }
  }
  return 0;
}

static void send_http(int fd, int status, const char *status_text,
                      const char *content_type, const char *body, 
                                                             size_t body_len) {
  char hdr[1024];
  int n = snprintf(hdr, sizeof(hdr),
    "HTTP/1.1 %d %s\r\n"
    "Access-Control-Allow-Origin: *\r\n"
    "Access-Control-Allow-Methods: POST, OPTIONS\r\n"
    "Access-Control-Allow-Headers: Content-Type, Accept, MCP-Protocol-Version, Mcp-Method, Mcp-Name\r\n"
    "MCP-Protocol-Version: " MCP_PROTOCOL_VERSION "\r\n"
    "%s%s%s"
    "Content-Length: %zu\r\n"
    "Connection: close\r\n\r\n",
    status, status_text,
    content_type ? "Content-Type: " : "",
    content_type ? content_type : "",
    content_type ? "\r\n" : "",
    body_len);

    if (n > 0) {
      send_all(fd, hdr, (size_t)n);
      if (body && body_len > 0) {
        send_all(fd, body, body_len);
      }
    }
}

static void send_json_rpc_result(int fd, const cJSON *id_item, 
                                                           cJSON *result_obj) {
  cJSON *resp = cJSON_CreateObject();
  cJSON_AddStringToObject(resp, "jsonrpc", "2.0");
  if (id_item) {
    cJSON_AddItemToObject(resp, "id", cJSON_Duplicate(id_item, 1));
  } else {
    cJSON_AddNullToObject(resp, "id");
  }
  cJSON_AddItemToObject(resp, "result", result_obj);

  char *out = cJSON_PrintUnformatted(resp);
  cJSON_Delete(resp);
  if (out) {
    send_http(fd, 200, "OK", "application/json; charset=utf-8", 
              out, strlen(out));
    free(out);
  } else {
    send_http(fd, 500, "Internal Server Error", "text/plain", "OOM\n", 4);
  }
}

static void send_json_rpc_error(int fd, int http_status, const char *http_text,
                           const cJSON *id_item, int code, const char *message,
                                                             cJSON *data_obj) {
  cJSON *resp = cJSON_CreateObject();
  cJSON_AddStringToObject(resp, "jsonrpc", "2.0");
  if (id_item) {
    cJSON_AddItemToObject(resp, "id", cJSON_Duplicate(id_item, 1));
  } else {
    cJSON_AddNullToObject(resp, "id");
  }

  cJSON *err = cJSON_CreateObject();
  cJSON_AddNumberToObject(err, "code", code);
  cJSON_AddStringToObject(err, "message", message);
  if (data_obj) {
    cJSON_AddItemToObject(err, "data", data_obj);
  }
  cJSON_AddItemToObject(resp, "error", err);

  char *out = cJSON_PrintUnformatted(resp);
  cJSON_Delete(resp);
  if (out) {
    send_http(fd, http_status, http_text, "application/json; charset=utf-8", 
              out, strlen(out));
    free(out);
  }
}

static cJSON *make_server_info_meta(void) {
  cJSON *meta = cJSON_CreateObject();
  cJSON *info = cJSON_CreateObject();
  cJSON_AddStringToObject(info, "name", g_cfg.server_name);
  cJSON_AddStringToObject(info, "version", MCP_SERVER_VERSION);
  cJSON_AddItemToObject(meta, "io.modelcontextprotocol/serverInfo", info);
  return meta;
}

static void handle_mcp(int fd, const char *body, size_t body_len) {
  cJSON *msg = cJSON_ParseWithLength(body, body_len);
  if (!msg) {
    send_json_rpc_error(fd, 400, "Bad Request", NULL, -32700, 
                        "Invalid JSON", NULL);
    return;
  }

  if (!cJSON_IsObject(msg)) {
    cJSON_Delete(msg);
    send_json_rpc_error(fd, 400, "Bad Request", NULL, -32600, 
    "Invalid JSON-RPC 2.0 Request", NULL);
    return;
  }

  cJSON *j_rpc    = cJSON_GetObjectItemCaseSensitive(msg, "jsonrpc");
  cJSON *j_method = cJSON_GetObjectItemCaseSensitive(msg, "method");
  cJSON *j_id     = cJSON_GetObjectItemCaseSensitive(msg, "id");
  cJSON *j_params = cJSON_GetObjectItemCaseSensitive(msg, "params");

  if (!cJSON_IsString(j_rpc) || strcmp(j_rpc->valuestring, "2.0") != 0 ||
      !cJSON_IsString(j_method)) {
    send_json_rpc_error(fd, 400, "Bad Request", j_id, -32600, 
                        "Invalid JSON-RPC 2.0 Request", NULL);
    cJSON_Delete(msg);
    return;
  }

  /* Notification (without id): no JSON-RPC-Response */
  if (!j_id) {
    send_http(fd, 202, "Accepted", NULL, NULL, 0);
    cJSON_Delete(msg);
    return;
  }

  const char *method = j_method->valuestring;
  cJSON *params = cJSON_IsObject(j_params) ? j_params : NULL;

  /* Validate protokollversion in _meta (if avilable) */
  if (params) {
    cJSON *meta = cJSON_GetObjectItemCaseSensitive(params, "_meta");
    if (cJSON_IsObject(meta)) {
        cJSON *pver = cJSON_GetObjectItemCaseSensitive(meta, "io.modelcontextprotocol/protocolVersion");
      if (cJSON_IsString(pver) &&
        strcmp(pver->valuestring, "2026-07-28") != 0 &&
        strcmp(pver->valuestring, "2025-11-25") != 0) {
        cJSON *data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "requested", pver->valuestring);
        send_json_rpc_error(fd, 400, "Bad Request", j_id, -32022,
                            "Unsupported protocol version", data);
        cJSON_Delete(msg);
        return;
      }
    }
  }

  if (strcmp(method, "server/discover") == 0) {
    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "resultType", "complete");

    cJSON *vers = cJSON_CreateArray();
    cJSON_AddItemToArray(vers, cJSON_CreateString("2026-07-28"));
    cJSON_AddItemToArray(vers, cJSON_CreateString("2025-11-25"));
    cJSON_AddItemToObject(res, "supportedVersions", vers);

    cJSON *caps = cJSON_CreateObject();
    cJSON_AddObjectToObject(caps, "tools");
    cJSON_AddItemToObject(res, "capabilities", caps);

    cJSON_AddNumberToObject(res, "ttlMs", 3600000);
    cJSON_AddStringToObject(res, "cacheScope", "public");
    cJSON_AddItemToObject(res, "_meta", make_server_info_meta());

    send_json_rpc_result(fd, j_id, res);
    cJSON_Delete(msg);
    return;
  }

  if (strcmp(method, "initialize") == 0) {
      const char *neg_ver = "2025-11-25";
    if (params) {
      cJSON *pv = cJSON_GetObjectItemCaseSensitive(params, "protocolVersion");
      if (cJSON_IsString(pv) &&
         (strcmp(pv->valuestring, "2026-07-28") == 0 || 
          strcmp(pv->valuestring, "2025-11-25") == 0)) {
        neg_ver = pv->valuestring;
      }
    }
    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "protocolVersion", neg_ver);
    cJSON *caps = cJSON_CreateObject();
    cJSON_AddObjectToObject(caps, "tools");
    cJSON_AddItemToObject(res, "capabilities", caps);
    cJSON *info = cJSON_CreateObject();
    cJSON_AddStringToObject(info, "name", g_cfg.server_name);
    cJSON_AddStringToObject(info, "version", MCP_SERVER_VERSION);
    cJSON_AddItemToObject(res, "serverInfo", info);

    send_json_rpc_result(fd, j_id, res);
    cJSON_Delete(msg);
    return;
  }

  if (strcmp(method, "ping") == 0) {
    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "resultType", "complete");
    cJSON_AddItemToObject(res, "_meta", make_server_info_meta());
    send_json_rpc_result(fd, j_id, res);
    cJSON_Delete(msg);
    return;
  }

  if (strcmp(method, "tools/list") == 0) {
    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "resultType", "complete");
    cJSON_AddItemToObject(res, "tools", build_tools_list_array(&g_reg));
    cJSON_AddNumberToObject(res, "ttlMs", 300000);
    cJSON_AddStringToObject(res, "cacheScope", "public");
    cJSON_AddItemToObject(res, "_meta", make_server_info_meta());

    send_json_rpc_result(fd, j_id, res);
    cJSON_Delete(msg);
    return;
  }

  if (strcmp(method, "tools/call") == 0) {
    cJSON *j_tname = params ? cJSON_GetObjectItemCaseSensitive(params, "name") : NULL;
    cJSON *j_args  = params ? cJSON_GetObjectItemCaseSensitive(params, "arguments") : NULL;

    if (!cJSON_IsString(j_tname) || !j_tname->valuestring[0]) {
      send_json_rpc_error(fd, 400, "Bad Request", j_id, -32602,
                          "Parameter 'name' missing or invalid", NULL);
      cJSON_Delete(msg);
      return;
    }

    if (verbose > 0) {
      if (verbose == 1) {
        fprintf(stderr, "[TOOL_CALL] %s\n", j_tname->valuestring);
      } else if (verbose == 2) {
        char *args_dbg = j_args ? cJSON_PrintUnformatted(j_args) : NULL;
        fprintf(stderr, "[TOOL_CALL] %s (args: %s)\n", j_tname->valuestring,
                args_dbg ? args_dbg : "(none)");
        free(args_dbg);
      }
    }

    const ToolDef *tool = find_tool(&g_reg, j_tname->valuestring);
    if (!tool) {
      cJSON *res = cJSON_CreateObject();
      cJSON_AddStringToObject(res, "resultType", "complete");
      cJSON_AddBoolToObject(res, "isError", 1);
      cJSON *content = cJSON_CreateArray();
      cJSON *item = cJSON_CreateObject();
      cJSON_AddStringToObject(item, "type", "text");
      char err_msg[256];
      snprintf(err_msg, sizeof(err_msg), "unknown tool: %s", j_tname->valuestring);
      cJSON_AddStringToObject(item, "text", err_msg);
      cJSON_AddItemToArray(content, item);
      cJSON_AddItemToObject(res, "content", content);
      send_json_rpc_result(fd, j_id, res);
      cJSON_Delete(msg);
      return;
    }

    RunResult rr;
    if (run_sh_handler(tool->handler_path, cJSON_IsObject(j_args) ? j_args : NULL, &g_cfg, &rr) != 0) {
      cJSON *res = cJSON_CreateObject();
      cJSON_AddStringToObject(res, "resultType", "complete");
      cJSON_AddBoolToObject(res, "isError", 1);
      cJSON *content = cJSON_CreateArray();
      cJSON *item = cJSON_CreateObject();
      cJSON_AddStringToObject(item, "type", "text");
      cJSON_AddStringToObject(item, "text", "internal error wehile stating handler");
      cJSON_AddItemToArray(content, item);
      cJSON_AddItemToObject(res, "content", content);
      send_json_rpc_result(fd, j_id, res);
      cJSON_Delete(msg);
      return;
    }

    int is_err = (rr.timed_out || rr.exit_code != 0);
    const char *text_out = "";
    char *combined_err = NULL;

    if (rr.timed_out) {
      combined_err = malloc(256);
      snprintf(combined_err, 256, "tool-timeout after %d ms", g_cfg.tool_timeout_ms);
      text_out = combined_err;
    } else if (rr.exit_code != 0) {
      if (rr.stderr_len > 0) {
        text_out = rr.stderr_buf;
      } else if (rr.stdout_len > 0) {
        text_out = rr.stdout_buf;
      } else {
        combined_err = malloc(128);
        snprintf(combined_err, 128, "Handler ends with exit-code %d", rr.exit_code);
        text_out = combined_err;
      }
    } else {
      text_out = rr.stdout_buf;
    }

    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "resultType", "complete");
    cJSON_AddBoolToObject(res, "isError", is_err);
    cJSON *content = cJSON_CreateArray();
    cJSON *item = cJSON_CreateObject();
    cJSON_AddStringToObject(item, "type", "text");
    cJSON_AddStringToObject(item, "text", text_out);
    cJSON_AddItemToArray(content, item);
    cJSON_AddItemToObject(res, "content", content);

    send_json_rpc_result(fd, j_id, res);

    free(combined_err);
    free_run_result(&rr);
    cJSON_Delete(msg);
    return;
  }

  char unknown[256];
  snprintf(unknown, sizeof(unknown), "unknown method: %s", method);
  send_json_rpc_error(fd, 200, "OK", j_id, -32601, unknown, NULL);
  cJSON_Delete(msg);
}

static char *find_header_end(char *buf, size_t len) {
  if (len < 4) return NULL;
  for (size_t i = 0; i <= len - 4; i++) {
    if (buf[i] == '\r' && buf[i + 1] == '\n' && 
        buf[i + 2] == '\r' && buf[i + 3] == '\n') {
      return buf + i;
    }
  }
  return NULL;
}

static const char *get_header_ci(const char *headers, size_t headers_len, const char *name) {
  size_t nlen = strlen(name);
  const char *p = headers;
  const char *end = headers + headers_len;

  while (p < end) {
    const char *eol = memchr(p, '\n', (size_t)(end - p));
    size_t line_len = eol ? (size_t)(eol - p) : (size_t)(end - p);
    if (line_len > nlen + 1 && strncasecmp(p, name, nlen) == 0 && p[nlen] == ':') {
      const char *val = p + nlen + 1;
      while (val < p + line_len && (*val == ' ' || *val == '\t')) val++;
        return val;
      }
      if (!eol) break;
      p = eol + 1;
  }
  return NULL;
}

static void *client_thread(void *arg) {
  int fd = *(int *)arg;
  free(arg);

  struct timeval tv = {30, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  char *hdr_buf = malloc(MAX_HEADER_BYTES + 1);
  if (!hdr_buf) {
    close(fd);
    goto done;
  }

  size_t total = 0;
  char *hdr_end = NULL;

  while (total < MAX_HEADER_BYTES) {
    ssize_t r = recv(fd, hdr_buf + total, MAX_HEADER_BYTES - total, 0);
    if (r > 0) {
      total += (size_t)r;
      hdr_buf[total] = '\0';
      hdr_end = find_header_end(hdr_buf, total);
      if (hdr_end) break;
    } else if (r < 0 && errno == EINTR) {
      continue;
    } else {
      break;
    }
  }

  if (!hdr_end) {
    if (total >= MAX_HEADER_BYTES) {
      send_http(fd, 431, "Request Header Fields Too Large", "text/plain", 
                "Header too large\n", 17);
    }
    free(hdr_buf);
    close(fd);
    goto done;
  }

  size_t hdr_len = (size_t)(hdr_end - hdr_buf);
  const char *body_start = hdr_end + 4;
  size_t already_read = total - (hdr_len + 4);

  /* Request-Line parsing: METHOD PATH HTTP/1.x */
  char *line_end = memchr(hdr_buf, '\r', hdr_len);
  if (!line_end) line_end = memchr(hdr_buf, '\n', hdr_len);
  if (!line_end) {
    send_http(fd, 400, "Bad Request", "text/plain", "Malformed request\n", 18);
    free(hdr_buf);
    close(fd);
    goto done;
  }
  *line_end = '\0';

  char method[16] = {0};
  char raw_url[512] = {0};
  if (sscanf(hdr_buf, "%15s %511s", method, raw_url) != 2) {
    send_http(fd, 400, "Bad Request", "text/plain", "Malformed request line\n",
              23);
    free(hdr_buf);
    close(fd);
    goto done;
  }

  char *q = strchr(raw_url, '?');
  if (q) *q = '\0';

  if (strcmp(method, "OPTIONS") == 0) {
    send_http(fd, 204, "No Content", NULL, NULL, 0);
    free(hdr_buf);
    close(fd);
    goto done;
  }

  if (strcmp(raw_url, "/mcp") != 0 && strcmp(raw_url, "/") != 0) {
    send_http(fd, 404, "Not Found", "text/plain; charset=utf-8", 
              "Not found. Use /mcp.\n", 21);
    free(hdr_buf);
    close(fd);
    goto done;
  }

  if (strcmp(method, "POST") != 0) {
    send_http(fd, 405, "Method Not Allowed", "text/plain; charset=utf-8",
              "Method not allowed. Use POST.\n", 30);
    free(hdr_buf);
    close(fd);
    goto done;
  }

  const char *hdr_after_req = line_end + 1;
  size_t hdr_rem_len = (size_t)(hdr_end - hdr_after_req);

  const char *te_val = get_header_ci(hdr_after_req, hdr_rem_len, "Transfer-Encoding");
  if (te_val && strncasecmp(te_val, "chunked", 7) == 0) {
    send_http(fd, 501, "Not Implemented", "text/plain", 
              "Chunked encoding not supported\n", 31);
    free(hdr_buf);
    close(fd);
    goto done;
  }

  const char *cl_val = get_header_ci(hdr_after_req, hdr_rem_len, "Content-Length");
  if (!cl_val) {
    send_http(fd, 411, "Length Required", "text/plain", 
              "Content-Length required\n", 24);
    free(hdr_buf);
    close(fd);
    goto done;
  }

  errno = 0;
  char *endp = NULL;
  unsigned long long cl = strtoull(cl_val, &endp, 10);
  if (errno != 0 || endp == cl_val) {
    send_http(fd, 400, "Bad Request", "text/plain", 
              "Invalid Content-Length\n", 23);
    free(hdr_buf);
    close(fd);
    goto done;
  }

  if (cl > g_cfg.max_body_bytes) {
    send_http(fd, 413, "Payload Too Large", "text/plain; charset=utf-8",
              "Request-Body exceeds maxBodyBytes\n", 41);
    free(hdr_buf);
    close(fd);
    goto done;
  }

  const char *exp_val = get_header_ci(hdr_after_req, hdr_rem_len, "Expect");
  if (exp_val && strncasecmp(exp_val, "100-continue", 12) == 0) {
    const char *cont = "HTTP/1.1 100 Continue\r\n\r\n";
    send_all(fd, cont, strlen(cont));
  }

  size_t body_len = (size_t)cl;
  char *body = malloc(body_len + 1);
  if (!body) {
    send_http(fd, 500, "Internal Server Error", "text/plain", "OOM\n", 4);
    free(hdr_buf);
    close(fd);
    goto done;
  }

  size_t copied = already_read < body_len ? already_read : body_len;
  if (copied > 0) {
    memcpy(body, body_start, copied);
  }
  free(hdr_buf);

  while (copied < body_len) {
    ssize_t r = recv(fd, body + copied, body_len - copied, 0);
    if (r > 0) {
      copied += (size_t)r;
    } else if (r < 0 && errno == EINTR) {
      continue;
    } else {
      free(body);
      close(fd);
      goto done;
    }
  }
  body[body_len] = '\0';

  handle_mcp(fd, body, body_len);

  free(body);
  close(fd);

done:
  pthread_mutex_lock(&g_conn_lock);
  g_active_conns--;
  pthread_mutex_unlock(&g_conn_lock);
  return NULL;
}

static int parse_size_arg(const char *str, size_t min_val, size_t *out) {
  if (!str || !*str || str[0] == '-') return -1;
  errno = 0;
  char *end = NULL;
  unsigned long long val = strtoull(str, &end, 10);
  if (errno != 0 || end == str || *end != '\0' || val < min_val || 
                                                  val > SIZE_MAX) {
    return -1;
  }
  *out = (size_t)val;
  return 0;
}

static int parse_int_arg(const char *str, int min_val, int max_val, int *out) {
  if (!str || !*str) return -1;
  errno = 0;
  char *end = NULL;
  long val = strtol(str, &end, 10);
  if (errno != 0 || end == str || *end != '\0' || val < min_val || 
                                                  val > max_val) {
    return -1;
  }
  *out = (int)val;
  return 0;
}

static void usage(const char *prog) {
  printf("Usage: %s [-h] [OPTIONS]\n", prog);
  printf(" -b bytes   max_body_bytes. default: %d\n", 2 * 1024 * 1024);
  printf(" -d path    path to directory with tools and handlers (default: .)\n");
  printf(" -h         Display this help message\n");
  printf(" -i ip-addr IP address to run on. default: 127.0.0.1\n");
  printf(" -n name    server name. default: %s\n", MCP_SERVER_NAME);
  printf(" -o bytes   max_output_bytes. default: %d\n", 1024 * 1024);
  printf(" -p port    port to listen on. default: 8000\n");
  printf(" -t ms      tool_timeout_ms. default: 15000\n");
  printf(" -v         verbose. Prints the used tools to stderr.\n");
  printf(" -V         very verbose. Prints also the payload for debugging\n");
}

int main(int argc, char *argv[]) {
  init_config(&g_cfg);

  opterr = 0;
  int op;
  while ((op = getopt(argc, argv, "b:d:hi:n:o:p:t:vV")) != -1) {
    switch (op) {
      case 'b':
        if (parse_size_arg(optarg, 1024, &g_cfg.max_body_bytes) != 0) {
          fprintf(stderr, "Ungültiger Wert für -b (min. 1024): %s\n", optarg);
          return 1;
        }
        break;
        case 'd':
          g_cfg.base_dir = optarg;
          break;
        case 'h':
          usage(argv[0]);
          return 0;
        case 'i':
          g_cfg.bind_ip = optarg;
          break;
        case 'n':
          g_cfg.server_name = optarg;
          break;
        case 'o':
          if (parse_size_arg(optarg, 1024, &g_cfg.max_output_bytes) != 0) {
            fprintf(stderr, "Invalid value for -o (min. 1024): %s\n", optarg);
            return 1;
          }
          break;
        case 'p':
          if (parse_int_arg(optarg, 1, 65535, &g_cfg.port) != 0) {
            fprintf(stderr, "Invalid port number -p (1-65535): %s\n", optarg);
            return 1;
          }
          break;
        case 't':
          if (parse_int_arg(optarg, 100, 3600000, 
                                                &g_cfg.tool_timeout_ms) != 0) {
             fprintf(stderr, "-t invalid timeout (min. 100 ms): %s\n", optarg);
             return 1;
          }
          break;
        case 'v':
          verbose = 1;
          break;
        case 'V':
          verbose = 2;
          break;
        case '?':
          if (optopt == 'b' || optopt == 'd' || optopt == 'i' ||
              optopt == 'n' || optopt == 'o' || optopt == 'p' || 
              optopt == 't') {
            fprintf(stderr, "Option -%c requires an argument.\n", optopt);
          } else if (isprint(optopt)) {
            fprintf(stderr, "Unknown option `-%c'.\n", optopt);
          } else {
            fprintf(stderr, "Unknown option character `\\x%x'.\n", optopt);
          }
          return 1;
        default:
          abort();
    }
  }

  signal(SIGPIPE, SIG_IGN);

  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = handle_signal;
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);

  if (load_plugins(g_cfg.base_dir, &g_reg) != 0) {
    fprintf(stderr, "Fehler beim Laden der Plugins\n");
    free_plugins(&g_reg);
    return 1;
  }

  int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (listen_fd < 0) {
    perror("socket");
    free_plugins(&g_reg);
    return 1;
  }
  set_cloexec(listen_fd);

  int opt = 1;
  setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  if (inet_pton(AF_INET, g_cfg.bind_ip, &addr.sin_addr) != 1) {
    fprintf(stderr, "Invalid IPv4-Address für -i: %s\n", g_cfg.bind_ip);
    close(listen_fd);
    free_plugins(&g_reg);
    return 1;
  }
  addr.sin_port = htons((uint16_t)g_cfg.port);

  if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
    perror("bind");
    close(listen_fd);
    free_plugins(&g_reg);
    return 1;
  }

  if (listen(listen_fd, 128) != 0) {
    perror("listen");
    close(listen_fd);
    free_plugins(&g_reg);
    return 1;
  }

  fprintf(stderr, "[INFO] MCP 2.0 server '%s' started on %s:%d..\n",
            g_cfg.server_name, g_cfg.bind_ip, g_cfg.port);

  printf("Listening on http://%s:%d/mcp\n", g_cfg.bind_ip, g_cfg.port);
  fflush(stdout);

  while (g_running) {
    struct pollfd pfd = { .fd = listen_fd, .events = POLLIN, .revents = 0 };
    int rc = poll(&pfd, 1, 500);
    if (rc <= 0) continue;

      int client_fd = accept(listen_fd, NULL, NULL);
      if (client_fd < 0) continue;
      set_cloexec(client_fd);

      pthread_mutex_lock(&g_conn_lock);
      if (g_active_conns >= MAX_ACTIVE_CONNS) {
        pthread_mutex_unlock(&g_conn_lock);
        send_http(client_fd, 503, "Service Unavailable",
                  "text/plain", "Server busy\n", 12);
        close(client_fd);
        continue;
      }
      g_active_conns++;
      pthread_mutex_unlock(&g_conn_lock);

      int *pfd_arg = malloc(sizeof(int));
      if (!pfd_arg) {
        close(client_fd);
        pthread_mutex_lock(&g_conn_lock);
        g_active_conns--;
        pthread_mutex_unlock(&g_conn_lock);
        continue;
      }
      *pfd_arg = client_fd;

      pthread_t tid;
      pthread_attr_t attr;
      pthread_attr_init(&attr);
      pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
      if (pthread_create(&tid, &attr, client_thread, pfd_arg) != 0) {
        free(pfd_arg);
        close(client_fd);
        pthread_mutex_lock(&g_conn_lock);
        g_active_conns--;
        pthread_mutex_unlock(&g_conn_lock);
      }
      pthread_attr_destroy(&attr);
  }

  fprintf(stderr, "[INFO] server shutting down...\n");
  close(listen_fd);

  /* wait till the running requests are done */
  for (int i = 0; i < 50; i++) {
    pthread_mutex_lock(&g_conn_lock);
    int active = g_active_conns;
    pthread_mutex_unlock(&g_conn_lock);
    if (active == 0) break;
    struct timespec ts = {0, 100 * 1000000L};
    nanosleep(&ts, NULL);
  }

  free_plugins(&g_reg);
  /* Thats all folks */
  return 0;
}

