# Downloadable OSM shorelines for Weather Routing

In 1.53.0, turn on **Detect Land** and choose **Land check source** in
**Advanced**. All routing methods for a passage use its saved selection.

| Selection | Behaviour |
| --- | --- |
| GSHHG | Uses the saved GSHHG resolution. All five choices remain available. Older passages retain their original meaning, including Low. |
| OpenStreetMap | Uses experimental land polygons from the selected 2026.12 blocks and GSHHG Low in every unselected block. The GSHHG resolution setting is preserved. |
| Require OpenCPN charts | Requires Detect Land and enforced checks on a compatible host. Computation stops if these prerequisites are missing. |

With both **Check loaded charts** and **Require chart/depth checks for routing**
enabled, charts take priority for every passage. The resolution control then
sets the GSHHG scout used in the preliminary search. A saved OSM area cannot
override a chart rejection or fill a gap in chart coverage. Selecting a
source never changes global chart settings.

Use **View → Show selected passage shoreline** to see the shoreline snapshot
or scout. The OpenCPN background map is independent. Check the route diagnostics
for the data version, digest, extent and any gaps. When sharing a passage,
use 1.53.0 or newer. Older plugins ignore the new source and chart requirement.

Downloads are opt-in. No OSM polygons ship in the package. Build with
`-DWR_OSM_SHORELINE=OFF` to omit the downloader and OSM reader. Such a build
will report an error if a calculation needs an OSM area.

## Choose a sailing area

1. Open **Shoreline data** in Weather Routing and choose **Download OSM area...**.
2. Enter whole degrees. Use negative values for west and south. West must be less than east and south less than north.
3. Choose **Replace area** to start a new selection, **Extend downloaded area** to add blocks to the current selection, or **World** for global coverage.
4. Review the rounded boundaries, missing files and download size. Confirm to fetch the missing blocks and build a local shoreline file.
5. Check the boundaries and any gaps in **Shoreline data**. Choose **Verify OSM area** to check the file. Click **OK** to save. **Cancel** retains the previous selection. Files already downloaded may remain in the cache.
6. In Advanced, select **OpenStreetMap** with the displayed file identifier. Recalculate the passage. Downloading alone leaves passages unchanged.

The first eight characters of the assembled file's SHA-256 identify the area
in the list. Each passage stores the full digest and block selection. After
you replace or extend an area, existing passages show **Saved OSM** and keep
using their earlier file. To update a passage, choose the current OpenStreetMap
entry. If a saved file is missing or damaged, restore the matching file, rebuild
the same blocks from the cache, or explicitly select another source. Move a
damaged file aside before rebuilding. Close active calculations first.

![Area selection dialog with signed coordinates](images/osm-area.png)

For example, west −90, south 8, east −58 and north 28 select twelve 10° blocks from 90° W to 50° W and 0° to 30° N. Increasing north to 40 selects sixteen blocks. The 2026.12 catalog requires thirteen files for that rectangle. Three blocks contain only water. A complete cache needs no network access to rebuild the region.

The dialog shows the outer limits of the selected blocks. Two separate rectangles may leave gaps. These use GSHHG Low. To cross the antimeridian, first select a rectangle ending at 180° E, then extend with one starting at 180° W. The outer limits can then span all longitudes.

![Confirmation for two separated blocks and fourteen gaps](images/osm-gaps.png)

## Verification and recovery

The 2026.12 catalog identifies 648 blocks, 472 with files and 176 marked as water. Only catalog entries explicitly marked as water need no file. The plugin checks each compressed file against the expected size and SHA-256. A missing or corrupt land block must be downloaded successfully before a new selection can be built. An interrupted assembly leaves the active selection unchanged.

The cache and assembled files live in `weather_routing/shoreline/2.3.7/osm-2026.12` under the plugin's user data directory. Each assembled file is named after its SHA-256. Replacing an area can retain previous files and requires room for a new file. The full world needs about 566 MB of compressed tiles and a 1.28 GB assembled file, plus working space. The dialog reports transfer size only.

To return to GSHHG, select **GSHHG** in Advanced. Back up the directory before
removing files. Older passages can still reference any of these files.

## Headless scenarios

The optional `route.shorelineSource` accepts `gshhg`, `charts` or `osm`.
For OSM, also set `route.osmGeneration202612` to the saved XML
`OsmGeneration202612` value and provide the matching file. Use the existing
`safety.mode` of `gshhs` for ordinary land checks, or `chart` with
`enforce` enabled for chart checks. A legacy `shorelineResolution` without
a source selects GSHHG. The separate `chartShorelineResolution` sets scout detail.

## Interpreting land checks

A point in water can still be within the configured shore margin. For the regression example at Saint-Pierre (14.751449, −61.183588) and Roseau (15.290733, −61.400248), both points are in water with the 2026.12 OSM data, and both trigger a 1 NM proximity warning. This result is specific to these coordinates and the data snapshot.

A shoreline can omit islands or have errors, especially at transitions between datasets. A successful land check does not establish depth, clearance, or safe navigation. Check the passage against current official nautical charts, local notices and other relevant information.

## Data and reproducibility

OSM data © [OpenStreetMap contributors](https://www.openstreetmap.org/copyright), available under the [Open Database License 1.0](https://opendatacommons.org/licenses/odbl/1-0/). The [2026.12 release](https://github.com/haipule/osm-shoreline-data/releases/tag/2026.12) supplies the catalog and tile files. See the [converter](https://github.com/haipule/osm-shoreline-converter) for the conversion workflow and the [GSHHG data notes](../data/shoreline/README.md) for the fallback dataset. Preserve source notices when sharing data.

From the repository root, run `python osm-catalog.py path/to/catalog.json` with that release's catalog to regenerate `include/OsmCatalog.inc`. The generator checks the pinned digest and coordinate order. Updating to a new snapshot requires reviewing the source, catalog digest, download URL, cache and configuration keys, expected world hash and regression fixtures together.

Build with `-DOCPN_BUILD_TEST=ON` and run the test executable with `--gtest_filter=OsmSelection.*:OsmCache.*`. Set `WR_TEST_OSM_CACHE` to the 2026.12 cache directory containing the thirteen example files to include the offline Caribbean regression. Without it that test is skipped. No test downloads data.
