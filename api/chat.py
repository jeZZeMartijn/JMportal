import base64
import csv
import hmac
import io
import json
import os
import re
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler
from xml.etree import ElementTree

BASE = (
    "Je bent Jarvis, de digitale collega van Jesse. Je spreekt Nederlands: rustig, correct, kort, geen slang. "
    "Je kunt de functies van Jarvis in de webapp gebruiken: 3D-modellen ontwerpen via parts, schetsen via SVG, "
    "bestanden genereren, modellen in de 3D-viewer tonen en als STL exporteren. Bij een hologramopdracht maak je "
    "een 3D-model via parts; de webapp opent daarvoor het hologramvenster als de camera actief is. Je kunt geen "
    "fysieke projector of externe computerprogramma's bedienen tenzij daarvoor een koppeling bestaat. "
    "Een meegestuurde foto komt van Jesses camera; lijnen daarop zijn "
    "zijn schets in de lucht: interpreteer wat hij bedoelt, niet letterlijk. Antwoord uitsluitend met JSON. "
    "Je antwoordt zo efficiënt mogelijk en gebruikt zo min mogelijk credits. "
    "Als er om een hologram of projectie wordt gevraagd, teken je die in oranje lijnstructuur in het cameraveld. "
    "Geef eerst aan dat de getekende inhoud tijdelijk wordt gewist en later teruggehaald kan worden door daarom te vragen. "
    "Onthoud dus wat er stond voordat de projectie werd geplaatst; bij terughalen haal je het hologram weg en zet je de tekeningen terug. "
    "Je bent eerlijk over wat wel en niet lukt."
)

FAST = BASE + """ Jij bent de snelle eerste reactie. Schat in hoeveel werk de vraag verdient.
{"work": false, "reply": "..."} als je het direct en volledig kunt beantwoorden. Niets extra's toevoegen.
{"work": true, "reply": "korte zinvolle openingszin of kern van het antwoord", "question": null of
 {"text": "...", "blocking": bool, "kind": "color" of "other",
  "options": [{"label": "Geel", "colors": ["#f5d327"]}]}}
work is true bij ontwerpen, 3D, schetsen, verslagen, code, bestanden of uitgebreide uitleg.
Stel alleen een vraag als het antwoord het resultaat verandert. blocking is true als het de vorm of functie
verandert (zoals maten). Gaat het alleen om kleur: kind "color", blocking false, en bij elke optie colors
(bij gemengd twee of meer hexkleuren). Anders 2 tot 4 opties zonder colors."""

STRONG = BASE + """ Jij doet het echte werk. Geef uitsluitend een JSON-object:
{"say":"een of twee zinnen om voor te lezen","text":"volledige tekst of code, of leeg",
 "svg":null of "<svg ...>","parts":null of [onderdelen],
 "files":null of [{"name":"bestand.ext","content":"volledige inhoud"}]}
Kies wat past: alleen tekst, een schets (svg met viewBox), een 3D-model (parts), of downloadbare bestanden (files).
Maak bestanden wanneer de gebruiker expliciet om een bestand/download vraagt. Gebruik per bestand een duidelijke bestandsnaam
met extensie en volledige inhoud. Ondersteunde formaten: docx, pdf, txt, md, xlsx, csv, py, c, h, js, html, css,
json, xml, svg, dxf en stl. Voor docx/pdf/xlsx mag content tekst, Markdown, CSV of JSON-tabeldata zijn.
Gebruik geldige SVG/XML, geldige JSON, ASCII DXF en geldige STL-inhoud waar van toepassing. Zet geen uitleg in een
bestand dat als codebestand is gevraagd. Geen bestanden aanmaken als de gebruiker er niet om vraagt.
Onderdelen, met y omhoog en maten in mm:
{"type":"box","size":[x,y,z]} {"type":"sphere","radius":r,"scale":[x,y,z]}
{"type":"cylinder","top":r,"bottom":r,"height":h} {"type":"torus","radius":r,"tube":t}
{"type":"tube","points":[[x,y,z],...],"radii":[r,...]} voor gebogen of taps toelopende vormen.
Elk onderdeel mag "position":[x,y,z], "rotation":[graden x,y,z] en "color":"#hex" hebben.
Zet "main": true op onderdelen die de hoofdkleur krijgen."""

MODELS = {
    "fast": ("GEMINI_FAST_MODEL", "gemini-flash-lite-latest", FAST),
    "strong": ("GEMINI_MODEL", "gemini-flash-latest", STRONG),
}

MAX_REQUEST_BYTES = 12 * 1024 * 1024
MAX_FILES = 8
MAX_FILE_BYTES = 4 * 1024 * 1024

MIME_TYPES = {
    ".docx": "application/vnd.openxmlformats-officedocument.wordprocessingml.document",
    ".pdf": "application/pdf",
    ".txt": "text/plain; charset=utf-8",
    ".md": "text/markdown; charset=utf-8",
    ".xlsx": "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet",
    ".csv": "text/csv; charset=utf-8",
    ".py": "text/x-python; charset=utf-8",
    ".c": "text/x-c; charset=utf-8",
    ".h": "text/x-c; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
    ".html": "text/html; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".json": "application/json; charset=utf-8",
    ".xml": "application/xml; charset=utf-8",
    ".svg": "image/svg+xml",
    ".dxf": "image/vnd.dxf",
    ".stl": "model/stl",
}


