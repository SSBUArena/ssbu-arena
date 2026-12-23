"""sdklift.py's one file (sdklift_gen.c: 1,375 functions, a minute of compiler on one core) as several that say the same: the
functions are no longer static, each file declares those it calls, the last one holds the tables."""
import re

FUNCTION = re.compile(r'^static void (f_[0-9a-f]+)\(Ctx \*c\) \{$')


def split(text, n):
    """[text of each file]. The functions stay in their order, each file with about the same amount of text."""
    lines = text.split('\n')
    at = [i for i, l in enumerate(lines) if FUNCTION.match(l)]
    end = lines.index('#undef call_indirect')
    head = [l for l in lines[:at[0]] if not re.match(r'^static void f_[0-9a-f]+\(Ctx \*c\);$', l)]
    dispatch = [l for l in lines[end:] if l.startswith('static void sdk_call_indirect(')]
    if len(dispatch) != 1 or len(at) != len(set(FUNCTION.match(lines[i]).group(1) for i in at)):
        raise ValueError('sdklift_gen.c is not as sdklift.py writes it')
    bodies = ['\n'.join(lines[a:b]) for a, b in zip(at, at[1:] + [end])]
    names = [FUNCTION.match(lines[i]).group(1) for i in at]
    total, parts, now, size = sum(map(len, bodies)), [], [], 0
    for b in bodies:
        now.append(b)
        size += len(b)
        if size >= total * (len(parts) + 1) / n and len(parts) < n - 1:
            parts.append(now)
            now = []
    parts.append(now)
    out = []
    for k, p in enumerate(parts):
        body = '\n'.join(p)
        last = k == len(parts) - 1
        uses = names if last else sorted(set(re.findall(r'\b(f_[0-9a-f]+)\(c\)', body)) | {FUNCTION.match(b.split('\n', 1)[0]).group(1) for b in p})
        body = re.sub(r'(?m)^static (void f_[0-9a-f]+\(Ctx \*c\) \{)$', r'\1', body)
        out.append('\n'.join(head + ['void %s(Ctx *c);' % x for x in uses]) + '\n' + body + '\n' + ('\n'.join(lines[end:]) if last else '#undef call_indirect\n' + dispatch[0] + '\n'))
    return out
