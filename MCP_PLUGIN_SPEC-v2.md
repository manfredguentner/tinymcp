# tinymcp – Schnittstelle: Server / Tool / Handler

Dieses Dokument beschreibt die exakten Schnittstellen für Plugins in `tinymcp`.
Alle Regeln entsprechen dem tatsächlichen Verhalten des C-Servers (`plugin.c`, `runner.c`, `main.c`).

---

## 1. Verzeichnisstruktur

Standard-Basisverzeichnis ist `.` (änderbar via `-d <pfad>`).
Tools werden **einmalig beim Serverstart** geladen – nach Änderungen an JSON-Dateien muss der Server (und ggf. die Client-Session) neu gestartet werden.

```text
<base_dir>/
├── tools/
│   └── <toolname>.json       # Tool-Definition (Pflicht, Endung .json)
└── handlers/
    └── <toolname>.sh         # Standard-Handler-Script (reguläre Datei)
```

---

## 2. Schnittstelle `server/tool` (`tools/*.json`)

Beim Serverstart werden alle `*.json`-Dateien in `<base_dir>/tools/` eingelesen.
Jede Datei enthält genau ein JSON-Objekt.

### Pflichtfelder
- `name` (string, nicht leer): Eindeutiger Tool-Name (z. B. `"grep_files"`).
- `description` (string): Beschreibung für das LLM (Zweck, Parameter und erwartetes Ausgabeformat).
- `inputSchema` (object): Gültiges JSON Schema für `arguments` (`"type": "object"`).

### Optionale Felder
- `title` (string): Anzeigename des Tools.
- `handler` (string): Pfad zum Handler-Script.
  - Darf **kein** `..` enthalten (wird sonst ignoriert).
  - Beginnt mit `/`: absoluter Pfad.
  - Relativer Pfad: relativ zu `<base_dir>` (z. B. `"scripts/search.sh"`).
  - Fehlt das Feld: `<base_dir>/handlers/<name>.sh`.
- `annotations` (object): Zusätzliche Metadaten für den Client.

### Verbotene Felder (WICHTIG!)
- **`outputSchema` NICHT verwenden!**
  - `tinymcp` gibt bei `tools/call` ausschließlich Text in `content[0].text` zurück und **kein** `structuredContent`.
  - Steht `outputSchema` in der JSON-Datei, bricht der MCP-Client den Tool-Aufruf mit Fehler `-32600` (*"has an output schema but did not return structured content"*) ab.
  - Falls ein bestimmtes Ausgabeformat gewünscht ist, beschreibe es stattdessen als Text oder Beispiel-JSON in `description`.

### Beispiel `tools/grep_files.json`
```json
{
  "name": "grep_files",
  "description": "Durchsucht Dateien im Arbeitsverzeichnis nach einem Textmuster. Ausgabe auf stdout ist JSON: {\"matches\":[{\"file\":\"...\",\"line\":1,\"text\":\"...\"}]}",
  "inputSchema": {
    "type": "object",
    "properties": {
      "pattern": {
        "type": "string",
        "description": "Suchbegriff (Fixed String, kein Regex)"
      },
      "ignoreCase": {
        "type": "boolean",
        "description": "Groß-/Kleinschreibung ignorieren",
        "default": true
      }
    },
    "required": ["pattern"],
    "additionalProperties": false
  }
}
```

---

## 3. Schnittstelle `server/handler` (Ausführung & Datenübergabe)

### Wichtige Laufzeit-Regeln
1. Der Handler wird **immer** über `/bin/sh <script_path>` gestartet (POSIX Shell!).
   - Keine Bash-only-Syntax verwenden (`[[ ... ]]`, Arrays, `local` vermeiden).
   - Andere Sprachen (z. B. Python) müssen explizit aus dem `.sh`-Script aufgerufen werden (`exec python3 ...`).
2. Arbeitsverzeichnis (`pwd`) ist das Arbeitsverzeichnis des Servers.
3. Timeout: Standard `15000 ms` (`-t`). Bei Überschreitung sendet der Server `SIGTERM` (nach 100 ms `SIGKILL`) an die Prozessgruppe.
4. Output-Limit: Standard `1 MiB` (`-o`) jeweils für `stdout` und `stderr`. Überschreitet ein Stream dieses Limit, wird der Prozess sofort mit `SIGTERM` beendet (`isError: true`).

### Input: Wie der Handler Parameter erhält

Der Server übergibt die `arguments` aus `tools/call` auf **zwei Arten gleichzeitig**:

#### A) Über Umgebungsvariablen `ARG_<NAME>` (nur Top-Level-Felder)
- Vorhandene `ARG_*`-Variablen aus der Server-Umgebung werden vor dem Start entfernt.
- Jeder Top-Level-Key aus `arguments` wird zu `ARG_` + Name:
  - camelCase wird getrennt: `ignoreCase` -> `ARG_IGNORE_CASE`
  - Nicht-alphanumerische Zeichen werden zu `_`, alles in Großbuchstaben: `file-path` -> `ARG_FILE_PATH`