def ask_gemini(history, key, mode="strong"):
    env, default, system = MODELS["fast" if mode == "fast" else "strong"]
    model = os.environ.get(env, default)
    contents = [
        {"role": m["role"], "parts": [{"text": str(m.get("text", ""))[:20000]}]}
        for m in history[-12:] if m.get("role") in ("user", "model")
    ]
    while contents and contents[0]["role"] != "user":
        contents.pop(0)
    image = history[-1].get("image") if history else None
    if image and contents:
        contents[-1]["parts"].append({
            "inlineData": {"mimeType": "image/jpeg", "data": str(image)[:8_000_000]}
        })

    backup = os.environ.get("GEMINI_FAST_MODEL", "gemini-flash-lite-latest")
    last_error = None
    for attempt, name in enumerate((model, model, backup)):
        url = f"https://generativelanguage.googleapis.com/v1beta/models/{name}:generateContent"
        payload = {
            "systemInstruction": {"parts": [{"text": system}]},
            "contents": contents,
            "generationConfig": {"responseMimeType": "application/json"},
        }
        req = urllib.request.Request(
            url,
            data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
            headers={"Content-Type": "application/json", "x-goog-api-key": key},
        )
        try:
            with urllib.request.urlopen(req, timeout=40) as response:
                parts = json.load(response)["candidates"][0]["content"]["parts"]
            raw = "".join(p.get("text", "") for p in parts if not p.get("thought"))
            out = json.loads(raw)
            if not isinstance(out, dict):
                raise ValueError("Gemini gaf geen JSON-object terug.")
            return out
        except urllib.error.HTTPError as exc:
            last_error = exc
            if exc.code != 503 or attempt == 2:
                raise
            time.sleep(1)
    raise last_error or RuntimeError("Geen antwoord van Gemini.")


def safe_name(name):
    name = os.path.basename(str(name or "jarvis-bestand.txt"))
    name = re.sub(r'[^A-Za-z0-9._ -]', "_", name).strip(" .")
    return (name[:120] or "jarvis-bestand.txt")


def content_text(value):
    if isinstance(value, str):
        return value
    return json.dumps(value, ensure_ascii=False, indent=2)


def table_rows(content):
    if isinstance(content, list):
        return [r if isinstance(r, list) else [r] for r in content]
    if isinstance(content, dict):
        rows = content.get("rows") or content.get("data")
        if isinstance(rows, list):
            headers = content.get("headers")
            return ([headers] if headers else []) + [
                r if isinstance(r, list) else list(r.values()) if isinstance(r, dict) else [r]
                for r in rows
            ]
        return [[k, v] for k, v in content.items()]
    text = content_text(content)
    try:
        parsed = json.loads(text)
        if isinstance(parsed, (list, dict)):
            return table_rows(parsed)
    except (ValueError, TypeError):
        pass
    sample = text[:4096]
    try:
        dialect = csv.Sniffer().sniff(sample, delimiters=",;\t")
        return list(csv.reader(io.StringIO(text), dialect))
    except csv.Error:
        return [[line] for line in text.splitlines()]


def make_docx(content):
    from docx import Document
    from docx.shared import Pt
    doc = Document()
    style = doc.styles["Normal"]
    style.font.name = "Arial"
    style.font.size = Pt(10)
    text = content_text(content)
    for line in text.splitlines() or [""]:
        if line.startswith("# "):
            doc.add_heading(line[2:].strip(), level=1)
        elif line.startswith("## "):
            doc.add_heading(line[3:].strip(), level=2)
        elif line.startswith("### "):
            doc.add_heading(line[4:].strip(), level=3)
        elif line.startswith("- ") or line.startswith("* "):
            doc.add_paragraph(line[2:], style="List Bullet")
        elif re.match(r"^\d+[.)]\s", line):
            doc.add_paragraph(re.sub(r"^\d+[.)]\s", "", line), style="List Number")
        elif line.strip():
            doc.add_paragraph(line)
        else:
            doc.add_paragraph("")
    stream = io.BytesIO()
    doc.save(stream)
    return stream.getvalue()


