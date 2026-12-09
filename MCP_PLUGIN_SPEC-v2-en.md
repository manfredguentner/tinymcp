# tinymcp – Interface: Server / Tool / Handler

This document describes the exact plugin interfaces for `tinymcp`.
All rules reflect the actual behavior of the C server (`plugin.c`, `runner.c`, `main.c`).

---

## 1. Directory Structure

The default base directory is `.` (can be changed with `-d <path>`).

Tools are loaded **once at server startup**. After modifying JSON files, the server (and possibly the client session) must be restarted.

```text
<base_dir>/
├── tools/
│   └── <toolname>.json       # Tool definition (required, .json extension)
└── handlers/
    └── <toolname>.sh         # Default handler script (regular file)
```

---

## 2. `server/tool` Interface (`tools/*.json`)

At server startup, all `*.json` files in `<base_dir>/tools/` are loaded.

Each file contains exactly one JSON object.

### Required Fields

- `name` (string, non-empty): Unique tool name (e.g. `"grep_files"`).
- `description` (string): Description for the LLM (purpose, parameters, and expected output format).
- `inputSchema` (object): Valid JSON Schema for `arguments` (`"type": "object"`).

### Optional Fields

- `title` (string): Display name of the tool.
- `handler` (string): Path to the handler script.
  - Must **not** contain `..` (otherwise it is ignored).
  - Starts with `/`: absolute path.
  - Relative path: relative to `<base_dir>` (e.g. `"scripts/search.sh"`).
  - If omitted: `<base_dir>/handlers/<name>.sh`.
- `annotations` (object): Additional metadata for the client.

### Forbidden Fields (IMPORTANT!)

- **Do NOT use `outputSchema`!**
  - `tinymcp` returns only text in `content[0].text` for `tools/call` and does **not** return `structuredContent`.
  - If `outputSchema` is present in the JSON file, the MCP client aborts the tool call with error `-32600` (*"has an output schema but did not return structured content"*).
  - If a specific output format is desired, describe it in `description` instead, for example as plain text or example JSON.

### Example: `tools/grep_files.json`

```json
{
  "name": "grep_files",
  "description": "Searches files in the working directory for a text pattern. Output on stdout is JSON: {\"matches\":[{\"file\":\"...\",\"line\":1,\"text\":\"...\"}]}",
  "inputSchema": {
    "type": "object",
    "properties": {
      "pattern": {
        "type": "string",
        "description": "Search term (fixed string, not a regex)"
      },
      "ignoreCase": {
        "type": "boolean",
        "description": "Ignore letter case",
        "default": true
      }
    },
    "required": ["pattern"],
    "additionalProperties": false
  }
}
```

---

## 3. `server/handler` Interface (Execution & Data Transfer)

### Important Runtime Rules

1. The handler is **always** started via `/bin/sh <script_path>` (POSIX shell).
   - Do not use Bash-specific syntax (`[[ ... ]]`, arrays, avoid `local`).
   - Other languages (e.g. Python) must be explicitly invoked from the `.sh` script (`exec python3 ...`).

2. The working directory (`pwd`) is the server's working directory.

3. Timeout: default `15000 ms` (`-t`).
   - If exceeded, the server sends `SIGTERM` to the process group and `SIGKILL` after 100 ms.

4. Output limit: default `1 MiB` (`-o`) for both `stdout` and `stderr`.
   - If either stream exceeds this limit, the process is immediately terminated with `SIGTERM` (`isError: true`).

### Input: How the Handler Receives Parameters

The server passes the `arguments` from `tools/call` in **two ways simultaneously**.

#### A) Via Environment Variables `ARG_<NAME>` (Top-Level Fields Only)

- Existing `ARG_*` variables inherited from the server environment are removed before startup.
- Each top-level key from `arguments` becomes `ARG_` + name:
  - camelCase is split: `ignoreCase` → `ARG_IGNORE_CASE`
  - Non-alphanumeric characters become `_`, everything is uppercased:
    `file-path` → `ARG_FILE_PATH`
- Value conversions:
  - String → unchanged text
  - Boolean → `"true"` or `"false"`
  - Number → string representation of the number
  - Array / Object → single-line JSON string
  - `null` → variable is **not** set
- **Limit:** values larger than `16384` bytes are **not** exported as `ARG_*` variables (they remain available via `stdin`).

#### B) Via `stdin` (Always Complete, Up to `max_body_bytes`, Default `2 MiB`)

