#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""APEX Mesh OS: the default APEX map server address comes from the APEX_MAP_SERVER
environment variable at build time (e.g. APEX_MAP_SERVER=192.168.1.10:8097), so no LAN
address is ever written into the source. Unset = empty (the user types it on the device)."""
import os, re
Import("env")
srv = os.environ.get("APEX_MAP_SERVER", "").strip()
if srv and not re.fullmatch(r"[A-Za-z0-9.\-]+(:[0-9]{1,5})?", srv):
    raise SystemExit("APEX_MAP_SERVER must be host[:port]")
# A compile define (not a force-included header): SCons sees the flag change and rebuilds, so a
# public build can never reuse objects compiled with a LAN address.
env.Append(CPPDEFINES=[("APEX_MAP_SERVER_DEFAULT", '\\"%s\\"' % srv)])
