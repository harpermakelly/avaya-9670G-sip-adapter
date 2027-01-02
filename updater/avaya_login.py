"""Who may use the buttons page and the versions page.

With AUTH_PROXY in settings.env, a login server such as Authelia decides, and the web server in front passes the name on.
These pages then believe only requests that come from the address of that web server. Without it, they have a login page
with a password, and one login is good for both.

It belongs to the updater because that stays when going back to an older version, so both pages always find it.
The pages also work behind a web server that adds https, like Caddy. All addresses in them are relative for that."""
import hashlib
import hmac
import html
import ipaddress
import os
import re
import secrets
import tempfile
import threading
import time
from http.cookies import CookieError, SimpleCookie
from urllib.parse import parse_qs, urlsplit

SETTINGS = "/etc/avaya-adapter/settings.env"
PASSWORD_FILE = "/etc/avaya-adapter/web-password"
PASSWORD = SETTINGS  # the buttons pages of 2.26 to 2.29 don't start when the file with this name is empty
KEY = "/etc/avaya-adapter/web-session-key"
COOKIE = "avaya_session"
DAYS = 30
RENEW = 24 * 3600  # a login in use gets its 30 days again once a day
TRIES, MINUTES = 10, 5  # wrong passwords from one address
TRIES_BEHIND = 50  # from everyone behind one web server together, as what it says about the address could be made up
MAX_FORM = 4096
REFUSED = "This page only opens through its https address, after logging in there."
LOGGED_OUT = "You are logged out. Log in again in another tab, then try this once more."
# For both pages instead of fetch: a login that has run out comes as 401, or as the way to the page of the login server
ASK = "const ask=async(u,o)=>{const r=await fetch(u,{redirect:'manual',...o});return r.type==='opaqueredirect'?new Response('" + LOGGED_OUT + "',{status:401}):r};\n"

PAGE = """<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>{title}: log in</title><style>
:root{{color-scheme:light dark;--bg:light-dark(#f4f5f3,#161a19);--panel:light-dark(#fff,#1f2524);--ink:light-dark(#1b2322,#e6ebe9);
--soft:light-dark(#5b6765,#9aa7a4);--line:light-dark(#d9dedb,#35403d);--accent:light-dark(#0b6b5d,#5cc9b5);--on:light-dark(#fff,#0c1f1b);--bad:light-dark(#b3261e,#ff9c93)}}
*{{box-sizing:border-box}}body{{margin:0;background:var(--bg);color:var(--ink);font:15px/1.5 system-ui,sans-serif}}
main{{max-width:360px;margin:14vh auto 0;padding:0 16px}}form{{background:var(--panel);border:1px solid var(--line);border-radius:8px;padding:20px}}
h1{{font-size:20px;margin:0 0 16px}}label{{display:block;margin-bottom:4px}}p{{margin:0 0 12px}}.bad{{color:var(--bad)}}
input,button{{font:inherit;width:100%;padding:8px 10px;border:1px solid var(--line);border-radius:6px;background:var(--bg);color:var(--ink)}}
button{{margin-top:12px;cursor:pointer;background:var(--accent);border-color:var(--accent);color:var(--on)}}:focus-visible{{outline:2px solid var(--accent);outline-offset:2px}}
</style><main><form method="post" action="login"><h1>{title}</h1>{error}
<input name="username" autocomplete="username" value="avaya" readonly hidden>
<label for="password">Password</label><input id="password" name="password" type="password" autocomplete="current-password" required autofocus>
<button>Log in</button></form></main></html>"""

NO_ENTRY = """<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>No entry</title><style>:root{{color-scheme:light dark}}body{{font:15px/1.5 system-ui,sans-serif;max-width:420px;margin:14vh auto 0;padding:0 16px}}h1{{font-size:20px}}</style>
<h1>No entry from here</h1><p>{}</p></html>"""

wrong, lock = {}, threading.Lock()  # address: times of wrong passwords


def read(path):
    try:
        with open(path, "rb") as f:
            return f.read().strip()
    except FileNotFoundError:
        return b""


def setting(name):
    """Read each time, so a change counts at once."""
    m = re.search(rf"^{name}=(['\"]?)(.*)\1\s*$", read(SETTINGS).decode("utf-8", "replace"), re.M)
    return m.group(2).strip() if m else ""


def proxies():
    """The addresses that may say who is logged in, None when the password counts. With a mistake in it, nobody may."""
    text = setting("AUTH_PROXY")
    if not text:
        return None
    try:
        return {str(ipaddress.ip_address(a.strip())) for a in text.split(",")}
    except ValueError:
        return set()


def user(handler):
    """Who the login server let in. Only the address of the connection counts, as anyone can send headers."""
    names = [n.strip() for n in handler.headers.get_all("Remote-User", [])]
    return names[0] if handler.client_address[0] in (proxies() or ()) and len(names) == 1 else ""


def refuse(handler, answer=REFUSED):
    if handler.command == "GET" and handler.path in ("/", "/login"):
        known = handler.client_address[0] in proxies()
        handler.reply(403, NO_ENTRY.format("The web server in front of this page did not say who you are. It has to pass the Remote-User header of the login server." if known else REFUSED))
    else:
        handler.reply(401, answer, "text/plain")


def forget_password():
    """Nothing uses it any more once logging in through the login server has worked."""
    for path in (PASSWORD_FILE, KEY):
        try:
            os.unlink(path)
        except FileNotFoundError:
            pass


def corner(handler):
    """Who is logged in and the button to log out, for the top of a page."""
    name, address = user(handler), setting("LOGOUT_URL")
    button = '<form method="post" action="logout"><button>Log out</button></form>' if proxies() is None or address.startswith("https://") else ""
    return f'<div id="out">{f"<span>{html.escape(name)}</span>" if name else ""}{button}</div>'