- `stdin` always contains the **complete `arguments` JSON object** as a single line (or `{}` if no arguments were supplied).
- It is **not** a single parameter value.
- Recommended for nested objects, arrays, or values larger than `16384` bytes (for example, using `jq` or `python3` to parse).

### Output: How the Handler Returns Results

The server evaluates only the **exit code**, **`stdout`**, and **`stderr`**.

| Condition | `isError` | Content of `content[0].text` |
|------------|-----------|------------------------------|
| Timeout expired | `true` | `"Tool timeout after <ms> ms"` |
| `exit_code != 0` and `stderr` not empty | `true` | Contents of `stderr` (`stdout` is discarded) |
| `exit_code != 0` and `stderr` empty | `true` | Contents of `stdout` (or `"Handler exited with status <n>"` if empty) |
| `exit_code == 0` | `false` | Contents of `stdout` (`stderr` is discarded) |

**Rules for handlers:**

- Always write successful results to **stdout** and exit with **`exit 0`**.
- Always write error messages to **stderr** (`>&2`) and exit with **`exit 1`** (or any non-zero status).
- **`stdout` is not parsed by the server**; it is forwarded unchanged as text in `content[0].text`.
- The output format is described **only** in `description`, never via `outputSchema`.
- If structured output is desired (for example, filename + match information), emit JSON or another well-defined text format directly to `stdout`.
- **Pitfall with tools such as `grep` and `diff`:**
  `grep` returns exit code `1` when no matches are found. This must be handled explicitly in the script, otherwise the server will incorrectly report `isError: true`.

---

## 4. Complete Reference Example (`grep` → JSON on `stdout`)

This example uses only POSIX `sh` and `awk`, prevents shell injection, handles `grep` exit code `1`, and avoids `outputSchema`.

### `tools/grep_files.json`

```json
{
  "name": "grep_files",
  "description": "Searches files in the working directory for a text pattern. Output on stdout is JSON: {\"matches\":[{\"file\":\"...\",\"line\":1,\"text\":\"...\"}]}",
  "inputSchema": {
    "type": "object",
    "properties": {
      "pattern": {
        "type": "string",
        "description": "Search term (fixed string, not a regex)"
      },
      "ignoreCase": {
        "type": "boolean",
        "description": "Ignore letter case",
        "default": true
      }
    },
    "required": ["pattern"],
    "additionalProperties": false
  }
}
```

### `handlers/grep_files.sh`

```sh
#!/bin/sh
set -u

# 1. Read and validate parameters from ARG_*
PATTERN="${ARG_PATTERN:-}"
IGNORE_CASE="${ARG_IGNORE_CASE:-true}"

if [ -z "$PATTERN" ]; then
    printf 'Error: parameter "pattern" is missing or empty.\n' >&2
    exit 1
fi

# 2. Build flags safely
CASE_FLAG=""
if [ "$IGNORE_CASE" = "true" ]; then
    CASE_FLAG="-i"
fi

# 3. Execute grep (-F = fixed string, -H = filename, -n = line number)
#    '--' prevents a PATTERN beginning with '-' from being interpreted as an option.
OUT=$(grep -FHn $CASE_FLAG -- "$PATTERN" ./* 2>/dev/null)
RC=$?

# grep exit codes: 0 = match found, 1 = no matches, >=2 = actual error
if [ "$RC" -gt 1 ]; then
    printf 'Error while executing grep (code %d)\n' "$RC" >&2
    exit 1
fi

if [ "$RC" -eq 1 ] || [ -z "$OUT" ]; then
    printf '{"matches":[]}\n'
    exit 0
fi

# 4. Convert "file:line:text" output into JSON
#    Split only at the first two ':' characters.
printf '%s\n' "$OUT" | awk '
function json_escape(s,    t) {
    t = s
    gsub(/\\/, "\\\\", t)
    gsub(/"/, "\\\"", t)
    gsub(/\t/, "\\t", t)
    gsub(/\r/, "\\r", t)
    return t
}
BEGIN {
    printf "{\"matches\":["
    first = 1
}
{
    c1 = index($0, ":")
    if (c1 == 0) next
    file = substr($0, 1, c1 - 1)
    rest = substr($0, c1 + 1)

    c2 = index(rest, ":")
    if (c2 == 0) next
    line = substr(rest, 1, c2 - 1)
    text = substr(rest, c2 + 1)

    if (!first) printf ","
    first = 0
    printf "{\"file\":\"%s\",\"line\":%s,\"text\":\"%s\"}", json_escape(file), line, json_escape(text)
}
END {
    printf "]}\n"
}'
exit 0
```
