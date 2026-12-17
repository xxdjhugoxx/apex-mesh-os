// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8: how many catalog regions the firmware keeps (PSRAM, ~120 B each = ~60 KB).
// test_apex_catalog_size proves the live catalog and a 3x bigger one fit; tools/release.sh and
// tools/publish-maps.sh refuse a catalog.txt with more regions than this.
#pragma once
namespace apex { static constexpr int kCatalogMax = 512; }