def new_key(replace=False):
    """Complete before it gets its name, as both pages may do this at once."""
    fd, temp = tempfile.mkstemp(dir=os.path.dirname(KEY))
    with os.fdopen(fd, "w") as f:
        f.write(secrets.token_hex(32))
    if replace:
        os.replace(temp, KEY)
        return
    try:
        os.link(temp, KEY)
    except FileExistsError:
        pass
    os.unlink(temp)


def sign(until):
    """With the password in it, a new password ends every login."""
    if not read(KEY):
        new_key(replace=os.path.exists(KEY))
    return hmac.new(read(KEY), until.encode() + b"\n" + read(PASSWORD_FILE), hashlib.sha256).hexdigest()


def last(handler, header):
    """What the web server in front of this page added, "" without one."""
    return handler.headers.get(header, "").rpartition(",")[2].strip()


def cookie_name(handler):
    """https has its own, as a browser doesn't let http replace a cookie from https."""
    return "__Host-" + COOKIE if last(handler, "X-Forwarded-Proto") == "https" else COOKIE


def cookie(handler, value, seconds):
    name = cookie_name(handler)
    return "Set-Cookie", f"{name}={value}; Path=/; Max-Age={seconds}; HttpOnly; SameSite=Lax" + ("; Secure" if name != COOKIE else "")


def fresh(handler):
    until = str(int(time.time()) + DAYS * 86400)
    return cookie(handler, f"{until}.{sign(until)}", DAYS * 86400)


def left(handler):
    """Seconds this browser stays logged in, 0 when it isn't."""
    if proxies() is not None:
        return 0
    try:
        value = SimpleCookie(handler.headers.get("Cookie", ""))[cookie_name(handler)].value
    except (CookieError, KeyError):
        return 0
    until, _, signature = value.partition(".")
    if not read(PASSWORD_FILE) or not (until.isascii() and until.isdigit()) or not hmac.compare_digest(signature.encode(), sign(until).encode()):
        return 0
    return max(0, int(until) - int(time.time()))


def allowed(handler, answer=LOGGED_OUT):
    """False when it has answered already."""
    if proxies() is not None:
        if not user(handler):
            refuse(handler, REFUSED if answer == LOGGED_OUT else answer)
            return False
        forget_password()
        return True
    if left(handler):
        return True
    if handler.command == "GET" and handler.path == "/":
        handler.reply(303, extra=[("Location", "login")])
    else:
        handler.reply(401, answer, "text/plain")
    return False


def renewal(handler):
    """Headers for the main page."""
    return [fresh(handler)] if proxies() is None and left(handler) < DAYS * 86400 - RENEW else []


def tries(address):
    now = time.monotonic()
    for a in list(wrong):
        wrong[a] = [t for t in wrong[a] if now - t < MINUTES * 60]
        if not wrong[a]:
            del wrong[a]
    return wrong.get(address, [])


def get(handler, title):
    """The login page. False when the address is another one."""
    if handler.path != "/login":
        return False
    if proxies() is not None and not user(handler):
        refuse(handler)
    elif left(handler) or user(handler):
        handler.reply(303, extra=[("Location", "./")])
    else:
        show(handler, title)
    return True


def show(handler, title, error="", status=200):
    handler.reply(status, PAGE.format(title=html.escape(title), error=f'<p class="bad" role="alert">{html.escape(error)}</p>' if error else ""))


def other_site(handler):
    """True when the page of another website sent this."""
    origin = handler.headers.get("Origin")
    return bool(origin) and urlsplit(origin).netloc not in (handler.headers.get("Host"), last(handler, "X-Forwarded-Host") or None)


def post(handler, title):
    """Logging in and out. False when the address is another one."""
    if handler.path not in ("/login", "/logout"):
        return False
    if other_site(handler):
        handler.reply(403, "Not allowed", "text/plain")
        return True
    if proxies() is not None:
        address = setting("LOGOUT_URL")
        if not user(handler):
            refuse(handler)
        elif handler.path == "/logout" and address.startswith("https://") and address.isascii() and address.isprintable():
            handler.reply(303, extra=[("Location", address)])
        else:
            handler.reply(404, "Log out on the page of the login server.", "text/plain")
        return True
    if handler.path == "/logout":
        if left(handler):
            new_key(replace=True)  # ends it in every browser
        handler.reply(303, extra=[cookie(handler, "", 0), ("Location", "login")])
        return True
    size = handler.headers.get("Content-Length", "")
    if not (size.isascii() and size.isdigit()) or int(size) > MAX_FORM:
        handler.reply(413, "Too large", "text/plain")
        return True
    given = parse_qs(handler.rfile.read(int(size)).decode("utf-8", "replace")).get("password", [""])[0].strip().encode()
    near, password = handler.client_address[0], read(PASSWORD_FILE)
    address = near, last(handler, "X-Forwarded-For")
    with lock:
        if len(tries(address)) >= TRIES or len(tries(near)) >= (TRIES_BEHIND if address[1] else TRIES):
            show(handler, title, f"Too many wrong passwords. Wait {MINUTES} minutes and try again.", 429)
            return True
        good = bool(password) and hmac.compare_digest(given, password)
        if good:
            for a in (address, near)[:1 if address[1] else 2]:
                wrong.pop(a, None)
        else:
            for a in (address, near):
                wrong.setdefault(a, []).append(time.monotonic())
    if good:
        handler.reply(303, extra=[fresh(handler), ("Location", "./")])
    else:
        show(handler, title, "That password is not right.", 403)
    return True
