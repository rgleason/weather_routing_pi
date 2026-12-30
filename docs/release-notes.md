# Weather Routing release notes

1.53.0 adds an optional [OpenStreetMap shoreline](osm-shoreline.md) based
on haipule's contribution in [#789](https://github.com/rgleason/weather_routing_pi/pull/789).
Choose the source in Advanced. Existing passages keep their GSHHG resolution.
Each OpenStreetMap passage remembers the downloaded area it used. GSHHG Low
fills unselected blocks. Enforced chart checks take priority. A passage set
to require charts stops if those checks are unavailable. Windows x64 still
requires wxWidgets 3.4.

1.52.7 uses wxWidgets 3.4.0 for all Windows x64 packages. Use a 64-bit
OpenCPN host built with wxWidgets 3.4. Windows x86 keeps wxWidgets 3.2.
Routing behaviour is unchanged from 1.52.6.

1.52.6 fixes due-east and due-west routing steps on the equator. Saved
routes also keep fractional settings such as a 25.5-knot apparent wind
limit or a 2.5-second tacking penalty when reopened. Trip durations round
through the hour and day without displaying 60 minutes.

The separate 1.52.6 Windows x64 package supports the OpenCPN 5.15.0 preview built
with wxWidgets 3.4.0. Use manual import for this package. It shares the
same catalogue compatibility label as the earlier Windows x64 build.

1.52.5 keeps the Start and End dropdowns on Basic and Safety Margin From
Land on Advanced in view when you resize the desktop configuration window.
Long waypoint names no longer push the dropdown arrows off screen. On
narrower windows the sections stack vertically, with End below Start.
Your routing settings stay the same.

1.52.4 improves Alternative on short coastal passages where a peninsula
or island blocks the direct route. If the normal approach stalls and
the finer search fails, Alternative can use a shoreline guide to look
for a way around the obstruction. The usual sailing and safety checks
still apply. No settings changes are needed.

1.52.3 speeds up Quick on complex routes by skipping sections of the
isochrone that cannot intersect. Quick also checks for local loops and
repeated reversals on longer passages. Auto and Combination can compare
alternatives while keeping an existing validated route unless another
validated route arrives earlier.

Quick2 can use its work allowance for coastal recovery when it still
needs a finish. Chart cache indexing and compaction now run away from
the GUI thread. The example settings clarify GRIB and climatology use.

1.52.2 reduces repeated forecast requests when Wayfinder uses large GRIB
files with a limited cache. Wayfinder can keep a small area of grid cells
within the existing memory allowance and reload the full frame when needed.
Read-only forecast access remains optional.

Route diagnostics now report forecast reloads, timeouts and combined worker
wait time. Headless route exports recognise equivalent longitudes at the
date line and preserve stops at the same position at different times.

1.52.1 lets Quick compare approaches from the same isochrone after it finds
a validated finish. A more distant position can offer a faster final leg.
Quick keeps the first finish unless another route passes validation and
arrives earlier. This can also improve Quick results within Combination.
The extra checks use a portion of the work already done to set their budget
and can increase calculation time.

When Auto or Combination runs Quick's extra offshore search, it can reuse
forecast coverage checks from the same departure. It still reads the
weather for each new sample. Retained routes also reuse available gust
readings where the plotted route has the same position and time.

1.52.0 gives Quick a second search on eligible offshore passages. This also
applies to Combination, including Auto when it uses Combination. Quick
looks ahead for better winds away from the direct course. It keeps the
original validated passage unless the new one passes validation and
arrives earlier. The extra search can increase calculation time.

This applies to adaptive departure-time routing with GRIB data covering
at least 24 hours, a direct distance over 450 and up to 3,500 nautical miles,
and both endpoints below 68 degrees of latitude north or south. Your
course limits and land avoidance settings still apply. Forecast coverage
does not extend further because of the extra search.

1.51.2 speeds up the Start and End waypoint lists when OpenCPN contains
large saved routes. The lists still include standalone marks and route
points. Calculating a passage and saving it as an OpenCPN route are
separate operations. There is no need to delete saved routes to use this fix.

1.51.1 reduces memory use during chart checks and keeps the interface
responsive while validating a completed route. On chart-aware hosts, the
final check of a native route can pause between plotted points. The route
remains unavailable for output until validation finishes. If the plotted
path or chart evidence changes, validation starts again. Background chart
atlas preparation can resume after a route finishes.

1.51.0 adds **Combination** as a selectable engine and places it first in
the **Auto** and **All (slow)** engine lists. Auto accepts the first validated
route, with a bounded Combination follow-up that can replace it with an
earlier arrival after full validation. If Combination finds no validated
route, Auto continues with the enabled engines starting with Wayfinder.
All compares the routes from every checked engine. The Auto and All checkboxes
control separate engine runs. Combination keeps its own search stages and
supports **Automatic adaptive settings**. Results identify Combination when
one of its stages produces the winning route. Diagnostics name the solver
used for that stage.

