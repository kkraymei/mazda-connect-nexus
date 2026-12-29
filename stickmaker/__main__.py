# SPDX-License-Identifier: AGPL-3.0-or-later
"""Stick maker entry: no arguments opens the window, arguments run the command line.
  python product/stickmaker            (or double-click StickMaker.cmd on Windows)
  python product/stickmaker --help
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

if __name__ == "__main__":
    if len(sys.argv) > 1:
        from cphud_stick import cli
        sys.exit(cli.main(sys.argv[1:]))
    from cphud_stick import gui
    gui.main()
