#!/usr/bin/env python3
"""Stable workflow entry point; implementation lives in setup."""
import runpy
import sys

if __name__ == "__main__":
    runpy.run_module("setup.lifecycle", run_name="__main__")
else:
    from setup import lifecycle as implementation
    sys.modules[__name__] = implementation
