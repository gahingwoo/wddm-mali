#!/usr/bin/env python3
"""analysis.py - collect what the static analysis tools report, and compare
it with the accepted findings (static-analysis.yml).

  analysis.py prefast   the *.nativecodeanalysis.xml logs of build.ps1 -Analyze
  analysis.py inf       InfVerif over every built INF, in every mode
  analysis.py api       ApiValidator over every built .sys
  analysis.py codeql F  the results of a SARIF file

Findings go to analysis-out/<tool>.tsv, in the format of baseline.tsv. The
exit code is 1 for a finding that baseline.tsv does not have.

baseline.tsv, one accepted finding per line, tab separated:
  tool  rule  count  file  class  reason  source line
class is annotation (the code is right, the prototype does not say so),
noise (the tool is wrong), or accepted (right, and left as it is on purpose).
A finding is matched by tool, rule, file and the text of its source line, so
moving code does not make it new; editing the line does. To accept one, copy
its line from analysis-out (in the run's artifact) and give a class and a
reason. A line whose finding is gone is only named, not an error: remove it.

infverif.tsv names, for every INF, the InfVerif modes it has to pass.

SPDX-License-Identifier: GPL-2.0-only
"""
import collections, glob, json, os, re, shutil, subprocess, sys
import urllib.parse
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
OUT = os.path.join(REPO, 'analysis-out')
KITS = r'C:\Program Files (x86)\Windows Kits\10'
WDK = os.environ.get('WDK_VERSION', '10.0.26100.0')
SELF = '.github/analysis/selftest/'
# What has to be found in selftest.c, or the tool did not look.
SELFTEST = {
    'prefast': ['C26165', 'C28121', 'C6011'],
    'codeql': ['cpp/drivers/irql-too-high', 'cpp/microsoft/public/likely-bugs/unguardednullreturndereference'],
}

Finding = collections.namedtuple('Finding', 'tool rule file line text func msg')


def rel(path):
    """repository path, with the case git has"""
    p = os.path.normpath(path)
    try:
        r = os.path.relpath(p, REPO)
    except ValueError:
        return None
    if r.startswith('..'):
        return None
    return TRACKED.get(r.replace('\\', '/').lower())


TRACKED = {f.lower(): f for f in subprocess.run(
    ['git', '-c', 'core.quotepath=off', 'ls-files'], cwd=REPO, capture_output=True,
    text=True, check=True).stdout.split('\n') if f}
_src = {}


def srcline(f, n):
    if f not in _src:
        with open(os.path.join(REPO, f), encoding='utf-8', errors='replace') as h:
            _src[f] = h.read().split('\n')
    s = _src[f]
    return ' '.join(s[n - 1].split()) if 0 < n <= len(s) else ''


def prefast():
    logs = [p for p in glob.glob(os.path.join(REPO, '**', '*.xml'), recursive=True, include_hidden=True)
            if 'nativecodeanalysis' in p.lower()]
    print(f'{len(logs)} PREfast logs')
    if not logs:
        sys.exit('no PREfast log: /analyze did not run')
    seen, outside = {}, collections.Counter()
    for p in logs:
        for d in ET.parse(p).getroot().iter('DEFECT'):
            sfa = d.find('SFA')
            path = os.path.join(sfa.findtext('FILEPATH') or '', sfa.findtext('FILENAME') or '')
            rule, line = 'C' + d.findtext('DEFECTCODE'), int(sfa.findtext('LINE') or 0)
            f = rel(path)
            if not f:       # WDK header, generated file
                outside[(rule, os.path.basename(path))] += 1
                continue
            msg = ' '.join((d.findtext('DESCRIPTION') or '').split())
            seen.setdefault((rule, f, line, msg), Finding(
                'prefast', rule, f, line, srcline(f, line), d.findtext('FUNCTION') or '', msg))
    for (rule, f), n in sorted(outside.items()):
        print(f'  outside the repository: {n} x {rule} in {f}')
    # a source file built into two drivers reports one finding per line and rule
    one = {}
    for x in seen.values():
        one.setdefault((x.rule, x.file, x.line), x)
    return list(one.values())


