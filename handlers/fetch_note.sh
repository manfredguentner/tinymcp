#!/bin/sh
set -u

# jq required

# 1. Input vom stdin lesen
INPUT_JSON=$(cat)

# 2. Dateiname extrahieren
FILENAME=$(echo "$INPUT_JSON" | jq -r '.filename // empty')

# Validierung: Prüfen, ob Dateiname vorhanden ist
if [ -z "$FILENAME" ]; then
    printf 'Fehler: Das Feld "filename" im Input-JSON ist leer oder fehlt.\n' >&2
    exit 1
fi

# 3. Überprüfen, ob die Datei existiert und lesbar ist
if [ ! -f "$FILENAME" ]; then
    printf 'Fehler: Die Datei "%s" wurde nicht gefunden.\n' "$FILENAME" >&2
    exit 1
fi

# 4. Inhalt ausgeben
# Wir geben den Inhalt direkt auf stdout aus (kein JSON, wie gewünscht).
if cat "$FILENAME"; then
    exit 0
else
    printf 'Fehler beim Lesen der Datei "%s".\n' "$FILENAME" >&2
    exit 1
fi

