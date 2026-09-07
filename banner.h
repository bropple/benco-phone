// banner.h -- BENCO logo shown when a terminal opens the CDC port.
//
// GENERATED from assets/benco_ascii_block.txt. To regenerate after editing
// the asset:
//
//   python3 tools/gen_banner.py > banner.h
//
// UTF-8 block characters (U+2588 / U+2584). Any terminal that can show a box
// drawing character renders it; one that cannot shows mojibake, which is
// cosmetic and does not affect the command line.
#pragma once

static const char *const BENCO_BANNER[] = {
    "██████████████ █████████████████████████████ ██████████████ ██████████████\r\n",
    "██████████████ █████████████████████████████ ██████████████ ██████████████\r\n",
    "██████▄▄▄▄   █ ██████▄▄▄▄▄▄▄▄ ▄▄▄▄▄▄▄▄▄▄▄▄▄▄ ██████████████ ██████████████\r\n",
    "██████████████ ██████████████ ██████████████ ██████         █████    █████\r\n",
    "██████████████ ██████████████ ██████████████ ██████████████ ██████████████\r\n",
    "██████▄▄▄▄▄  █ ██████▄▄▄▄▄▄▄▄ ██████  ██████ ██████████████ ██████████████\r\n",
    "██████████████ ██████████████ ██████  ██████ ██████████████ ██████████████\r\n",
};