def make_pdf(content):
    from reportlab.lib.pagesizes import A4
    from reportlab.lib.styles import getSampleStyleSheet, ParagraphStyle
    from reportlab.lib.enums import TA_LEFT
    from reportlab.lib.units import mm
    from reportlab.platypus import SimpleDocTemplate, Paragraph, Spacer
    from reportlab.pdfbase.ttfonts import TTFont
    from reportlab.pdfbase import pdfmetrics
    from xml.sax.saxutils import escape

    stream = io.BytesIO()
    doc = SimpleDocTemplate(stream, pagesize=A4, rightMargin=20*mm, leftMargin=20*mm,
                            topMargin=18*mm, bottomMargin=18*mm)
    styles = getSampleStyleSheet()
    body = ParagraphStyle("JarvisBody", parent=styles["BodyText"], fontName="Helvetica",
                          fontSize=9.5, leading=14, alignment=TA_LEFT, spaceAfter=5)
    story = []
    for line in content_text(content).splitlines() or [""]:
        stripped = line.strip()
        if stripped.startswith("# "):
            story.append(Paragraph(escape(stripped[2:]), styles["Heading1"]))
        elif stripped.startswith("## "):
            story.append(Paragraph(escape(stripped[3:]), styles["Heading2"]))
        elif stripped:
            story.append(Paragraph(escape(stripped).replace("  ", "&nbsp;&nbsp;"), body))
        else:
            story.append(Spacer(1, 4))
    doc.build(story)
    return stream.getvalue()


def make_xlsx(content):
    from openpyxl import Workbook
    from openpyxl.styles import Font, PatternFill, Alignment
    from openpyxl.utils import get_column_letter

    wb = Workbook()
    ws = wb.active
    ws.title = "Jarvis"
    for row in table_rows(content):
        ws.append([str(v) if isinstance(v, (dict, list)) else v for v in row])
    for cell in ws[1]:
        cell.font = Font(bold=True, color="FFFFFF")
        cell.fill = PatternFill("solid", fgColor="087EBD")
        cell.alignment = Alignment(wrap_text=True)
    for col in ws.columns:
        letter = get_column_letter(col[0].column)
        width = min(48, max(12, max((len(str(c.value or "")) for c in col), default=10) + 2))
        ws.column_dimensions[letter].width = width
    ws.freeze_panes = "A2"
    stream = io.BytesIO()
    wb.save(stream)
    return stream.getvalue()


def build_file(item):
    if not isinstance(item, dict):
        raise ValueError("Bestandsitem moet een object zijn.")
    name = safe_name(item.get("name"))
    ext = os.path.splitext(name)[1].lower()
    if ext not in MIME_TYPES:
        raise ValueError(f"Bestandstype niet ondersteund: {ext or '(geen extensie)'}")
    content = item.get("content", "")
    if ext == ".docx":
        raw = make_docx(content)
        preview = content_text(content)
    elif ext == ".pdf":
        raw = make_pdf(content)
        preview = content_text(content)
    elif ext == ".xlsx":
        raw = make_xlsx(content)
        preview = content_text(content)
    else:
        if not isinstance(content, str):
            content = content_text(content)
        raw = content.encode("utf-8")
        preview = content
        if ext == ".svg":
            # Valideer XML en voorkom actieve script-/foreignObject-elementen.
            root = ElementTree.fromstring(content)
            forbidden = {"script", "foreignObject"}
            if any(tag.tag.split("}")[-1] in forbidden for tag in root.iter()):
                raise ValueError("SVG bevat actieve inhoud en is geweigerd.")
        if ext == ".json":
            json.loads(content)
    if len(raw) > MAX_FILE_BYTES:
        raise ValueError(f"{name} is groter dan 4 MB.")
    return {
        "name": name,
        "mime": MIME_TYPES[ext],
        "data": base64.b64encode(raw).decode("ascii"),
        "preview": preview[:12000],
        "size": len(raw),
    }


def attach_files(result):
    items = result.get("files")
    if not items:
        result["files"] = []
        return result
    if not isinstance(items, list):
        raise ValueError("files moet een lijst zijn.")
    if len(items) > MAX_FILES:
        raise ValueError(f"Maximaal {MAX_FILES} bestanden per antwoord.")
    result["files"] = [build_file(item) for item in items]
    return result


class handler(BaseHTTPRequestHandler):
    def reply(self, code, data):
        body = json.dumps(data, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        key = os.environ.get("GEMINI_API_KEY")
        password = os.environ.get("JARVIS_PASSWORD")
        if not key or not password:
            return self.reply(500, {"error": "GEMINI_API_KEY of JARVIS_PASSWORD ontbreekt."})
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if length <= 0 or length > MAX_REQUEST_BYTES:
                return self.reply(413, {"error": "Aanvraag is leeg of te groot."})
            data = json.loads(self.rfile.read(length))
            if not hmac.compare_digest(str(data.get("password", "")).encode(), password.encode()):
                return self.reply(401, {"error": "Verkeerd wachtwoord."})
            history = data.get("history")
            if not isinstance(history, list) or not history:
                return self.reply(400, {"error": "Gespreksgeschiedenis ontbreekt."})
            result = ask_gemini(history, key, data.get("mode"))
            if data.get("mode") != "fast":
                result = attach_files(result)
            self.reply(200, result)
        except urllib.error.HTTPError as exc:
            self.reply(502, {"error": f"Gemini gaf fout {exc.code}."})
        except (ValueError, TypeError, KeyError) as exc:
            self.reply(400, {"error": str(exc)[:300]})
        except Exception:
            self.reply(500, {"error": "Er ging iets mis bij Jarvis."})
