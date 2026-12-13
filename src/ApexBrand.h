// SPDX-License-Identifier: MIT
// APEX Mesh OS: the product name the UI shows. Stock builds keep the upstream name,
// so upstream strings that use these macros read exactly as before without APEX_EXTRAS.
#pragma once
#if APEX_EXTRAS
#define APEX_PRODUCT_NAME  "APEX Mesh OS"
#define APEX_PRODUCT_UPPER "APEX MESH OS"
#define APEX_FILE_STEM     "apex"            // file names the device writes (crash dumps, GPX creator)
#define APEX_HTTP_UA       "apex-mesh-os"    // User-Agent on the few requests left (tile/map server)
// Upstream service hosts. APEX builds point them at the reserved ".invalid" TLD (RFC 2606:
// never resolves) AND hard-return before any request (see APEX_NO_UPSTREAM in UITask.cpp),
// so no build path can reach an upstream service. Stock builds keep the real hosts.
#define APEX_UPSTREAM_FW   "http://upstream.invalid"   // firmware releases / apps / langs / reports
#define APEX_UPSTREAM_WEB  "upstream.invalid"           // website (reader changelog)
#define APEX_UPSTREAM_FILES "(disabled in APEX Mesh OS)"  // USB files helper page
#else
#define APEX_PRODUCT_NAME  "wadamesh"
#define APEX_PRODUCT_UPPER "WADAMESH"
#define APEX_FILE_STEM     "wadamesh"
#define APEX_HTTP_UA       "wadamesh-touch"
#define APEX_UPSTREAM_FW   "http://firmware.wadamesh.com"
#define APEX_UPSTREAM_WEB  "wadamesh.com"
#define APEX_UPSTREAM_FILES "files.wadamesh.com"
#endif