1.50.10 adds **Stop selected** and **Delete selected** beside **Compute** on the
desktop. Unrelated departures continue to compute, and Stop keeps any validated
result. Cowboy is retired. Saved standalone Cowboy routes open in Auto, and
saved Auto and All selections keep their other enabled engines. Selections
containing only Cowboy use the current defaults.
Route diagnostics warn when the configured shore margin appears to close the
approach to a destination on the selected GSHHG shoreline.

1.50.8 opens the desktop Departure Time Optimisation Results when the first
candidate begins computing. The chart, route list and progress controls stay usable
while the results are open.

1.50.7 lets Automatic read-only GRIB access share larger decoded forecasts when memory
permits. If sharing falls back to the timeline service because of size, the report gives the
required memory and the available allowance. The Plugin Manager description is shorter, so
the plugin row and install dialog open promptly.

1.50.6 adds bounded Wayfinder retries for shoreline-checked harbour exits and coastal turns.
Wayfinder retries from an actual sailing state, keeps the configured shore margin, and
validates the complete track. A local harbour exception can relax only the default 120-degree
Max Diverted Course until the track rejoins its permitted sector.

1.50.5 improves Wayfinder recovery on offshore routes through narrow straits, keeps valid
waypoints when a saved position is malformed, and keeps the route configuration dialog on
screen.

1.50.4 helps Wayfinder stop revisiting stalled approaches in climatology and search for an
independent path around shoreline barriers.

1.50.3 keeps new routes on forecast wind while the GRIB wind forecast is valid unless
coverage-gap fallback is enabled in Advanced settings. Route reports distinguish climatology
in forecast gaps from climatology after the forecast ends. Route comparison shows the wind
coverage used by each validated candidate.

1.50.2 adds bounded Wayfinder recovery for difficult coastal and offshore approaches,
including windward finishes. Wayfinder keeps its independent route validation.

1.50.1 reports rejected Wayfinder arrivals and retries with more varied approaches when it
cannot validate a candidate.

1.50.0 adds opt-in read-only GRIB forecast access and an automatic or custom memory allowance
in Advanced settings. Compatible xGRIB versions can share one loaded forecast across routing
workers. The existing timeline service is used when sharing is unavailable.

1.49.0 updates Quick to recover from repeated failures while replaying an early leg and
reject local track crossings. Wayfinder uses connected-water and forecast guidance in a
time-layer search. On first use, every engine except Cowboy is enabled for Auto and All.

1.48.7 uses the 120-degree default Max Diverted Course in starter routes and for
configurations without a saved angle. Restore routing defaults displays its angle labels
consistently on Windows. Cowboy can retry a sail-only track after a failed validation at the
switch from GRIB wind to Climatology.

1.48.6 shows the live dashed search preview alongside the solid validated route while routing
methods continue. A finished search clears its dashed preview, and final results clear all
temporary tracks.

1.48.5 adds Restore routing defaults to route setup, with Basic, Advanced and Both scopes and
a preview before applying. Boats, polars, weather and safety settings are preserved.
Validated candidates remain available for comparison and export as previous calculations
until the next run.

1.48.4 improves Standard coastal routes with Automatic adaptive settings. If a validated
route doubles back, Standard replays its earlier legs and uses connected water to guide a
bounded retry. It keeps the original route unless the retry passes the same safety checks,
arrives earlier and makes fewer reversals.

1.48.3 shows the outcome of each routing engine and keeps validated candidates visible,
comparable and exportable during a calculation. Incomplete search previews show their
remaining distance.

1.48.2 adds connected-water recovery and a finer final approach when Alternative stalls near
a coastal destination. It keeps the earlier validated arrival and shows search time and
recent approach progress. It enables all nine current engines in Auto and All on first use,
remembers each list independently, and reports a potentially blocked coastal departure before
engine search and shows confirmed GRIB expiry while routing when the reader supplies the
forecast end. It enables Optimize Tacking in Quick and adds a bounded Newton search pass to
Alternative for offshore routes. Alternative re-sails suggested tracks with time-varying
weather and retains the fastest independently validated arrival.

1.47.2 places the passage duration limit inside Advanced Engine settings and reports course
limits when diagnosing a blocked coastal departure.

1.47.1 applies the passage motoring setting to Cowboy and validates sailing and motor legs
with the shared routing rules.

1.47.0 adds Cowboy as an optional contour search with explicit arrival and independent
chronological validation. Cowboy runs last when selected in Auto or All. Corridor checks
weather-guided approaches on long passages and keeps the fastest validated arrival.

1.46.2 restores a usable height when opening a collapsed Weather Routing Table.

1.46.1 makes the passage duration limit optional and reports if the search reaches it.

1.46.0 adds connected-water departure guidance and validated coastal recovery to
Professional, Quick2 and Atlas for departure-time routing. The original methods are available
individually as Professional_old, Quick2_old and Atlas_old. Saved settings and Auto and All
selections use the updated methods.

1.45.2 gives Corridor more time to retry blocked offshore arrivals within its existing search
and safety limits.

1.45.1 adds a bounded Corridor retry for approaches blocked by land. The retry uses a reverse
shoreline map to guide the approach and validates the resulting route forward.

1.45.0 adds Corridor as an optional routing method with bounded coastal recovery and offshore
weather refinement. Fresh profiles enable Meridian and the six established methods in Auto
and All, with Corridor available to select.

