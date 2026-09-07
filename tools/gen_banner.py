#!/usr/bin/env python3
"""Regenerate banner.h from assets/benco_ascii_block.txt.  python3 tools/gen_banner.py > banner.h"""
import sys, os
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
lines = open(os.path.join(root,'assets/benco_ascii_block.txt'), encoding='utf-8').read().rstrip('\n').split('\n')
print('// banner.h -- BENCO logo shown when a terminal opens the CDC port.\n//')
print('// GENERATED from assets/benco_ascii_block.txt. To regenerate after editing\n// the asset:\n//')
print('//   python3 tools/gen_banner.py > banner.h\n//')
print('// UTF-8 block characters (U+2588 / U+2584). Any terminal that can show a box')
print('// drawing character renders it; one that cannot shows mojibake, which is')
print('// cosmetic and does not affect the command line.')
print('#pragma once\n')
print('static const char *const BENCO_BANNER[] = {')
for l in lines:
    print('    "%s\\r\\n",' % l.replace('\\','\\\\').replace('"','\\"').rstrip())
print('};')
