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
out_dir = os.path.join(env.get("PROJECT_DIR", "."), "scripts", "build")
os.makedirs(out_dir, exist_ok=True)
with open(os.path.join(out_dir, "apex_local.h"), "w") as f:
    f.write("/* Generated at build from APEX_MAP_SERVER - do not commit */\n#pragma once\n")
    f.write('#define APEX_MAP_SERVER_DEFAULT "%s"\n' % srv)
env.Append(CPPPATH=[out_dir])
env.Append(CCFLAGS=["-include", "apex_local.h"])
