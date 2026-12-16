"""README.md, from the desktop chapter on -> the html of the browser's about:help."""
import html, re

def inline(s):
    out = []
    for i, part in enumerate(re.split(r"`([^`]+)`", s)):
        if i % 2: out.append(f"<code>{html.escape(part, False)}</code>"); continue
        t = re.sub(r"!\[[^\]]*\]\([^)]*\)", "", html.escape(part, False))
        t = re.sub(r"\[([^\]]+)\]\((https?://[^)]+)\)", r'<a href="\2">\1</a>', t)
        t = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", t)          # files of the repository aren't there
        out.append(t)
    return re.sub(r"\*\*(.+?)\*\*", r"<b>\1</b>", "".join(out))

def page(md):
    md = md.replace("\r\n", "\n")
    md = md[md.index("\n## desktop") + 1:]
    body, toc, para, items, rows, code = [], [], [], [], [], None
    def flush():
        if para: body.append(f"<p>{inline(' '.join(para))}</p>")
        if items: body.append("<ul>" + "".join(f"<li>{inline(i)}</li>" for i in items) + "</ul>")
        if rows: body.append("<table border=1>" + "".join("<tr>" + "".join(f"<td>{inline(c)}</td>" for c in r) + "</tr>" for r in rows) + "</table>")
        para.clear(); items.clear(); rows.clear()
    for l in md.split("\n"):
        s = l.strip()
        if s.startswith("```"):
            if code is None: flush(); code = []
            else: body.append("<pre>" + html.escape("\n".join(code), False) + "</pre>"); code = None
        elif code is not None: code.append(l)
        elif not s: flush()
        elif m := re.match(r"(#+) (.+)", s):
            flush()
            name = re.sub(r"[`*]", "", m[2]); id = re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")
            toc.append(f'<li><a href="about:help#{id}">{html.escape(name, False)}</a></li>')
            body.append(f'<h2 id="{id}">{inline(m[2])}</h2>')
        elif s.startswith("|"):
            if not re.fullmatch(r"[|\s:-]+", s): rows.append([c.strip() for c in s.strip("|").split("|")])
        elif m := re.match(r"(?:[-*]|\d+\.) (.+)", s):
            if para: flush()
            items.append(m[1])
        elif items: items[-1] += " " + s
        else: para.append(s)
    flush()
    assert code is None and len(toc) > 15
    return ("<title>kittix help</title><h1>kittix help</h1><p>ctrl+f finds a word. in a terminal, <code>help -C</code> lists the commands "
            "and <code>help ls</code> explains one.</p><ul>" + "".join(toc) + "</ul>" + "\n".join(body)).encode("utf-8")
