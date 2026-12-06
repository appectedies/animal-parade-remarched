#!/usr/bin/env python3
"""Animal Parade Mod Manager: switch mods on and off, edit shops and recipes, build and play.

Needs PySide6 (pip install PySide6, or your distribution's python-pyside6 package).
"""
import sys

try:
    from apmod_gui.main import main
except ImportError as e:
    if "PySide6" in str(e):
        sys.exit("The mod manager needs PySide6: pip install PySide6 (or your distribution's python-pyside6)")
    raise

sys.exit(main())
