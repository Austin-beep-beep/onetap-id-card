#!/usr/bin/env python3
"""
Onetap Labs Id — Simulator & Monogram Studio Generator
"""
import os
import sys
import subprocess

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
GEN_SCRIPT = os.path.join(SCRIPT_DIR, 'gen_simulator_html.py')

if __name__ == '__main__':
    res = subprocess.run([sys.executable, GEN_SCRIPT], check=True)
    sys.exit(res.returncode)
