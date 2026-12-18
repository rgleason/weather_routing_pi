# Issue 75 host regressions

Public report
https://github.com/pob220/xweather_routing_pi/issues/75

The report did not include David's original GRIB or the exported tracks.
These are reconstructions of the reported positions and departure times.
The reference passages were calculated in Weather Routing 1.52.2 on Linux
with xGRIB and Climatology. The older Auto selection skips Combination and
tries Wayfinder before Quick. The original report did not specify the full
engine selection. The fixtures record the selection used for the references.

| Passage | 1.52.2 reference | Check |
|---|---|---|
| Tel Aviv to Gibraltar | Quick2, 2,690.21 NM, 17d 00h 54m 38s | Arrive no later, pass validation and avoid self-crossings |
| St Lucia to Provincetown | Wayfinder, 1,897.52 NM, 9d 20h 09m 32s | Resume GRIB wind after departing outside the grid and arrive no later |

The elapsed limits concern sailing time. The solver may choose a different
engine or track. Atlantic land detection is off to match the reported setting.
The Atlantic test deliberately enables GRIB and geographical wind fallback.
Both bundled St Lucia examples start with GRIB off. The Mediterranean test
uses GSHHG 2.3.7 Intermediate, a 2 NM margin and no currents. This is an
engineering test with wind only. It does not establish clearance for navigation.

## Forecast archive

Keep the two GRIBs outside the plugin package. Both come from ECMWF IFS
Open Data, 18 December 2026 00 UTC, 0.25° operational forecast. The fields
are 10 m U and V wind from forecast hours 0 through 144 in three-hour steps
and 150 through 360 in six-hour steps. The Mediterranean crop spans 28–46°N,
10°W–38°E. The Atlantic crop spans 24–48°N, 80–50°W. Both use lossless
24-bit simple packing. SHA-256 digests in each JSON pin the archived bytes.
A newer forecast requires a separate baseline.

## Run on Linux

Prepare an archive directory with med.grb2, atl.grb2, a profile directory
containing the stock test user home, and an xgrib directory containing the
extracted Linux plugin prefix (lib and share). The disposable profile must
have Weather Routing installed, the bundled shoreline data and Climatology
available, and stock GRIB enabled. Use a test profile without personal data.
OpenCPN, Xvfb and dbus-run-session must be on PATH.

    cmake -S . -B build -DOCPN_BUILD_TEST=ON -DWR_ISSUE75_FIXTURES=/path/to/archive
    cmake --build build --target weather_routing_pi
    ctest --test-dir build -L issue75 --output-on-failure

Each test copies the profile and runs under a private display. Results and
logs remain in build/test/issue75. The runner checks normal host shutdown.
To test an engine separately use ci/test-issue75.py with --engine combination
or --engine quick2 and a fresh output directory. Use --check-only on a
previous output directory to verify a saved result without starting OpenCPN.

The portable tests in OriginalEngine_tests.cpp and RoutingEngineSequence_tests.cpp
use controlled weather and schematic crossings. They exercise the fallback
and route selection even when a forecast does not induce a looping solution.
