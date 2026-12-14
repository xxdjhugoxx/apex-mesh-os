#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""APEX Mesh OS: build-time defaults from the environment. The default APEX map server address comes from the APEX_MAP_SERVER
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
# Optional second server, tried when the first does not answer (e.g. a home server behind the public one).
fb = os.environ.get("APEX_MAP_SERVER_FALLBACK", "").strip()
if fb and not re.fullmatch(r"[A-Za-z0-9.\-]+(:[0-9]{1,5})?", fb):
    raise SystemExit("APEX_MAP_SERVER_FALLBACK must be host[:port]")
if fb:
    env.Append(CPPDEFINES=[("APEX_MAP_SERVER_FALLBACK", '\\"%s\\"' % fb)])
# Default time zone id (src/helpers/TimeZones.h), e.g. APEX_TZ=3 for US Eastern. Unset: UTC
# until the first-boot wizard (or the first GPS fix) sets it.
tz = os.environ.get("APEX_TZ", "").strip()
if tz:
    if not tz.isdigit() or int(tz) > 63:
        raise SystemExit("APEX_TZ must be a zone id from src/helpers/TimeZones.h")
    env.Append(CPPDEFINES=[("APEX_TZ_DEFAULT_ID", int(tz))])

