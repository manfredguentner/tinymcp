#!/bin/sh
set -u

# jq required

# 1. Read input from stdin
INPUT_JSON=$(cat)

# 2. Extract query
QUERY=$(echo "$INPUT_JSON" | jq -r '.query // empty')

if [ -z "$QUERY" ]; then
    printf 'Error: The search term "query" is empty or missing.\n' >&2
    exit 1
fi

# 3. Execute grep
# -H: Show filenames
# -i: Ignore case
# -: Search for exact string
# *-notes.txt: Search only note files
OUT=$(grep -Hi "$QUERY" *-notes.txt 2>/dev/null)
RC=$?

# grep Exit-Codes: 0 = Match, 1 = No match, >=2 = Error
if [ "$RC" -gt 1 ]; then
    printf 'Error executing grep (Code %d)\n' "$RC" >&2
    exit 1
fi

# If no matches were found (RC 1 or empty OUT)
if [ "$RC" -eq 1 ] || [ -z "$OUT" ]; then
    printf 'No notes found with the term "%s".\n' "$QUERY"
    exit 0
fi

# 4. Process result
# grep -H outputs "Filename:LineNumber:Content".
# We need to reduce this to "Filename:Content".
# Since the content itself may contain colons, we use awk to
# cleanly separate the first two fields (Name and Line).
echo "$OUT" | awk -F: '
{
    file = $1
    # We remove the line number ($2) and set the rest as content
    $1 = ""
    $2 = ""
    # Since $1 and $2 are now empty, the string starts with a colon (e.g., ":Content")
    sub(/^:/, "", $0)
    printf "%s:%s\n", file, $0
}'

exit 0