- Werte:
  - String -> unverändert als Text
  - Boolean -> `"true"` oder `"false"`
  - Number -> Zahl als String
  - Array / Object -> einzeiliges JSON als String
  - `null` -> Variable wird **nicht** gesetzt
- **Limit:** Werte über `16384` Bytes werden **nicht** als `ARG_*` gesetzt (sind nur über `stdin` lesbar).

#### B) Über `stdin` (immer vollständig, bis `max_body_bytes`, Standard `2 MiB`)
- Auf `stdin` liegt immer das **komplette `arguments`-JSON-Objekt** als eine Zeile (oder `{}`, falls keine Argumente übergeben wurden) – nicht nur ein einzelner Parameterwert!
- Empfohlen für verschachtelte Objekte, Arrays oder Werte > `16384` Bytes (z. B. mit `jq` oder `python3` auswerten).

### Output: Wie der Handler Ergebnisse zurückgibt

Der Server wertet ausschließlich **Exit-Code**, **`stdout`** und **`stderr`** aus:

| Bedingung | `isError` | Inhalt von `content[0].text` |
|---|---|---|
| Timeout abgelaufen | `true` | `"Tool-Timeout nach <ms> ms"` |
| `exit_code != 0` und `stderr` nicht leer | `true` | Inhalt von `stderr` (`stdout` wird verworfen) |
| `exit_code != 0` und `stderr` leer | `true` | Inhalt von `stdout` (falls leer: `"Handler beendet mit Exit-Code <n>"`) |
| `exit_code == 0` | `false` | Inhalt von `stdout` (`stderr` wird verworfen) |

**Regeln für Handler:**
- **Erfolgsdaten immer nach `stdout`** schreiben und mit **`exit 0`** beenden.
- **Fehlermeldungen immer nach `stderr`** (`>&2`) schreiben und mit **`exit 1`** (oder `!= 0`) beenden.
- **`stdout` wird vom Server nicht geparst**, sondern unverändert als Text in `content[0].text` weitergereicht.
- Das Ausgabeformat wird **nur** in `description` beschrieben, niemals über `outputSchema` in der Tool-JSON.
- Soll das Ergebnis strukturiert sein (z. B. Dateiname + Treffer), auf `stdout` direkt JSON oder ein eindeutiges Textformat ausgeben.
- **Falle bei Tools wie `grep` / `diff`:** `grep` liefert Exit-Code `1`, wenn nichts gefunden wurde. Das muss im Script abgefangen werden, sonst meldet der Server fälschlicherweise `isError: true`!

---

## 4. Vollständiges Referenz-Beispiel (`grep` -> klares JSON auf `stdout`)

Dieses Beispiel nutzt nur POSIX `sh` + `awk`, verhindert Shell-Injection, fängt `grep`-Exit-Code `1` ab und vermeidet `outputSchema`.

### `tools/grep_files.json`
```json
{
  "name": "grep_files",
  "description": "Durchsucht Dateien im Arbeitsverzeichnis nach einem Textmuster. Ausgabe auf stdout ist JSON: {\"matches\":[{\"file\":\"...\",\"line\":1,\"text\":\"...\"}]}",
  "inputSchema": {
    "type": "object",
    "properties": {
      "pattern": {
        "type": "string",
        "description": "Suchbegriff (Fixed String, kein Regex)"
      },
      "ignoreCase": {
        "type": "boolean",
        "description": "Groß-/Kleinschreibung ignorieren",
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

# 1. Parameter aus ARG_* lesen und prüfen
PATTERN="${ARG_PATTERN:-}"
IGNORE_CASE="${ARG_IGNORE_CASE:-true}"

if [ -z "$PATTERN" ]; then
    printf 'Fehler: Parameter "pattern" fehlt oder ist leer.\n' >&2
    exit 1
fi

# 2. Flags sicher zusammenbauen
CASE_FLAG=""
if [ "$IGNORE_CASE" = "true" ]; then
    CASE_FLAG="-i"
fi

# 3. grep ausführen (-F = fester Text, -H = Dateiname, -n = Zeilennummer)
#    '--' verhindert, dass ein PATTERN mit '-' als Option gedeutet wird.
OUT=$(grep -FHn $CASE_FLAG -- "$PATTERN" ./* 2>/dev/null)
RC=$?

# grep Exit-Codes: 0 = Treffer, 1 = keine Treffer, >=2 = echter Fehler
if [ "$RC" -gt 1 ]; then
    printf 'Fehler beim Ausführen von grep (Code %d)\n' "$RC" >&2
    exit 1
fi

if [ "$RC" -eq 1 ] || [ -z "$OUT" ]; then
    printf '{"matches":[]}\n'
    exit 0
fi

# 4. Ausgabe "datei:zeile:text" eindeutig in JSON umwandeln (trennt nur an den ersten 2 ':')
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