def codeql(sarif):
    with open(sarif, encoding='utf-8') as h:
        doc = json.load(h)
    res = {}
    for run in doc['runs']:
        for r in run.get('results', []):
            loc = r['locations'][0]['physicalLocation']
            f = TRACKED.get(urllib.parse.unquote(loc['artifactLocation']['uri']).lower())
            if not f:
                print('  outside the repository:', r['ruleId'], loc['artifactLocation']['uri'])
                continue
            line = loc.get('region', {}).get('startLine', 0)
            res.setdefault((r['ruleId'], f, line), Finding(
                'codeql', r['ruleId'], f, line, srcline(f, line), '',
                ' '.join(r['message']['text'].split())))
    return list(res.values())


def built(ext):
    """{name: path} of the build's outputs, one per name"""
    res = {}
    for p in sorted(glob.glob(os.path.join(REPO, '**', '*' + ext), recursive=True)):
        r = os.path.relpath(p, REPO).replace('\\', '/')
        if '/ARM64/Release/' in '/' + r and '/selftest/' not in r and 'analysis-out' not in r:
            res.setdefault(os.path.basename(p).lower(), p)
    return res


def tool(name):
    c = sorted(glob.glob(os.path.join(KITS, '**', name), recursive=True))
    c = [p for p in c if WDK in p and 'x64' in p.lower()] or [p for p in c if 'x64' in p.lower()] or c
    if not c:
        sys.exit(f'no {name} in the WDK')
    print(name + ':', c[0])
    return c[0]


# basic, declarative, universal, WHQL signature, Windows Driver (the strictest)
MODES = ['v', 'k', 'u', 'h', 'w']


def tsv(path):
    """A baseline's lines. Only LF ends one: with Python's own newlines a stray
    CR in the middle of a line made two of it. CRs are dropped."""
    if not os.path.exists(path):
        return []
    with open(path, encoding='utf-8', newline='\n') as h:
        return [ln.replace('\r', '').rstrip('\n') for ln in h]


def inf():
    exe = tool('infverif.exe')
    infs = built('.inf')
    for f in TRACKED.values():      # packages with no project
        n = os.path.basename(f).lower()
        if n.endswith('.inf') and n not in infs:
            print('not built, checked from the source:', f)
            infs[n] = os.path.join(REPO, f)
    want = {}
    p = os.path.join(HERE, 'infverif.tsv')
    for ln in tsv(p):
        if ln.strip() and not ln.startswith('#'):
            n, m = ln.split('\t')[:2]
            want[n.lower()] = m.split()
    bad = 0
    lines = []
    for n, path in sorted(infs.items()):
        ok = []
        for m in MODES:
            r = subprocess.run([exe, '/' + m, path], capture_output=True, text=True)
            if r.returncode == 0:
                ok.append(m)
                continue
            text = [' '.join(x.split()) for x in (r.stdout + r.stderr).split('\n') if x.strip()]
            must = n not in want or m in want[n]
            print(f'{"FAIL" if must else "known"} {n} /{m}')
            for x in text:
                print('      ' + x)
        lines.append(f'{n}\t{" ".join(ok)}\n')
        if n not in want:
            print(f'NEW: {n} is not in infverif.tsv; it passes: {" ".join(ok)}')
            bad += 1
        elif set(want[n]) - set(ok):
            print(f'NEW: {n} no longer passes: {" ".join(sorted(set(want[n]) - set(ok)))}')
            bad += 1
        elif set(ok) - set(want[n]):
            print(f'{n} passes more than infverif.tsv asks: {" ".join(ok)}')
    for n in sorted(set(want) - set(infs)):
        print('in infverif.tsv, not in the build:', n)
        bad += 1
    with open(os.path.join(OUT, 'infverif.tsv'), 'w', encoding='utf-8', newline='\n') as h:
        h.writelines(lines)
    return bad


