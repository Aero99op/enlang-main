"""Build The Enlng Book PDF (Edition 2026.1).

Source files live in book/src/*.txt. Format (one chapter per file):

    # Chapter title                 (first line)
    ## Section title
    ### Subsection title
    plain paragraph lines...        (blank line ends a paragraph)
    - bullet
    | a | b |                       (table rows; first row is the header)
    ::: code                        (program, run with website/enlng.exe; must exit 0)
    ...
    :::
    ::: code stdin=3\\n4            (same, with stdin)
    ::: err                         (invalid program; must exit non-zero)
    ::: src                         (shown only, never run)
    ::: sh                          (shell text, shown only)
    ::: cmd                         (shell commands run in temp dir, captured)
    ::: out                         (static output box)

Every `code` and `err` block is executed with the real toolchain so every
program is proven valid and every output/diagnostic is authentic.

Usage: python book/build_book.py [--no-run]
"""
import glob
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile

from reportlab.lib import colors
from reportlab.lib.enums import TA_LEFT
from reportlab.lib.pagesizes import A5
from reportlab.lib.styles import ParagraphStyle
from reportlab.lib.units import mm
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import (
    BaseDocTemplate, Frame, PageBreak, PageTemplate,
    Paragraph, Preformatted, Spacer, Table, TableStyle,
)
from reportlab.platypus.tableofcontents import TableOfContents

SIDE, TOPB, BOTB = 15, 14.5, 16.5
NL = chr(10)
CRLF = chr(13) + chr(10)
BSL = chr(92)
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
ENLNG = os.environ.get('ENLNG_BIN', os.path.join(ROOT, 'website', 'enlng.exe'))
CACHE = os.path.join(HERE, '.runcache.json')
OUT = os.path.join(HERE, 'out', 'enlangg_the_enlng.pdf')
os.makedirs(os.path.dirname(OUT), exist_ok=True)
VERSION = '2026.1'

F = 'C:/Windows/Fonts/'
pdfmetrics.registerFont(TTFont('Body', F + 'georgia.ttf'))
pdfmetrics.registerFont(TTFont('Body-B', F + 'georgiab.ttf'))
pdfmetrics.registerFont(TTFont('Body-I', F + 'georgiai.ttf'))
pdfmetrics.registerFont(TTFont('Body-BI', F + 'georgiaz.ttf'))
pdfmetrics.registerFontFamily('Body', normal='Body', bold='Body-B', italic='Body-I', boldItalic='Body-BI')
pdfmetrics.registerFont(TTFont('Sans', F + 'segoeui.ttf'))
pdfmetrics.registerFont(TTFont('Sans-B', F + 'segoeuib.ttf'))
pdfmetrics.registerFont(TTFont('Mono', F + 'consola.ttf'))
pdfmetrics.registerFont(TTFont('Mono-B', F + 'consolab.ttf'))
pdfmetrics.registerFontFamily('Mono', normal='Mono', bold='Mono-B', italic='Mono', boldItalic='Mono-B')

INK = colors.HexColor('#1b1f24')
MUTED = colors.HexColor('#5a636e')
ACCENT = colors.HexColor('#0b6b4d')
CODEBG = colors.HexColor('#f3f5f7')
OUTBG = colors.HexColor('#e9f3ee')
ERRBG = colors.HexColor('#fdf2f2')
ERRINK = colors.HexColor('#7f1d1d')
RULE = colors.HexColor('#c9d1d9')

PART_DIVIDERS = {
    1: ('Part I', 'The Core Language', 'Chapters 1 to 6: guided tour, dual grammar, values and declarations, operators, control flow, lists and maps.'),
    7: ('Part II', 'Abstractions, Modules & I/O', 'Chapters 7 to 12: text/regex/JSON, functions and closures, classes and MRO, errors and testing, modules and packages, files and OS.'),
    13: ('Part III', 'Systems, Concurrency, FFI & Ecosystem', 'Chapters 13 to 18: networking and HTTP, structured concurrency and AOT compilation, native C FFI, the standard library, EnlngDB and companion tools, debugger and LSP.'),
    19: ('Part IV', 'Algorithms & Case Study', 'Chapters 19 to 20: classic DSA patterns with Big-O guarantees and an end-to-end Log Sentinel analyzer.'),
    21: ('Part V', 'Benchmarks, Safety & Limits', 'Chapter 21: verified 2026.1 benchmarks against CPython, sanitizer and fuzz guarantees, and exact implementation bounds.'),
    22: ('Part VI', 'Authoritative Appendices', 'Chapters 22 to 24: complete keyword and grammar tables, all C/prelude built-ins, CLI flags, and Python/C/JS migration.'),
}

