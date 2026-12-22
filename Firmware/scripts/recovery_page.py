"""Join recovery/ into the one document the firmware embeds, with a CSP that names only its own code.

Used by embed_webui.py, the theme preview and the size check, so all three see the same bytes. Only
indentation, blank lines and whole-line comments are dropped. Keep multi-line strings out of the sources.
"""
import base64
import hashlib
from pathlib import Path
import re

FOLDER = Path(__file__).resolve().parents[2] / "recovery"
LIBRARY = "steadfast-api.v1.js"


def squeeze(text):
    lines = (line.strip() for line in text.splitlines())
    return "\n".join(line for line in lines if line and not line.startswith("//")) + "\n"


def once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("recovery: expected one %r" % old)
    return text.replace(old, new)


def library(folder=FOLDER):
    return squeeze((folder / LIBRARY).read_text(encoding="utf-8")).encode()


def page(folder=FOLDER):
    """Return the document and its Content-Security-Policy."""
    text = {name: (folder / name).read_text(encoding="utf-8")
            for name in ("index.htm", "recovery.css", "recovery.js", LIBRARY)}
    lib, cut = re.subn(r"(?ms)^//#region theme$.*?^//#endregion$", "", text[LIBRARY])
    if cut != 1:
        raise ValueError("recovery: no theme region in the library")
    lib = re.sub(r"(?m)^export ", "", squeeze(lib))
    script, imports = re.subn(r"\Aimport \{[^}]*\} from '/%s';\n" % re.escape(LIBRARY), lambda _: lib,
                              squeeze(text["recovery.js"]))
    if imports != 1 or re.search(r"(?m)^(?:import|export)\b", script):
        raise ValueError("recovery: unexpected import or export")
    style = squeeze(text["recovery.css"])
    if re.search(r"(?i)</(?:script|style)|<!--", script + style):
        raise ValueError("recovery: markup would end the inline block")
    html = squeeze(text["index.htm"])
    html = once(html, '<link rel="stylesheet" href="recovery.css">', "<style>" + style + "</style>")
    html = once(html, '<script type="module" src="recovery.js"></script>', '<script type="module">' + script + "</script>")

    def digest(block):
        return "'sha256-%s'" % base64.b64encode(hashlib.sha256(block.encode()).digest()).decode()

    csp = ("default-src 'none'; script-src %s; style-src %s; img-src data:; connect-src 'self'; "
           "base-uri 'none'; form-action 'none'; frame-ancestors 'none'" % (digest(script), digest(style)))
    return html.encode(), csp
