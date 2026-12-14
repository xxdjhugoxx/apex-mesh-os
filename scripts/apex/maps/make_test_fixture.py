#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Writes test/fixtures/apex_sample.pmtiles for test/test_apex_v04.cpp (run from the repo root).
Tiles z10-12 over a small box; content "T<z>/<x>/<y>" except a run of identical "SEA" tiles,
so the file has leaf directories (tiny root cap), shared tile data and run-length entries."""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pmtiles_writer as w

def tiles():
    for z in (10, 11, 12):
        s = 1 << (z - 10)
        for x in range(280 * s, 280 * s + 4 * s):
            for y in range(440 * s, 440 * s + 3 * s):
                sea = (z == 12 and y == 440 * s)
                yield z, x, y, (b"SEA" if sea else ("T%d/%d/%d" % (z, x, y)).encode())

st = w.write("test/fixtures/apex_sample.pmtiles", tiles(), {"name": "test"}, (-81.6, 25.0, -80.0, 26.5), 11,
             root_cap=40, leaf_size=40)
print(st)
