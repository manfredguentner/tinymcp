#!/bin/sh
set -u

# jq required

# 1. Input vom stdin lesen
INPUT_JSON=$(cat)

# 2. Query extrahieren
QUERY=$(echo "$INPUT_JSON" | jq -r '.query // empty')

if [ -z "$QUERY" ]; then
    printf 'Fehler: Der Suchbegriff "query" ist leer oder fehlt.\n' >&2
    exit 1
fi

# 3. grep ausführen
# -H: Dateinamen anzeigen
# -i: Groß-/Kleinschreibung ignorieren
# -: Suche nach dem exakten String
# *-notes.txt: Nur Notiz-Dateien durchsuchen
OUT=$(grep -Hi "$QUERY" *-notes.txt 2>/dev/null)
RC=$?

# grep Exit-Codes: 0 = Treffer, 1 = keine Treffer, >=2 = Fehler
if [ "$RC" -gt 1 ]; then
    printf 'Fehler beim Ausführen von grep (Code %d)\n' "$RC" >&2
    exit 1
fi

# Falls keine Treffer gefunden wurden (RC 1 oder leeres OUT)
if [ "$RC" -eq 1 ] || [ -z "$OUT" ]; then
    printf 'Keine Notizen mit dem Begriff "%s" gefunden.\n' "$QUERY"
    exit 0
fi

# 4. Ergebnis aufbereiten
# grep -H gibt "Dateiname:Zeilennummer:Inhalt" aus.
# Wir müssen das auf "Dateiname:Inhalt" reduzieren.
# Da der Inhalt selbst Doppelpunkte enthalten kann, nutzen wir awk, um 
# die ersten zwei Felder (Name und Zeile) sauber zu trennen.
echo "$OUT" | awk -F: '
{
    file = $1
    # Wir entfernen die Zeilennummer ($2) und setzen den Rest als Inhalt
    $1 = ""
    $2 = ""
    # Da $1 und $2 jetzt leer sind, beginnt der String mit einem Doppelpunkt (z.B. ":Inhalt")
    sub(/^:/, "", $0)
    printf "%s:%s\n", file, $0
}'

exit 0

