#!/usr/bin/env python3
"""Переписує .cld зі старого синтаксису на новий:  python3 migrate.py файл.cld ...
Запускати один раз на файл. Коментарі, рядки та номери рядків не змінюються."""
import re
import sys

TOKEN = re.compile(r'''(?P<skip>//[^\n]*|/\*.*?\*/|\s+)
    |(?P<lit>"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])+')
    |(?P<word>[A-Za-z_0-9]+)
    |(?P<op>\.\.=|\.\.|=>|->|==|!=|<=|>=|&&|\|\||.)''', re.S | re.X)

SIMPLE = {'fn': 'act', 'var': 'box', 'let': 'seal', 'return': 'give', 'import': 'use',
          'if': 'when', 'else': 'otherwise', 'elif': 'orwhen', 'while': 'during',
          'break': 'stop', 'continue': 'skip', 'for': 'each', 'in': 'inside'}


def migrate(source):
    toks = [[m.lastgroup, m.group()] for m in TOKEN.finditer(source)]
    code = [i for i, t in enumerate(toks) if t[0] != 'skip']
    text = [toks[i][1] for i in code]
    kind = [toks[i][0] for i in code]
    new = list(text)
    n = len(text)
    text_at = lambda i: text[i] if 0 <= i < n else ''
    depth, matches, pending_match = 0, [], False
    for_header, params, arm_start = False, 0, False
    for i, t in enumerate(text):
        if params:
            if t == '(':
                params += 1
            elif t == ')':
                params -= 1
                if not params and text_at(i + 1) == '->':
                    new[i + 1] = 'gives'
            elif t == ':':
                new[i] = ' as'
        if arm_start and t != '}':
            new[i] = ('otherwise' if t == 'else' else 'is ' + t)
            arm_start = False
            if t == 'else':
                continue
        if t == '{':
            depth += 1
            for_header = False
            if pending_match:
                matches.append(depth)
                pending_match, arm_start = False, True
        elif t == '}':
            if matches and matches[-1] == depth:
                matches.pop()
                arm_start = False
            depth -= 1
            if matches and matches[-1] == depth:
                arm_start = True
        elif kind[i] == 'word':
            if t == 'else' and text_at(i + 1) == 'if':
                new[i], new[i + 1] = 'orwhen', ''
                text[i + 1] = ''
            elif t == 'const' and i + 1 < n and kind[i + 1] == 'word':
                new[i] = 'seal'
            elif t == 'loop' and text_at(i + 1) == '{':
                new[i] = 'forever'
            elif t == 'match' and text_at(i - 1) in ('', '{', '}', ';') and \
                    text_at(i + 1) not in ('=', '+', '-', '.', ';', '('):
                new[i], pending_match = 'pick', True
            elif t == 'for':
                new[i], for_header = 'each', True
            elif t == 'in' and for_header:
                new[i] = ':'
            elif t == 'step' and for_header and text_at(i - 1) not in (':', ','):
                new[i] = 'by'
            elif t in SIMPLE:
                new[i] = SIMPLE[t]
                if t == 'fn':
                    j = i + 2
                    if text_at(j) == '(':
                        params = 0
                        for k in range(j, n):
                            params += {'(': 1, ')': -1}.get(text[k], 0)
                            if text[k] == ':':
                                new[k] = ' as'
                            if not params:
                                if text_at(k + 1) == '->':
                                    new[k + 1] = 'gives'
                                break
                        params = 0
        elif t in ('..', '..='):
            j = code[i]
            left = ' ' if j and toks[j - 1][0] != 'skip' else ''
            right = ' ' if j + 1 < len(toks) and toks[j + 1][0] != 'skip' else ''
            new[i] = left + ('~>' if t == '..' else '~>=') + right
        elif t == '=>' and matches:
            new[i] = '->'
    for i, v in zip(code, new):
        toks[i][1] = v
    out = ''.join(t[1] for t in toks)
    return out.replace('orwhen  ', 'orwhen ')


if __name__ == '__main__':
    for path in sys.argv[1:]:
        with open(path, encoding='utf-8', newline='') as f:
            old = f.read()
        with open(path, 'w', encoding='utf-8', newline='') as f:
            f.write(migrate(old))
        print('ok', path)
