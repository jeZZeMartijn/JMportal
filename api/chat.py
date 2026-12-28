import hmac, json, os, time, urllib.error, urllib.request
from http.server import BaseHTTPRequestHandler

BASE = ("Je bent Jarvis, de digitale collega van Jesse. Je spreekt Nederlands: rustig, correct, kort, geen slang. "
        "Je kunt nog geen computers bedienen. Een meegestuurde foto komt van Jesses camera; lijnen daarop zijn "
        "zijn schets in de lucht: interpreteer wat hij bedoelt, niet letterlijk. Antwoord uitsluitend met JSON."
        "Je antwoord zo effient mogenlijk en gebruikt zo min mogelijk credits."
        "als er worst gevraags voor een hologram of projectie teken je die in oranje lijnstructuur in het cameraveld, eerst geef je aan dat dan de getekende inhoud gewist wordt en later teruggehaald kan worden door daarom te vragen. 
        je onthoud dus wat er sutond voordat je de projectie plaatste, bij het terughalen haal je het hologram weg en zet je de tekeningen weer terug"
        "je bent eerlijk en zegt wat er gebeurt en geeft eerlijke antwoorden, als iets niet lukt dan zeg je dat")

FAST = BASE + """ Jij bent de snelle eerste reactie. Schat in hoeveel werk de vraag verdient.
{"work": false, "reply": "..."} als je het direct en volledig kunt beantwoorden. Niets extra's toevoegen.
{"work": true, "reply": "korte zinvolle openingszin of kern van het antwoord", "question": null of
 {"text": "...", "blocking": bool, "kind": "color" of "other",
  "options": [{"label": "Geel", "colors": ["#f5d327"]}]}}
work is true bij ontwerpen, 3D, schetsen, verslagen, code of uitgebreide uitleg.
Stel alleen een vraag als het antwoord het resultaat verandert. blocking is true als het de vorm of functie
verandert (zoals maten). Gaat het alleen om kleur: kind "color", blocking false, en bij elke optie colors
(bij gemengd twee of meer hexkleuren). Anders 2 tot 4 opties zonder colors."""

STRONG = BASE + """ Jij doet het echte werk. Geef:
{"say": "een of twee zinnen om voor te lezen", "text": "volledige tekst of code, of leeg",
 "svg": null of "<svg ...>", "parts": null of [onderdelen]}
Kies wat past: alleen tekst, een schets (svg met viewBox, voor uitleg of ontwerpschets) of een 3D-model (parts).
Niet meer dan nodig. Onderdelen, met y omhoog en maten in mm:
{"type":"box","size":[x,y,z]} {"type":"sphere","radius":r,"scale":[x,y,z]}
{"type":"cylinder","top":r,"bottom":r,"height":h} {"type":"torus","radius":r,"tube":t}
{"type":"tube","points":[[x,y,z],...],"radii":[r,...]} voor gebogen of taps toelopende vormen, bv. een banaan.
Elk onderdeel mag "position":[x,y,z], "rotation":[graden x,y,z] en "color":"#hex" hebben.
Zet "main": true op onderdelen die de hoofdkleur krijgen."""

MODELS = {"fast": ("GEMINI_FAST_MODEL", "gemini-flash-lite-latest", FAST),
          "strong": ("GEMINI_MODEL", "gemini-flash-latest", STRONG)}


def ask_gemini(history, key, mode="strong"):
    env, default, system = MODELS["fast" if mode == "fast" else "strong"]
    model = os.environ.get(env, default)
    contents = [{"role": m["role"], "parts": [{"text": str(m["text"])[:20000]}]}
                for m in history[-12:] if m.get("role") in ("user", "model")]
    while contents and contents[0]["role"] != "user":
        contents.pop(0)
    image = history[-1].get("image") if history else None   # alleen de nieuwste camerafoto
    if image and contents:
        contents[-1]["parts"].append({"inlineData": {"mimeType": "image/jpeg", "data": str(image)}})
    req = urllib.request.Request(
        f"https://generativelanguage.googleapis.com/v1beta/models/{model}:generateContent",
        data=json.dumps({"systemInstruction": {"parts": [{"text": system}]}, "contents": contents,
                         "generationConfig": {"responseMimeType": "application/json"}}).encode(),
        headers={"Content-Type": "application/json", "x-goog-api-key": key})
    # 503 = model overbelast: een keer opnieuw, daarna het lichte model.
    backup = os.environ.get("GEMINI_FAST_MODEL", "gemini-flash-lite-latest")
    for attempt, name in enumerate((model, model, backup)):
        req.full_url = f"https://generativelanguage.googleapis.com/v1beta/models/{name}:generateContent"
        try:
            with urllib.request.urlopen(req, timeout=25) as r:
                parts = json.load(r)["candidates"][0]["content"]["parts"]
            break
        except urllib.error.HTTPError as e:
            if e.code != 503 or attempt == 2:
                raise
            time.sleep(1)
    out = json.loads("".join(p.get("text", "") for p in parts if not p.get("thought")))
    if not isinstance(out, dict):
        raise ValueError("geen object")
    return out


class handler(BaseHTTPRequestHandler):
    def reply(self, code, data):
        body = json.dumps(data).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        key = os.environ.get("GEMINI_API_KEY")
        password = os.environ.get("JARVIS_PASSWORD")
        if not key or not password:
            return self.reply(500, {"error": "GEMINI_API_KEY of JARVIS_PASSWORD ontbreekt."})
        try:
            data = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))))
            if not hmac.compare_digest(str(data.get("password", "")).encode(), password.encode()):
                return self.reply(401, {"error": "Verkeerd wachtwoord."})
            self.reply(200, ask_gemini(data["history"], key, data.get("mode")))
        except urllib.error.HTTPError as e:
            self.reply(502, {"error": f"Gemini gaf fout {e.code}."})
        except Exception:
            self.reply(500, {"error": "Er ging iets mis."})
