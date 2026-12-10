#!/bin/sh
set -u

# jq required

# Since the content of a note may exceed the 16KB limit for environment variables,
# we read the JSON object from stdin.
INPUT_JSON=$(cat)

# Extract the 'content' field with jq
CONTENT=$(echo "$INPUT_JSON" | jq -r '.content // empty')

# Validation: Check if content is present
if [ -z "$CONTENT" ]; then
    printf 'Error: The "content" field in the input JSON is empty or missing.\n' >&2
    exit 1
fi

# Generate filename: YearMonthDayHourMinuteSecond-notes.txt
FILENAME=$(date '+%Y%m%d%H%M%S')-notes.txt

# Write text to the file
# printf ensures that the content is passed correctly as a string
if printf '%s\n' "$CONTENT" > "$FILENAME"; then
    # Success message on stdout (no JSON)
    printf 'Note successfully saved in file: %s\n' "$FILENAME"
    exit 0
else
    printf 'Error writing file %s\n' "$FILENAME" >&2
    exit 1
fi