S = {
    'body': ParagraphStyle('body', fontName='Body', fontSize=9.6, leading=13.4, textColor=INK, spaceAfter=5, alignment=TA_LEFT),
    'h1': ParagraphStyle('h1', fontName='Sans-B', fontSize=20, leading=24, textColor=ACCENT, spaceBefore=0, spaceAfter=8, keepWithNext=True),
    'h2': ParagraphStyle('h2', fontName='Sans-B', fontSize=12.2, leading=15.5, textColor=INK, spaceBefore=10, spaceAfter=4, keepWithNext=True),
    'h3': ParagraphStyle('h3', fontName='Sans-B', fontSize=10.3, leading=13.5, textColor=INK, spaceBefore=7, spaceAfter=3, keepWithNext=True),
    'bullet': ParagraphStyle('bullet', fontName='Body', fontSize=9.5, leading=13.6, textColor=INK, leftIndent=13, bulletIndent=2, spaceAfter=2.5),
    'code': ParagraphStyle('code', fontName='Mono', fontSize=7.8, leading=9.8, textColor=INK, backColor=CODEBG, borderPadding=(5, 6, 5, 6), leftIndent=6, rightIndent=6, spaceBefore=2, spaceAfter=5),
    'out': ParagraphStyle('out', fontName='Mono', fontSize=7.8, leading=9.8, textColor=colors.HexColor('#12372a'), backColor=OUTBG, borderPadding=(5, 6, 5, 6), leftIndent=6, rightIndent=6, spaceBefore=2, spaceAfter=7),
    'err': ParagraphStyle('err', fontName='Mono', fontSize=7.8, leading=9.8, textColor=ERRINK, backColor=ERRBG, borderPadding=(5, 6, 5, 6), leftIndent=6, rightIndent=6, spaceBefore=2, spaceAfter=7),
    'label': ParagraphStyle('label', fontName='Sans-B', fontSize=7, leading=9, textColor=MUTED, spaceBefore=3, spaceAfter=1, keepWithNext=True),
    'cell': ParagraphStyle('cell', fontName='Body', fontSize=8.4, leading=11.2, textColor=INK),
    'cellh': ParagraphStyle('cellh', fontName='Sans-B', fontSize=8.0, leading=10.8, textColor=colors.white),
    'toc0': ParagraphStyle('toc0', fontName='Sans-B', fontSize=9.5, leading=14, textColor=ACCENT, spaceBefore=5, leftIndent=0),
    'toc1': ParagraphStyle('toc1', fontName='Sans', fontSize=8.9, leading=12.6, textColor=INK, leftIndent=10),
    'tocT': ParagraphStyle('tocT', fontName='Sans-B', fontSize=18, textColor=ACCENT, spaceAfter=10),
    'partKicker': ParagraphStyle('partKicker', fontName='Sans-B', fontSize=11, leading=14, textColor=MUTED, spaceAfter=4),
    'partTitle': ParagraphStyle('partTitle', fontName='Sans-B', fontSize=23, leading=27, textColor=ACCENT, spaceAfter=10),
    'partSub': ParagraphStyle('partSub', fontName='Body-I', fontSize=10, leading=14.2, textColor=MUTED),
}

WRAP = 66


def esc(t):
    return t.replace('&', '&amp;').replace('<', '&lt;').replace('>', '&gt;')


def inline(t):
    t = esc(t)
    t = re.sub(r'`([^`]+)`', r'<font name="Mono" size="8.4" color="#0b4f3a">\1</font>', t)
    t = re.sub(r'\*\*([^*]+)\*\*', r'<b>\1</b>', t)
    t = re.sub(r'(?<![\w*])_([^_]+)_(?![\w])', r'<i>\1</i>', t)
    return t


def wrap_lines(text):
    out = []
    for line in text.rstrip('\n').split('\n'):
        line = line.rstrip('\r').expandtabs(4)
        while len(line) > WRAP:
            out.append(line[:WRAP] + '\u21b5')
            line = '    ' + line[WRAP:]
        out.append(line)
    return '\n'.join(out)


def load_cache():
    try:
        return json.load(open(CACHE, encoding='utf-8'))
    except Exception:
        return {}


