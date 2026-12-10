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
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
  THE SOFTWARE.
*/                                                                              
/* tinymcp */
/* MCP 2.0 tool server with plugin support */
/* MCP 2.0 and cJSON integration supported by AI */                             

#include "common.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000LL);
}

static int set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/* Converts e.g. ("ARG_", "offset_line") -> "ARG_OFFSET_LINE" */
static char *make_env_entry(const char *prefix, const char *key, const char *val) {
    size_t plen = strlen(prefix);
    size_t klen = strlen(key);
    size_t vlen = strlen(val);

    /* Worst-case klen*2 for camelCase '_' + '=' + NUL */
    char *out = malloc(plen + klen * 2 + 1 + vlen + 1);
    if (!out) return NULL;

    memcpy(out, prefix, plen);
    size_t pos = plen;

    for (size_t i = 0; i < klen; i++) {
        unsigned char c = (unsigned char)key[i];
        if (i > 0 && isupper(c) && islower((unsigned char)key[i - 1])) {
            out[pos++] = '_';
        }
        if (isalnum(c)) {
            out[pos++] = (char)toupper(c);
        } else {
            out[pos++] = '_';
        }
    }

    out[pos++] = '=';
    memcpy(out + pos, val, vlen);
    out[pos + vlen] = '\0';
    return out;
}

typedef struct {
    char **items;
    size_t count;
    size_t cap;
} EnvList;

static int env_push_raw(EnvList *list, char *entry) {
    if (!entry) return -1;
    if (list->count + 1 >= list->cap) {
        size_t new_cap = list->cap ? list->cap * 2 : 32;
        char **grown = realloc(list->items, new_cap * sizeof(char *));
        if (!grown) {
            free(entry);
            return -1;
        }
        list->items = grown;
        list->cap = new_cap;
    }
    list->items[list->count++] = entry;
    list->items[list->count] = NULL;
    return 0;
}

#define MAX_ENV_VAL_LEN 16384

static void env_push_json_object(EnvList *list,
                                 const char *prefix, const cJSON *obj) {
    if (!obj || !cJSON_IsObject(obj)) return;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, obj) {
        if (!item->string) continue;

        if (cJSON_IsString(item)) {
            if (strlen(item->valuestring) <= MAX_ENV_VAL_LEN) {
                env_push_raw(list, make_env_entry(prefix, item->string, item->valuestring));
            }
        } else if (cJSON_IsBool(item)) {
            env_push_raw(list, make_env_entry(prefix, item->string, cJSON_IsTrue(item) ? "true" : "false"));
        } else if (cJSON_IsNumber(item)) {
            char *num_str = cJSON_PrintUnformatted(item);
            if (num_str) {
                if (strlen(num_str) <= MAX_ENV_VAL_LEN) {
                    env_push_raw(list, make_env_entry(prefix, item->string, num_str));
                }
                free(num_str);
            }
        } else if (cJSON_IsArray(item) || cJSON_IsObject(item)) {
            char *json_str = cJSON_PrintUnformatted(item);
            if (json_str) {
                if (strlen(json_str) <= MAX_ENV_VAL_LEN) {
                    env_push_raw(list, make_env_entry(prefix, item->string, json_str));
                }
                free(json_str);
            }
        }
    }
}

static char **build_child_env(const AppConfig *cfg, const cJSON *args_obj) {
    (void)cfg;
    EnvList list = {0};
    int has_path = 0;

    if (environ) {
        for (char **e = environ; *e; e++) {
            if (strncmp(*e, "ARG_", 4) == 0) {
                continue;
            }
            if (strncmp(*e, "PATH=", 5) == 0) has_path = 1;
            env_push_raw(&list, strdup(*e));
        }
    }
    if (!has_path) {
        env_push_raw(&list, strdup("PATH=/usr/local/bin:/usr/bin:/bin"));
    }

    env_push_json_object(&list, "ARG_", args_obj);

    if (!list.items) {
        list.items = calloc(1, sizeof(char *));
    }
    return list.items;
}

static void free_env(char **envp) {
    if (!envp) return;
    for (size_t i = 0; envp[i]; i++) {
        free(envp[i]);
    }
    free(envp);
}

static int append_buf(char **buf, size_t *len, size_t *cap,
                      const char *data, size_t n, size_t limit, int *truncated) {
    if (n == 0) return 0;
    size_t avail = (*len < limit) ? (limit - *len) : 0;
    if (n > avail) {
        n = avail;
        *truncated = 1;
    }
    if (n == 0) return 0;

    if (*len + n + 1 > *cap) {
        size_t new_cap = (*cap == 0) ? 4096 : *cap * 2;
        while (new_cap < *len + n + 1) new_cap *= 2;
        if (new_cap > limit + 1) new_cap = limit + 1;
        char *grown = realloc(*buf, new_cap);
        if (!grown) return -1;
        *buf = grown;
        *cap = new_cap;
    }
    memcpy(*buf + *len, data, n);
    *len += n;
    (*buf)[*len] = '\0';
    return 0;
}