1.44.3 fixes optional High and Full shoreline downloads on a fresh profile and explains
forecast-wind coverage failures using confirmed end times when available.

1.44.2 restores Cumulative Map and Cumulative - Calms through the legacy isochrone engine.

1.44.1 checks weather throughout tack, gybe, sail-change and propulsion-change time penalties
during final validation and includes that time in weather-source and wave-coverage totals.
Validation remains bounded by its sample allowance.

1.44.0 adds the opt-in Meridian planner, a separate bounded lazy best-first search with
hierarchical coastline guidance, a full-circle heading fan, fine coastal steps and reserved
refinement. It leaves the six existing solver implementations and default selections
unchanged. All routing methods now apply the complete requested GSHHG shore buffer, retaining
bounded endpoint access. Copy diagnostic report refreshes live progress and records
configured versus effective nominal steps. Forecast preflight improvements are retained;
production decoding is supplied by GRIB or xGRIB. Weather Routing 1.42.0 reduces repeated
memory allocations during weather and land checks. Endpoint preflight checks every routing
mode before search and preserves coastal leeway for water endpoints inside the shore margin.
It shows the installed open-water starting layer and its coverage. It includes bounded
parallel search evaluations, concurrent shoreline queries, shared weather preparation and
optional isolated chart-tile helpers with detailed final validation. It offers opt-in
parallel routing methods, faster chart preparation and shared forecast lookahead. Historical
cyclone reports run only on request, with background processing, cancellation and cached
results. Corrected Climatology 2.0.3 is required for historical-track assessment and cyclone
avoidance. Weather requests wake the service promptly. Routing reports preserve method
timings, known work counters and sampled progress on cancellation. Optional automatic
adaptive settings choose nominal numerical inputs on calculation-local copies and retain
manual values. Route details retain setup errors, coverage warnings, actual fallback use and
every engine attempt. Copy a diagnostic report for support without finding logs. Successful
routes identify climatology, assumed zero current, missing or estimated waves, endpoint
clearance and anchoring assumptions. The boat editor keeps the polar list and its add, edit,
remove and reorder controls visible. A separate Wind range page applies low- and high-wind
handling to the selected polar, preserving multiple-polars boats, crossover selection and
saved XML settings. Desktop tabs and the Android touch page selector provide the same
settings. Failed All searches can retain bounded independently replayed prefixes for
inspection. Partial results show their actual endpoint and remaining straight-line distance;
they do not imply destination arrival or enable completed-passage exports. Live chart
progress shows bounded search fronts and a provisional explored path while visible routes are
calculating. Previews are labelled as unvalidated and do not change route acceptance.
Motoring follows the configured STW threshold: when the best usable sailing performance is
below it, motor-only routing can use headings outside sailing-angle limits, including
directly into wind. Sailing, motor-sailing and stronger-wind motoring retain those limits;
other safety checks still apply. Consistent route visibility: the eye hides all route
overlays even when selected, and hidden computations stay hidden at completion. Clear
computed results releases courses, contours and result data while preserving route settings
for recomputation. Departure optimisation can show only the selected departure, all
departures or a manually chosen subset, with matching chart and eye state and no
recomputation. Improved optional chart-awareness performance with a compatible enhanced host;
stock OpenCPN retains ordinary weather routing and GSHHG land avoidance. Check existing
OpenCPN routes for charted land, drying areas, hazards, clearance and optional minimum depth
without altering their waypoints. A per-leg report and chart markers distinguish hazards from
unavailable coverage or depth; cancellation produces a partial report and route or chart
changes invalidate results. Chart checks require a compatible host. Basic routing offers Auto
and All (slow), with individual engines and independent Auto/All membership in Advanced. The
Atlas engine adds continuous physical connection solving, adaptive spatial decisions and
time-dependent weather guidance with independent route validation. The order is Quick,
Quick2, Wayfinder, Corridor, Meridian, Atlas, Standard, Alternative, Professional and Cowboy,
skipping unchecked engines. When enabled and applicable, Quick3 recovery follows the selected
Quick or Quick2 searches. Explicit saved engine memberships are preserved. Serial Auto stops
at the first validated route. Parallel Auto can overlap Quick and Quick2 and retain a better
route delivered within ten seconds. All compares every selected method. Quick2 is an
independent bounded CPU frontier search using the shared motion kernel, original safety
providers and authoritative replay; no GPU is required. A bounded extra-search allowance is
shared across retained candidates. Optional fastest/comfort alternatives also work with
individual engines and Auto, with saved percentage and seconds limits. A retained-route
comparison table and slider balance passage time against discomfort exposure while preserving
the worst known leg. Wind-only ranking is enabled by default and remembered. Extra comfort
limits never reduce the ordinary engines' budgets; All initially selects the earliest
validated arrival. Quick uses hardened contour routing with independent chronological
validation. Standard provides bounded adaptive search; Professional preserves validated
incumbents, uses unrestricted and focused native recovery as appropriate, and enforces the
requested arrival horizon. All support plugin-managed GSHHG shorelines; optional chart-backed
safety requires a compatible host.
