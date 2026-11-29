#!/usr/bin/env python3
"""Contributor rules for pull requests (CONTRIBUTING.md, "Pull requests" and "Large work and new boards").

Run by .github/workflows/pr-rules.yml on every pull request, from the BASE branch's copy of this file,
so a PR cannot relax the rules it is checked against.

usage: pr_rules.py --profile kernel|userland [--labels a,b] BASE HEAD
       (diff = BASE...HEAD; exit 0 = every rule passed, 1 = a rule failed, 2 = usage or git error)

Each failure prints the rule, the files, why the rule exists and what to do instead. Rules marked
"label" pass when a maintainer sets the `maintainer-approved` label after agreeing the change in an
issue; contributors cannot set labels. Prebuilt binaries have no override.
"""
import argparse
import fnmatch
import subprocess
import sys

APPROVED = 'maintainer-approved'
MAX_CODE_LINES = 1500   # added lines outside *.md
MAX_FILES = 40

# Files whose change can loosen a safety audit or reach a phone. Matched against the full path.
PROTECTED = {
    'kernel': [
        '.github/*',
        'tools/test-bluejay-boot.py', 'tools/*audit*.py', 'tools/el2_audit.py',
        'tools/safety-check', 'tools/safety_lib.py', 'tools/*guard*',
        'tools/phone', 'tools/phone-*', 'tools/phone_*.py',
        'tools/fflash-userdata.sh', 'tools/fboot*', 'tools/xrun', 'tools/xrun[-_]*',
    ],
    'userland': ['.github/*'],
}
# A new audit module or a test is an addition, not a loosening.
PROTECTED_ADD_OK = ['tools/audit_*.py', 'tools/test_*']


def git(*args):
    try:
        return subprocess.run(['git', *args], check=True, capture_output=True, text=True).stdout
    except subprocess.CalledProcessError as e:
        sys.exit('pr_rules: git %s failed: %s' % (' '.join(args), e.stderr.strip()))


def changes(base, head):
    """[(status, path, added_or_None)] for BASE...HEAD; added is None for a binary file."""
    status = {}
    for line in git('diff', '--name-status', '--no-renames', '%s...%s' % (base, head)).splitlines():
        st, path = line.split('\t', 1)
        status[path] = st[0]
    out = []
    for line in git('diff', '--numstat', '--no-renames', '%s...%s' % (base, head)).splitlines():
        add, _dele, path = line.split('\t', 2)
        out.append((status.get(path, 'M'), path, None if add == '-' else int(add)))
    return out


def match(path, pats):
    return any(fnmatch.fnmatchcase(path, p) for p in pats)


def check(profile, ch, labels, base_has_dir):
    """Return a list of (rule, files, why, do_instead, overridable) failures."""
    fails = []
    approved = APPROVED in labels

    binaries = [p for st, p, add in ch if add is None and st != 'D']
    if binaries:
        fails.append(('prebuilt binaries', binaries,
                      'a binary cannot be reviewed, and these end up on a phone',
                      'commit the source and build it in the build or image step', False))

    code = sum(add or 0 for st, p, add in ch if not p.endswith('.md'))
    if code > MAX_CODE_LINES or len(ch) > MAX_FILES:
        fails.append(('PR too large', ['%d added code lines (limit %d), %d files (limit %d)'
                                       % (code, MAX_CODE_LINES, len(ch), MAX_FILES)],
                      'one concern per PR; a large PR cannot be reviewed for hardware safety',
                      'open an issue with a split plan, then one PR per part', True))

    prot = [p for st, p, add in ch if match(p, PROTECTED[profile])
            and not (st == 'A' and match(p, PROTECTED_ADD_OK))]
    if prot:
        fails.append(('safety audit, phone tool or CI changed', prot,
                      'these files guard the phone and the build; a change can loosen them',
                      'agree the change in an issue first; put new-board checks in a new audit module', True))

    if profile == 'kernel':
        frozen = [p for st, p, add in ch if p.startswith('xnu/patches/') and p.endswith('.patch') and st != 'A']
        if frozen:
            fails.append(('existing kernel patch changed', frozen,
                          'existing patches are what booted on the tested phones; editing one changes their kernel',
                          'add a new numbered patch on top', True))
        new_trees = sorted({'/'.join(p.split('/')[:3]) for st, p, add in ch
                            if st == 'A' and p.split('/')[0] in ('device', 'soc') and p.count('/') >= 3
                            and not base_has_dir('/'.join(p.split('/')[:3]))})
        shared = [p for st, p, add in ch if st != 'A' and (p.startswith('shim/') or p.startswith('tools/'))]
        if new_trees and shared:
            fails.append(('new board mixed with shared-code changes',
                          ['new: ' + ', '.join(new_trees)] + shared,
                          'shared code runs on every board; its change needs its own review and a bluejay result',
                          'send the shared change (board hooks, refactors) as its own PR first', True))

    return [f for f in fails if not (f[4] and approved)]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--profile', choices=sorted(PROTECTED), required=True)
    ap.add_argument('--labels', default='')
    ap.add_argument('base')
    ap.add_argument('head')
    a = ap.parse_args()
    labels = {x.strip() for x in a.labels.split(',') if x.strip()}
    ch = changes(a.base, a.head)

    def base_has_dir(d):
        return bool(git('ls-tree', '--name-only', a.base, d + '/').strip())

    fails = check(a.profile, ch, labels, base_has_dir)
    for rule, files, why, do, over in fails:
        print('RULE FAILED: %s' % rule)
        for f in files[:20]:
            print('  %s' % f)
        if len(files) > 20:
            print('  ... and %d more' % (len(files) - 20))
        print('  why: %s' % why)
        print('  do instead: %s%s' % (do, ' (or a maintainer sets `%s`)' % APPROVED if over else ''))
    print('RESULT: %s %d files, %d rule(s) failed (see CONTRIBUTING.md)'
          % ('FAIL' if fails else 'PASS', len(ch), len(fails)))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
