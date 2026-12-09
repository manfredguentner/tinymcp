#!/bin/sh
set -u

# jq required

# Da der Inhalt einer Notiz die 16KB-Grenze für Umgebungsvariablen 
# überschreiten kann, lesen wir das JSON-Objekt vom stdin ein.
INPUT_JSON=$(cat)

# Extrahiere das 'content' Feld mit jq
CONTENT=$(echo "$INPUT_JSON" | jq -r '.content // empty')

# Validierung: Prüfen, ob Content vorhanden ist
if [ -z "$CONTENT" ]; then
    printf 'Fehler: Das Feld "content" im Input-JSON ist leer oder fehlt.\n' >&2
    exit 1
fi

# Dateiname generieren: JahrMonatTagStundeMinuteSekunde-notes.txt
FILENAME=$(date '+%Y%m%d%H%M%S')-notes.txt

# Text in die Datei schreiben
# printf sorgt dafür, dass der Inhalt korrekt als String übergeben wird
if printf '%s\n' "$CONTENT" > "$FILENAME"; then
    # Erfolgsmeldung auf stdout (kein JSON)
    printf 'Notiz erfolgreich gespeichert in Datei: %s\n' "$FILENAME"
    exit 0
else
    printf 'Fehler beim Schreiben der Datei %s\n' "$FILENAME" >&2
    exit 1
fi