int run_sh_handler(const char *script_path,
                   const cJSON *args_obj,
                   const AppConfig *cfg,
                   RunResult *res) {
    memset(res, 0, sizeof(*res));
    res->exit_code = -1;

    char *stdin_str = args_obj ? cJSON_PrintUnformatted(args_obj) : strdup("{}");
    if (!stdin_str) stdin_str = strdup("{}");
    size_t stdin_len = strlen(stdin_str);
    size_t stdin_off = 0;

    char **envp = build_child_env(cfg, args_obj);
    if (!envp) {
        free(stdin_str);
        return -1;
    }

    int in_pipe[2]  = {-1, -1};
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};

    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0 || pipe(err_pipe) != 0) {
        for (int i = 0; i < 2; i++) {
            if (in_pipe[i] >= 0) close(in_pipe[i]);
            if (out_pipe[i] >= 0) close(out_pipe[i]);
            if (err_pipe[i] >= 0) close(err_pipe[i]);
        }
        free_env(envp);
        free(stdin_str);
        return -1;
    }

    for (int i = 0; i < 2; i++) {
        set_cloexec(in_pipe[i]);
        set_cloexec(out_pipe[i]);
        set_cloexec(err_pipe[i]);
    }

    pid_t pid = fork();
    if (pid < 0) {
        for (int i = 0; i < 2; i++) {
            close(in_pipe[i]);
            close(out_pipe[i]);
            close(err_pipe[i]);
        }
        free_env(envp);
        free(stdin_str);
        return -1;
    }

    if (pid == 0) {
        /* child process: async-signal-safe calls exclusively */
        setpgid(0, 0);

        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(err_pipe[1], STDERR_FILENO);

        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        close(err_pipe[0]);
        close(err_pipe[1]);

        char *const argv[] = {"/bin/sh", (char *)script_path, NULL};
        execve("/bin/sh", argv, envp);
        _exit(127);
    }

    /* Parent process */
    close(in_pipe[0]);
    close(out_pipe[1]);
    close(err_pipe[1]);

    free_env(envp);

    int in_fd  = in_pipe[1];
    int out_fd = out_pipe[0];
    int err_fd = err_pipe[0];

    set_nonblock(in_fd);
    set_nonblock(out_fd);
    set_nonblock(err_fd);

    size_t out_cap = 0, err_cap = 0;
    size_t max_out = cfg->max_output_bytes;
    long long deadline = now_ms() + cfg->tool_timeout_ms;

    while (in_fd >= 0 || out_fd >= 0 || err_fd >= 0) {
        struct pollfd pfds[3];
        nfds_t nfds = 0;
        int idx_in = -1, idx_out = -1, idx_err = -1;

        if (in_fd >= 0) {
            idx_in = (int)nfds;
            pfds[nfds].fd = in_fd;
            pfds[nfds].events = POLLOUT;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (out_fd >= 0) {
            idx_out = (int)nfds;
            pfds[nfds].fd = out_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (err_fd >= 0) {
            idx_err = (int)nfds;
            pfds[nfds].fd = err_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }

        long long rem = deadline - now_ms();
        if (rem <= 0) {
            res->timed_out = 1;
            kill(-pid, SIGTERM);
            struct timespec ts = {0, 100 * 1000000L};
            nanosleep(&ts, NULL);
            if (waitpid(pid, NULL, WNOHANG) == 0) {
                kill(-pid, SIGKILL);
            }
            break;
        }

        int rc = poll(pfds, nfds, (int)rem);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (idx_in >= 0 && (pfds[idx_in].revents & (POLLOUT | POLLERR | POLLHUP))) {
            if (stdin_off < stdin_len) {
                ssize_t w = write(in_fd, stdin_str + stdin_off, stdin_len - stdin_off);
                if (w > 0) {
                    stdin_off += (size_t)w;
                } else if (w < 0 && errno != EAGAIN && errno != EINTR) {
                    close(in_fd);
                    in_fd = -1;
                }
            }
            if (in_fd >= 0 && stdin_off >= stdin_len) {
                close(in_fd);
                in_fd = -1;
            }
        }

        if (idx_out >= 0 && (pfds[idx_out].revents & (POLLIN | POLLHUP | POLLERR))) {
            char tmp[4096];
            for (;;) {
                ssize_t r = read(out_fd, tmp, sizeof(tmp));
                if (r > 0) {
                    append_buf(&res->stdout_buf, &res->stdout_len, &out_cap,
                               tmp, (size_t)r, max_out, &res->truncated);
                } else if (r == 0) {
                    close(out_fd);
                    out_fd = -1;
                    break;
                } else {
                    if (errno == EAGAIN || errno == EINTR) break;
                    close(out_fd);
                    out_fd = -1;
                    break;
                }
            }
        }

        if (idx_err >= 0 && (pfds[idx_err].revents & (POLLIN | POLLHUP | POLLERR))) {
            char tmp[4096];
            for (;;) {
                ssize_t r = read(err_fd, tmp, sizeof(tmp));
                if (r > 0) {
                    append_buf(&res->stderr_buf, &res->stderr_len, &err_cap,
                               tmp, (size_t)r, max_out, &res->truncated);
                } else if (r == 0) {
                    close(err_fd);
                    err_fd = -1;
                    break;
                } else {
                    if (errno == EAGAIN || errno == EINTR) break;
                    close(err_fd);
                    err_fd = -1;
                    break;
                }
            }
        }

        if (res->truncated) {
            kill(-pid, SIGTERM);
            break;
        }
    }

    if (in_fd >= 0) close(in_fd);
    if (out_fd >= 0) close(out_fd);
    if (err_fd >= 0) close(err_fd);
    free(stdin_str);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) break;
    }

    if (WIFEXITED(status)) {
        res->exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        res->exit_code = 128 + WTERMSIG(status);
    }

    if (!res->stdout_buf) res->stdout_buf = strdup("");
    if (!res->stderr_buf) res->stderr_buf = strdup("");

    return 0;
}

void free_run_result(RunResult *res) {
    if (!res) return;
    free(res->stdout_buf);
    free(res->stderr_buf);
    res->stdout_buf = NULL;
    res->stderr_buf = NULL;
}