def run_program(src, stdin, cache, no_run):
    key = hashlib.sha256((VERSION + '\0' + ENLNG + '\0' + src + '\0' + stdin).encode('utf-8')).hexdigest()
    if key in cache:
        return cache[key]
    if no_run:
        return {'out': '(not run)', 'code': 0}
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, 'prog.enlng')
        open(path, 'w', encoding='utf-8', newline='\n').write(src)
        try:
            r = subprocess.run([ENLNG, 'run', 'prog.enlng'], cwd=d, input=stdin.encode('utf-8'),
                               capture_output=True, timeout=20)
            out = (r.stdout + r.stderr).decode('utf-8', 'replace').replace('\r\n', '\n')
            code = r.returncode
        except subprocess.TimeoutExpired:
            out, code = '(timed out)', 124
        out = out.replace(d, '<dir>').replace(d.replace(BSL, '/'), '<dir>')
    out = out.replace('prog.enlng', 'program.enlng')
    cache[key] = {'out': out, 'code': code}
    return cache[key]


def run_cmds(body, cache, no_run, cmd_files=None):
    """Run shell-style lines such as `enlng --version`; return text with real output."""
    key = hashlib.sha256((VERSION + '|cmd|' + ENLNG + '|' + body + repr(cmd_files)).encode('utf-8')).hexdigest()
    if key in cache:
        return cache[key]['out']
    if no_run:
        return body
    env = dict(os.environ)
    env['PATH'] = os.path.dirname(ENLNG) + os.pathsep + env['PATH']
    out = []
    with tempfile.TemporaryDirectory() as d:
        for name, content in (cmd_files or {}).items():
            full = os.path.join(d, name)
            os.makedirs(os.path.dirname(full), exist_ok=True)
            open(full, 'w', encoding='utf-8', newline=NL).write(content)
        for line in body.split(NL):
            if not line.strip():
                continue
            out.append('$ ' + line)
            try:
                r = subprocess.run(line, shell=True, cwd=d, env=env, capture_output=True, timeout=30)
                t = (r.stdout + r.stderr).decode('utf-8', 'replace').replace(CRLF, NL).rstrip(NL)
            except subprocess.TimeoutExpired:
                t = '(timed out)'
            t = t.replace(d, '<dir>').replace(d.replace(BSL, '/'), '<dir>')
            if t:
                out.append(t)
    text = NL.join(out)
    cache[key] = {'out': text, 'code': 0}
    return text


def parse_chapter(path):
    lines = open(path, encoding='utf-8').read().replace('\r\n', '\n').split('\n')
    title = lines[0].lstrip('# ').strip()
    blocks, i, para, table = [], 1, [], []

    def flush():
        nonlocal para, table
        if para:
            blocks.append(('p', ' '.join(para)))
            para = []
        if table:
            blocks.append(('table', table))
            table = []

    while i < len(lines):
        ln = lines[i]
        if ln.startswith('::: '):
            flush()
            kind = ln[4:].strip()
            body = []
            i += 1
            while i < len(lines) and lines[i] != ':::':
                body.append(lines[i])
                i += 1
            blocks.append(('block', kind, '\n'.join(body)))
        elif ln.startswith('### '):
            flush()
            blocks.append(('h3', ln[4:].strip()))
        elif ln.startswith('## '):
            flush()
            blocks.append(('h2', ln[3:].strip()))
        elif ln.startswith('- '):
            flush()
            blocks.append(('li', ln[2:].strip()))
        elif ln.startswith('|'):
            if para:
                flush()
            table.append([c.strip() for c in ln.strip().strip('|').split('|')])
        elif ln.strip() == '':
            flush()
        else:
            if table:
                flush()
            para.append(ln.strip())
        i += 1
    flush()
    return title, blocks


class Doc(BaseDocTemplate):
    def __init__(self, fn, **kw):
        super().__init__(
            fn,
            pagesize=A5,
            leftMargin=SIDE * mm,
            rightMargin=SIDE * mm,
            topMargin=TOPB * mm,
            bottomMargin=BOTB * mm,
            title='The Enlng Book (Edition ' + VERSION + ')',
            author='Enlangg project',
            subject='Canonical Reference Manual, toolchain ' + VERSION,
            **kw,
        )
        fr = Frame(
            self.leftMargin,
            self.bottomMargin,
            self.width,
            self.height,
            id='f',
            leftPadding=0,
            rightPadding=0,
            topPadding=0,
            bottomPadding=0,
        )
        self.addPageTemplates([PageTemplate(id='main', frames=[fr], onPage=self.decorate)])

    def decorate(self, canv, doc):
        if doc.page == 1:
            return
        canv.saveState()
        canv.setFont('Sans', 7.5)
        canv.setFillColor(MUTED)
        canv.drawString(doc.leftMargin, 9 * mm, 'The Enlng Book  \u00b7  Edition ' + VERSION)
        canv.drawRightString(A5[0] - doc.rightMargin, 9 * mm, str(doc.page))
        canv.setStrokeColor(RULE)
        canv.setLineWidth(0.4)
        canv.line(doc.leftMargin, 12.5 * mm, A5[0] - doc.rightMargin, 12.5 * mm)
        canv.restoreState()

    def afterFlowable(self, fl):
        if getattr(fl, '_toc', None):
            level, text = fl._toc
            self.notify('TOCEntry', (level, text, self.page))
            self.canv.bookmarkPage(text)
            self.canv.addOutlineEntry(text, text, level)


