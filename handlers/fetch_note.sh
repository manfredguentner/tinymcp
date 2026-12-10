#!/bin/sh
set -u

# jq required

# 1. Read input from stdin
INPUT_JSON=$(cat)

# 2. Extract filename
FILENAME=$(echo "$INPUT_JSON" | jq -r '.filename // empty')

# Validation: Check if filename is present
if [ -z "$FILENAME" ]; then
    printf 'Error: The "filename" field in the input JSON is empty or missing.\n' >&2
    exit 1
fi

# 3. Check if the file exists and is readable
if [ ! -f "$FILENAME" ]; then
    printf 'Error: File "%s" not found.\n' "$FILENAME" >&2
    exit 1
fi

# 4. Output content
# We output the content directly to stdout (no JSON, as requested).
if cat "$FILENAME"; then
    exit 0
else
    printf 'Error reading file "%s".\n' "$FILENAME" >&2
    exit 1
fi