def api():
    exe = tool('ApiValidator.exe')
    xmls = glob.glob(os.path.join(KITS, 'build', WDK, 'universalDDIs', 'arm64', '*.xml')) or \
        glob.glob(os.path.join(KITS, 'build', 'universalDDIs', 'arm64', '*.xml'))
    ddis = [p for p in xmls if os.path.basename(p).lower() == 'universalddis.xml']
    if not ddis:
        sys.exit(f'no UniversalDDIs.xml: {xmls}')
    res = []
    syss = built('.sys')
    if not syss:
        sys.exit('no .sys was built')
    for n, path in sorted(syss.items()):
        d = os.path.join(OUT, 'api', n[:-4])
        os.makedirs(d, exist_ok=True)
        shutil.copy(path, d)
        cmd = [exe, '-DriverPackagePath:' + d, '-SupportedApiXmlFiles:' + ddis[0],
               '-ApiExtractorExePath:' + os.path.dirname(exe), '-StrictCompliance:TRUE']
        wl = [p for p in xmls if 'modulewhitelist' in os.path.basename(p).lower()]
        if wl:
            cmd.append('-ModuleWhiteListXmlFiles:' + wl[0])
        r = subprocess.run(cmd, capture_output=True, text=True)
        text = [' '.join(x.split()) for x in (r.stdout + r.stderr).split('\n') if x.strip()]
        print(f'{n}: exit {r.returncode}')
        for x in text:
            print('      ' + x)
        if r.returncode:
            hits = [x for x in text if re.search(r'error|not supported|warning', x, re.I)] or [f'exit {r.returncode}']
            for x in hits:
                x = x.replace(d + os.sep, '').replace(d, '')
                res.append(Finding('api', 'ApiValidator', n, 0, x, '', x))
    shutil.rmtree(os.path.join(OUT, 'api'), ignore_errors=True)
    return res


def check(name, finds):
    own = [f for f in finds if f.file.startswith(SELF)]
    finds = [f for f in finds if not f.file.startswith(SELF)]
    bad = 0
    if name in SELFTEST:
        got = {f.rule for f in own}
        print('selftest.c:', ', '.join(sorted(got)) or 'nothing')
        for r in SELFTEST[name]:
            if r not in got:
                print(f'FAIL: {r} did not fire on selftest.c, so its silence elsewhere means nothing')
                bad += 1
    base = {}
    p = os.path.join(HERE, 'baseline.tsv')
    for i, ln in enumerate(tsv(p), 1):
        if not ln.strip() or ln.startswith('#'):
            continue
        c = ln.split('\t')
        if len(c) != 7 or c[4] not in ('annotation', 'noise', 'accepted') or not c[5]:
            sys.exit(f'baseline.tsv:{i}: want 7 columns, a class and a reason')
        if c[0] == name:
            base[(c[1], c[3], c[6])] = [int(c[2]), c[4], c[5]]
    groups = collections.defaultdict(list)
    for f in sorted(finds, key=lambda f: (f.file, f.line, f.rule)):
        groups[(f.rule, f.file, f.text)].append(f)
    new = []
    with open(os.path.join(OUT, name + '.tsv'), 'w', encoding='utf-8', newline='\n') as h:
        for (rule, file, text), v in groups.items():
            n, cls, why = base.get((rule, file, text), [0, '', ''])
            h.write('\t'.join([name, rule, str(len(v)), file, cls, why, text]) + '\n')
            if len(v) > n:
                new += v if not n else v[n:]
    with open(os.path.join(OUT, name + '.txt'), 'w', encoding='utf-8', newline='\n') as h:
        for f in sorted(finds, key=lambda f: (f.rule, f.file, f.line)):
            h.write(f'{f.file}:{f.line}: {f.rule}: {f.func}: {f.msg}\n    {f.text}\n')
    rules = collections.Counter(f.rule for f in finds)
    print(f'{name}: {len(finds)} findings, {len(new)} new')
    for r, n in rules.most_common():
        print(f'  {n:5} {r}')
    for k in sorted(set(base) - set(groups)):
        print(f'gone, remove it from baseline.tsv: {k[1]}: {k[0]}: {k[2]}')
    for f in new:
        print(f'NEW {f.file}:{f.line}: {f.rule}: {f.func}: {f.msg}')
        print(f'::error file={f.file},line={max(f.line, 1)}::{f.rule}: {f.msg}'.replace('\n', ' '))
    s = os.environ.get('GITHUB_STEP_SUMMARY')
    if s:
        with open(s, 'a', encoding='utf-8', newline='\n') as h:
            h.write(f'### {name}: {len(finds)} findings, {len(new)} new\n\n')
            h.writelines(f'- `{f.file}:{f.line}` {f.rule}: {f.msg}\n' for f in new[:200])
    return bad + len(new)


def main():
    os.makedirs(OUT, exist_ok=True)
    cmd = sys.argv[1]
    if cmd == 'inf':
        bad = inf()
    elif cmd == 'codeql':
        bad = check(cmd, codeql(sys.argv[2]))
    else:
        bad = check(cmd, {'prefast': prefast, 'api': api}[cmd]())
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