def part_divider_flow(part_label, part_title, part_desc):
    p_kicker = Paragraph(esc(part_label.upper()), S['partKicker'])
    p_title = Paragraph(esc(part_title), S['partTitle'])
    p_title._toc = (0, '%s: %s' % (part_label, part_title))
    p_desc = Paragraph(esc(part_desc), S['partSub'])
    return [Spacer(1, 34 * mm), p_kicker, p_title, p_desc, PageBreak()]


def chapter_heading(num, title):
    label = 'Chapter %d' % num
    p = Paragraph('<font name="Sans" size="8.5" color="#5a636e">%s</font><br/>%s' % (esc(label.upper()), esc(title)), S['h1'])
    p._toc = (1, '%d. %s' % (num, title))
    return p


def code_flow(text, style, label=None):
    items = []
    if label:
        items.append(Paragraph(label, S['label']))
    lines = wrap_lines(text).split('\n')
    chunk = 44
    for k in range(0, len(lines), chunk):
        items.append(Preformatted('\n'.join(lines[k:k + chunk]), S[style]))
    return items


def build(no_run=False):
    cache = load_cache()
    chapter_files = sorted(glob.glob(os.path.join(HERE, 'src', '*.txt')))
    story = []
    toc = TableOfContents()
    toc.levelStyles = [S['toc0'], S['toc1']]

    # Cover Page
    story.append(Spacer(1, 30 * mm))
    story.append(Paragraph('<font name="Sans-B" size="10" color="#5a636e">EDITION %s  \u00b7  C99 TOOLCHAIN</font>' % VERSION, ParagraphStyle('c0', parent=S['body'], leading=14)))
    story.append(Spacer(1, 3 * mm))
    story.append(Paragraph('<font name="Sans-B" size="28" color="#0b6b4d">Enlangg</font>', ParagraphStyle('c1', parent=S['body'], leading=34)))
    story.append(Paragraph('<font name="Sans-B" size="18">The Enlng Book</font>', ParagraphStyle('c2', parent=S['body'], leading=24)))
    story.append(Spacer(1, 8 * mm))
    story.append(Paragraph(
        'The canonical programming manual for the Enlng language and its C99 toolchain. '
        'Every grammar rule, built-in signature, operator precedence level, and runtime bound '
        'is derived directly from the C implementation, and every runnable program in this book '
        'was executed live against <font name="Mono" size="8.4">enlng %s</font>.' % VERSION,
        S['body'],
    ))
    story.append(Spacer(1, 56 * mm))
    story.append(Paragraph('<font name="Sans" size="8" color="#5a636e">github.com/Aero99op/enlang-main  \u00b7  MIT License  \u00b7  Pure C99 + GCC Native</font>', S['body']))
    story.append(PageBreak())

    # Table of Contents
    story.append(Paragraph('Contents', S['tocT']))
    story.append(toc)
    story.append(PageBreak())

    code_total = 0
    code_passed = 0
    err_total = 0
    err_passed = 0
    code_failures = []
    err_failures = []

    for n, path in enumerate(chapter_files, 1):
        if n in PART_DIVIDERS:
            story.extend(part_divider_flow(*PART_DIVIDERS[n]))
        title, blocks = parse_chapter(path)
        base = os.path.basename(path)
        story.append(chapter_heading(n, title))

        for b in blocks:
            if b[0] == 'p':
                story.append(Paragraph(inline(b[1]), S['body']))
            elif b[0] == 'h2':
                story.append(Paragraph(esc(b[1]), S['h2']))
            elif b[0] == 'h3':
                story.append(Paragraph(esc(b[1]), S['h3']))
            elif b[0] == 'li':
                story.append(Paragraph(inline(b[1]), S['bullet'], bulletText='\u2022'))
            elif b[0] == 'table':
                rows = b[1]
                if len(rows) > 1 and all(set(c) <= set('-: ') for c in rows[1]):
                    rows = [rows[0]] + rows[2:]
                ncol = len(rows[0])
                data = [
                    [Paragraph(inline(c), S['cellh'] if r == 0 else S['cell']) for c in row + [''] * (ncol - len(row))]
                    for r, row in enumerate(rows)
                ]
                avail = A5[0] - 2 * SIDE * mm
                lens = [max(len(r[c]) if c < len(r) else 0 for r in rows) for c in range(ncol)]
                wts = [min(max(l, 6), 60) ** 0.8 for l in lens]
                colw = [avail * w / sum(wts) for w in wts]
                t = Table(data, colWidths=colw, repeatRows=1, hAlign='LEFT')
                t.setStyle(TableStyle([
                    ('BACKGROUND', (0, 0), (-1, 0), ACCENT),
                    ('GRID', (0, 0), (-1, -1), 0.3, RULE),
                    ('VALIGN', (0, 0), (-1, -1), 'TOP'),
                    ('ROWBACKGROUNDS', (0, 1), (-1, -1), [colors.white, CODEBG]),
                    ('LEFTPADDING', (0, 0), (-1, -1), 4),
                    ('RIGHTPADDING', (0, 0), (-1, -1), 4),
                    ('TOPPADDING', (0, 0), (-1, -1), 2.5),
                    ('BOTTOMPADDING', (0, 0), (-1, -1), 2.5),
                ]))
                story.append(t)
                story.append(Spacer(1, 7))
            elif b[0] == 'block':
                kind, body = b[1], b[2]
                kparts = kind.split(' ', 1)
                k = kparts[0]
                stdin = ''
                if len(kparts) > 1 and kparts[1].startswith('stdin='):
                    stdin = kparts[1][6:].replace('\\n', '\n') + '\n'
                if k == 'code':
                    code_total += 1
                    res = run_program(body, stdin, cache, no_run)
                    if not no_run and res['code'] != 0:
                        code_failures.append((base, body[:70], res))
                    else:
                        code_passed += 1
                    story.extend(code_flow(body, 'code', 'PROGRAM'))
                    story.extend(code_flow(res['out'].rstrip('\n') or '(no output)', 'out', 'OUTPUT'))
                elif k == 'err':
                    err_total += 1
                    res = run_program(body, stdin, cache, no_run)
                    if not no_run and res['code'] == 0:
                        err_failures.append((base, body[:70], res))
                    else:
                        err_passed += 1
                    story.extend(code_flow(body, 'code', 'PROGRAM WITH A MISTAKE'))
                    story.extend(code_flow(res['out'].rstrip('\n') or '(no output)', 'err', 'WHAT enlng %s PRINTS' % VERSION))
                elif k == 'cmd':
                    cmd_files, cmds = {}, body
                    if body.startswith('@@ '):
                        head, cmds = body.split(NL + '@@@' + NL, 1)
                        for part in head.split('@@ ')[1:]:
                            nm, _, content = part.partition(NL)
                            cmd_files[nm.strip()] = content
                    story.extend(code_flow(run_cmds(cmds, cache, no_run, cmd_files), 'out', 'TERMINAL'))
                elif k == 'src':
                    story.extend(code_flow(body, 'code', 'SOURCE'))
                elif k == 'sh':
                    story.extend(code_flow(body, 'code', 'TERMINAL'))
                elif k == 'out':
                    story.extend(code_flow(body, 'out', 'OUTPUT'))

        if n < len(chapter_files):
            story.append(PageBreak())

    json.dump(cache, open(CACHE, 'w', encoding='utf-8'))
    doc = Doc(OUT)
    doc.multiBuild(story)
    return {
        'chapters': len(chapter_files),
        'code_total': code_total,
        'code_passed': code_passed,
        'err_total': err_total,
        'err_passed': err_passed,
        'code_failures': code_failures,
        'err_failures': err_failures,
    }


if __name__ == '__main__':
    no_run = '--no-run' in sys.argv
    stats = build(no_run)
    from pypdf import PdfReader
    try:
        pages = len(PdfReader(OUT).pages)
    except Exception:
        pages = '?'
    print(
        'chapters: %d | code blocks: %d/%d exit 0 | err blocks: %d/%d non-zero | pages: %s'
        % (
            stats['chapters'],
            stats['code_passed'],
            stats['code_total'],
            stats['err_passed'],
            stats['err_total'],
            pages,
        )
    )
    for f in stats['code_failures']:
        print('FAILED CODE RUN:', f[0], repr(f[1]), 'code=', f[2]['code'], 'out=', f[2]['out'][:240])
    for f in stats['err_failures']:
        print('UNEXPECTED ZERO EXIT IN ERR BLOCK:', f[0], repr(f[1]), 'out=', f[2]['out'][:240])
    if (stats['code_failures'] or stats['err_failures']) and not no_run:
        sys.exit(1)
