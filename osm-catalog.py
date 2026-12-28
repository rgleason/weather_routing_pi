# SPDX-License-Identifier: GPL-3.0-or-later
"""Regenerate the Weather Routing tile index from the pinned OSM catalog."""

import argparse
import hashlib
import json
from pathlib import Path

CATALOG_SHA256 = "4dc6b59ce898188a9f1823f2254e87f13fa3b62e47c270376971b40f1e5fd3b3"


def generate(source):
    raw = source.read_bytes()
    if hashlib.sha256(raw).hexdigest() != CATALOG_SHA256:
        raise ValueError("Expected the 2026.12 OSM shoreline catalog")
    tiles = json.loads(raw)["tiles"]
    if len(tiles) != 648:
        raise ValueError("Expected 36 longitude bands and 18 latitude bands")
    rows = [
        "// Generated from haipule/osm-shoreline-data 2026.12, ODbL 1.0, © OpenStreetMap contributors"
    ]
    for index, tile in enumerate(tiles):
        west, south = divmod(index, 18)
        if (tile["west"], tile["south"]) != (west * 10 - 180, south * 10 - 90):
            raise ValueError(f"Incorrect tile order at index {index}")
        if tile.get("water"):
            if "file" in tile or tile["vertices"] != 0:
                raise ValueError(f"Invalid water block at index {index}")
            size, expanded, digest = 0, 0, ""
        else:
            size, expanded, digest = tile["bytes"], tile["raw_bytes"], tile["sha256"]
            if size <= 0 or expanded < 8 or len(digest) != 64:
                raise ValueError(f"Incomplete tile metadata at index {index}")
        rows.append('{"%s",%s,%s,"%s"},' % (tile["id"], size, expanded, digest))
    return ("\n".join(rows) + "\n").encode("utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("catalog", type=Path)
    args = parser.parse_args()
    output = Path(__file__).resolve().parent / "include" / "OsmCatalog.inc"
    output.write_bytes(generate(args.catalog))
