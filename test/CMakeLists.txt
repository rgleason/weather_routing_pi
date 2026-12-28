cmake_minimum_required(VERSION 3.14)

project(weather_routing_pi_tests)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(WEATHER_ROUTING_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/..")
set(WEATHER_ROUTING_ENGINE_DIR
    "${WEATHER_ROUTING_SOURCE_DIR}/vendor/weather-routing-engine")
message(STATUS "Building weather routing plugin tests")

enable_testing ()

message(STATUS "Downloading and building gtest from source (if required)")
# As per https://google.github.io/googletest/quickstart-cmake.html
include(FetchContent)
find_package(GTest 1.16 QUIET)
if(NOT GTest_FOUND)
    # Tests and the plugin share one Windows build tree.  Do not let
    # GoogleTest's default install rules contaminate the plugin package.
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.16.0 # Released 2025-02-07
        GIT_SHALLOW TRUE
    )
    # For Windows: Prevent overriding the parent project's compiler/linker
    # settings.
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
endif()

# Find required packages
find_package(wxWidgets COMPONENTS 
core 
base 
net
xml
html
adv
aui
REQUIRED)
include(${wxWidgets_USE_FILE})

set(TEST_SRC
    AdaptiveController_tests.cpp
    MeridianEngine_tests.cpp
    CorridorEngine_tests.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/engine/corridor/Engine.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/engine/meridian/Engine.cpp
    AdaptiveHeaders_compile.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/engine/adaptive/Quick2.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/engine/adaptive/StandardRecovery.cpp
    PlottedRouteValidation_tests.cpp
    RouteWaypointValidation_tests.cpp
    WaypointChoices_tests.cpp
    RoutingEndpointPreflight_tests.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/RouteWaypointValidation.cpp
    RouteDiagnostics_tests.cpp
    ManeuverValidation_tests.cpp
    ValidatedRouteReporting_tests.cpp
    ForecastTimeBucket_tests.cpp
    QuickCompletion_tests.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/QuickCompletion.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/RouteDiagnostics.cpp
    ShorelineDataset_tests.cpp
    OsmTiles_tests.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/ShorelineDataset.cpp
    RoutingProgressState_tests.cpp
    ProcessAddressSpace_tests.cpp
    AppendOnlyCache_tests.cpp
    ChartSafetyCache_tests.cpp
    ChartSafetyHost_tests.cpp
    OffshoreHazards_tests.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/OffshoreHazards.cpp
    RouteSafetyCheck_tests.cpp
    ChartSafetyAtlas_tests.cpp
    ChartHazardEvaluator_tests.cpp
    ChartSafetyPolicy_tests.cpp
    ChartSafetyDefaults_tests.cpp
    HeadlessRouteMonitor_tests.cpp
    KeyedRequestCache_tests.cpp
    GribTimelineFrameCache_tests.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/GribTimelineFrameCache.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/GribRecord.cpp
    GribTimelineCachePolicy_tests.cpp
    DeviceMemoryPolicy_tests.cpp
    OceanPrewarmPolicy_tests.cpp
    ReachabilityPrewarmPolicy_tests.cpp
    RouteDisplayPolicy_tests.cpp
    Polar_tests.cpp
    BoatXML_tests.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/Boat.cpp
    PolarRoutingPolicy_tests.cpp
    LowWindMotor_tests.cpp
    PolygonRegion_tests.cpp
    Utilities_tests.cpp
    georef_tests.cpp
    MultiLegRouteOutput_tests.cpp
    RouteSimplifier_tests.cpp
    DirectLegCourseSolver_tests.cpp
    StabilityCorridor_tests.cpp
    StabilityCorridorLifecycle_tests.cpp
    RoutingEngineSettings_tests.cpp
    RoutingEngineSequence_tests.cpp
    Quick2Engine_tests.cpp
    AtlasEngine_tests.cpp
    RouteComfort_tests.cpp
    PartialRoutes_tests.cpp
    RoutingScenarioJson_tests.cpp
    DepartureScheduler_tests.cpp
    RoutingQualityPolicy_tests.cpp
    RoutingResourcePolicy_tests.cpp
    CalculationHelperPolicy_tests.cpp
    RoutingFootprint_tests.cpp
    CycloneAssessment_tests.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/CycloneAssessment.cpp
    ClimatologyThreadGuard_tests.cpp
    ClimatologyCompatibility_tests.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/ClimatologyCompatibility.cpp
    ConstraintTime_tests.cpp
    SunCalculator_tests.cpp
    TimeZoneDisplay_tests.cpp
    GpxRouteTime_tests.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/navobj_util.cpp
    NearbyWaveHeight_tests.cpp
    RouteGust_tests.cpp
    RoutingStepExecutor_tests.cpp
    ModernNativeEngine_tests.cpp
    ProfessionalSearchPolicy_tests.cpp
    OriginalEngine_tests.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/vendor/quick2-routing-engine/src/Engine.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/vendor/atlas-routing-engine/src/Engine.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/vendor/original-routing-engine/src/Engine.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/vendor/original-routing-engine/src/Contour.cpp
    ArrivalPlanner_tests.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/AppendOnlyCache.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/ChartSafetyCache.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/SystemMemory.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/ChartSafetyHost.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/RouteSafetyCheck.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/ChartSafetyAtlas.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/ChartHazardEvaluator.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/georef.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/cutil.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/OceanPrewarmPolicy.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/ReachabilityPrewarmPolicy.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/Utilities.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/PolygonRegion.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/MultiLegRouteOutput.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/Polar.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/RouteSimplifier.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/engine/StabilityCorridorCalculator.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/StabilityCorridorLifecycle.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/headless/RoutingScenarioJson.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/ClimatologyThreadGuard.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/SunCalculator.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/TimeZoneDisplay.cpp
    ${WEATHER_ROUTING_ENGINE_DIR}/src/Geometry.cpp
    ${WEATHER_ROUTING_ENGINE_DIR}/src/Providers.cpp
    ${WEATHER_ROUTING_ENGINE_DIR}/src/Polar.cpp
    ${WEATHER_ROUTING_ENGINE_DIR}/src/EnvironmentResolver.cpp
    ${WEATHER_ROUTING_ENGINE_DIR}/src/ArrivalPlanner.cpp
    ${WEATHER_ROUTING_ENGINE_DIR}/src/Engine.cpp
    ${WEATHER_ROUTING_ENGINE_DIR}/src/QuickEngine.cpp
    ${WEATHER_ROUTING_ENGINE_DIR}/src/AlternativeEngine.cpp
    ${WEATHER_ROUTING_ENGINE_DIR}/src/Validator.cpp
    ${WEATHER_ROUTING_ENGINE_DIR}/src/Ensemble.cpp
    ${WEATHER_ROUTING_SOURCE_DIR}/src/zuFile.cpp
   )

   add_executable(weather_routing_pi_tests ${TEST_SRC})
   target_compile_definitions(weather_routing_pi_tests PRIVATE
       WR_TEST_SHORELINE_DATA="${WEATHER_ROUTING_SOURCE_DIR}/data/shoreline")

   set(WEATHER_ROUTING_TEST_SANITIZER "" CACHE STRING
       "Optional sanitizer for Weather Routing tests: address, thread, or undefined")
   set_property(CACHE WEATHER_ROUTING_TEST_SANITIZER PROPERTY STRINGS
                "" address thread undefined)
   if (WEATHER_ROUTING_TEST_SANITIZER)
       target_compile_options(weather_routing_pi_tests PRIVATE
           -fno-omit-frame-pointer
           -fsanitize=${WEATHER_ROUTING_TEST_SANITIZER})
       target_link_options(weather_routing_pi_tests PRIVATE
           -fno-omit-frame-pointer
           -fsanitize=${WEATHER_ROUTING_TEST_SANITIZER})
   endif()

   # Uncomment include directories as needed - @todo tests should inherit this from main plugin
   target_include_directories(weather_routing_pi_tests
       PRIVATE
            ${WEATHER_ROUTING_SOURCE_DIR}/src
            ${WEATHER_ROUTING_SOURCE_DIR}/include
            ${WEATHER_ROUTING_SOURCE_DIR}/vendor/quick2-routing-engine/include
            ${WEATHER_ROUTING_SOURCE_DIR}/vendor/atlas-routing-engine/include
            ${WEATHER_ROUTING_ENGINE_DIR}/include
            ${WEATHER_ROUTING_ENGINE_DIR}/src
            ${CMAKE_SOURCE_DIR}/include
   #         ${WEATHER_ROUTING_SOURCE_DIR}/opencpn-libs/api-18/include
            ${WEATHER_ROUTING_SOURCE_DIR}/opencpn-libs/libtess2/include
            ${WEATHER_ROUTING_SOURCE_DIR}/opencpn-libs/tinyxml/include
            ${WEATHER_ROUTING_SOURCE_DIR}/opencpn-libs/odapi
            ${WEATHER_ROUTING_SOURCE_DIR}/opencpn-libs/jsonlib/include
            ${WEATHER_ROUTING_SOURCE_DIR}/opencpn-libs/plugin_dc/dc_utils/include
   #         ${WEATHER_ROUTING_SOURCE_DIR}/opencpn-libs/plugin_dc/dc_utils/include
   #         ${WEATHER_ROUTING_SOURCE_DIR}/opencpn-libs/jsonlib/include
   #         ${WEATHER_ROUTING_SOURCE_DIR}/opencpn-libs/odapi
   #         ${WEATHER_ROUTING_SOURCE_DIR}/opencpn-libs/pugixml
            ${GTEST_INCLUDE_DIRS}
            ${wxWidgets_INCLUDE_DIRS}
    )

   # Uncomment required libraries as needed - @todo tests should inherit this from main plugin
   target_link_libraries(weather_routing_pi_tests
       PRIVATE
           GTest::gtest_main
           ${wxWidgets_LIBRARIES}
           ocpn::api
           ocpn::libtess2
           ocpn::tinyxml
           ocpn::pugixml
           # ocpn::dc-utils
           # ocpn::jsonlib
           # ocpn::api_wx32
           # ocpn::iso8211
           # ocpn::json-schema-validator
           # ocpn::wxsvg
           ocpn::bzip2
           ocpn::zlib
           ocpn::jsonlib
   )

   if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 4)
       # zlib1.lib is an import library. Keep its matching x86 DLL beside the
       # x86 test executable so GoogleTest discovery cannot select an
       # unrelated zlib1.dll from the executor PATH.
       add_custom_command(TARGET weather_routing_pi_tests POST_BUILD
           COMMAND ${CMAKE_COMMAND} -E copy_if_different
               "${WEATHER_ROUTING_SOURCE_DIR}/opencpn-libs/zlib/win/zlib1.dll"
               "$<TARGET_FILE_DIR:weather_routing_pi_tests>"
       )
   endif()

   if(MSVC)
       # Boat XML tests use the production Boat.cpp and plugin header. The
       # latter includes pidc.h, which needs the bundled GL extension headers
       # on Windows just as the plugin target does.
       target_link_libraries(weather_routing_pi_tests PRIVATE windows::headers)
   endif()

   if(WIN32)
       # These tests provide their own StandardPath and run without a host.
       # ocpn_plugin.h otherwise marks its API classes/functions dllexport,
       # forcing an opencpn.exe runtime dependency into the test executable.
       target_compile_definitions(weather_routing_pi_tests PRIVATE DECL_EXP=)
       # GoogleTest DLLs are built for the selected architecture. Both Win32
       # and x64 discovery need them beside the test executable.
       add_custom_command(TARGET weather_routing_pi_tests POST_BUILD
           COMMAND ${CMAKE_COMMAND} -E copy_if_different
               "$<TARGET_FILE:GTest::gtest>"
               "$<TARGET_FILE:GTest::gtest_main>"
               "$<TARGET_FILE_DIR:weather_routing_pi_tests>"
       )
   endif()

   # Workaround as per https://discourse.cmake.org/t/how-to-get-an-lc-rpath-and-rpath-prefix-on-a-dylib-on-macos/5540/5
   # TODO: Quinton: Make this robust on non-Mac platforms.
   set_target_properties(weather_routing_pi_tests PROPERTIES
       # The test executable lives three directories below the host build
       # library directory.  Use an origin-relative build rpath so CTest and
       # gtest discovery work without a caller-specific LD_LIBRARY_PATH.
       BUILD_WITH_INSTALL_RPATH FALSE
       SKIP_BUILD_RPATH FALSE
       BUILD_RPATH "${CMAKE_BINARY_DIR}/lib"
       INSTALL_RPATH "../lib"
       )

# gtest_discover_tests below registers every case with CTest.  Do not also
# register the executable as one aggregate test: that reruns the complete
# suite, and the duplicate process can exceed CTest's default timeout on the
# supported 32-bit Windows executor even though every discovered case passes.
add_test(
    NAME weather_routing_time_zone_lifecycle_contract
    COMMAND ${CMAKE_COMMAND}
        -DCONFIGURATION_SOURCE=${WEATHER_ROUTING_SOURCE_DIR}/src/ConfigurationDialog.cpp
        -DROUTING_SOURCE=${WEATHER_ROUTING_SOURCE_DIR}/src/WeatherRouting.cpp
        -P ${CMAKE_CURRENT_LIST_DIR}/ConfigurationTimeZoneLifecycleContract.cmake
)
add_test(
    NAME weather_routing_headless_route_lifecycle_contract
    COMMAND ${CMAKE_COMMAND}
        -DROUTING_SOURCE=${WEATHER_ROUTING_SOURCE_DIR}/src/WeatherRouting.cpp
        -P ${CMAKE_CURRENT_LIST_DIR}/HeadlessRouteLifecycleContract.cmake
)
add_test(
    NAME weather_routing_table_lifecycle_contract
    COMMAND ${CMAKE_COMMAND}
        -DROUTING_SOURCE=${WEATHER_ROUTING_SOURCE_DIR}/src/WeatherRouting.cpp
        -DTABLE_SOURCE=${WEATHER_ROUTING_SOURCE_DIR}/src/RoutingTablePanel.cpp
        -DTABLE_HEADER=${WEATHER_ROUTING_SOURCE_DIR}/include/RoutingTablePanel.h
        -P ${CMAKE_CURRENT_LIST_DIR}/RoutingTableLifecycleContract.cmake
)
add_test(
    NAME weather_routing_msvc_cplusplus_contract
    COMMAND ${CMAKE_COMMAND}
        -DROOT_CMAKE=${WEATHER_ROUTING_SOURCE_DIR}/CMakeLists.txt
        -P ${CMAKE_CURRENT_LIST_DIR}/MsvcCplusplusContract.cmake
)

target_compile_definitions(weather_routing_pi_tests
    PUBLIC
        USE_MOCK_DEFS CMAKE_BINARY_DIR="${CMAKE_BINARY_DIR}"
        TESTDATADIR="${CMAKE_CURRENT_LIST_DIR}/testdata"
        WEATHER_ROUTING_SOURCE_DIR="${WEATHER_ROUTING_SOURCE_DIR}"
)

include(GoogleTest)
gtest_discover_tests(weather_routing_pi_tests DISCOVERY_MODE PRE_TEST)

add_executable(partial_routes_qt_macro_tests
    PartialRoutesQtMacro_tests.cpp
    ${WEATHER_ROUTING_ENGINE_DIR}/src/Geometry.cpp)
target_include_directories(partial_routes_qt_macro_tests PRIVATE
    ${WEATHER_ROUTING_ENGINE_DIR}/include)
target_link_libraries(partial_routes_qt_macro_tests PRIVATE GTest::gtest_main)
# This executable needs the same test-only runtime lookup as the main suite;
# the plugin's installation RPATH intentionally does not locate GoogleTest.
set_target_properties(partial_routes_qt_macro_tests PROPERTIES
    BUILD_WITH_INSTALL_RPATH FALSE
    SKIP_BUILD_RPATH FALSE
    BUILD_RPATH "${CMAKE_BINARY_DIR}/lib"
    INSTALL_RPATH "../lib")
if(WIN32)
    add_custom_command(TARGET partial_routes_qt_macro_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:GTest::gtest>"
            "$<TARGET_FILE:GTest::gtest_main>"
            "$<TARGET_FILE_DIR:partial_routes_qt_macro_tests>")
endif()
gtest_discover_tests(partial_routes_qt_macro_tests DISCOVERY_MODE PRE_TEST)

# Exercise the actual drawing dependency with no OpenGL context. Windows uses
# the stock-host software-rendering qualification; its GL import ABI is separate.
if(UNIX AND NOT QT_ANDROID AND NOT ANDROID)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_executable(software_drawing_context_probe SoftwareDrawingContext_probe.cpp)
  target_link_libraries(software_drawing_context_probe PRIVATE
      ocpn::plugin-dc ocpn::api ${wxWidgets_LIBRARIES})
  add_test(NAME weather_routing_software_drawing_context
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/run_software_drawing_probe.py
          $<TARGET_FILE:software_drawing_context_probe>)
  set_tests_properties(weather_routing_software_drawing_context PROPERTIES TIMEOUT 30)
endif()

# Archived forecasts and the installed Climatology provider are Linux host
# fixtures, separate from the portable solver tests and the plugin package.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT QT_ANDROID AND NOT ANDROID)
  set(WR_ISSUE75_FIXTURES "" CACHE PATH "Issue 75 host regression fixture directory")
  if(WR_ISSUE75_FIXTURES)
    foreach(passage tel-aviv-gibraltar st-lucia-provincetown)
      add_test(NAME host.issue75.${passage}
          COMMAND ${Python3_EXECUTABLE}
              ${CMAKE_CURRENT_LIST_DIR}/../ci/test-issue75.py
              ${CMAKE_CURRENT_BINARY_DIR}/issue75 --case ${passage}
              --forecasts ${WR_ISSUE75_FIXTURES}
              --profile ${WR_ISSUE75_FIXTURES}/profile
              --xgrib ${WR_ISSUE75_FIXTURES}/xgrib
              --plugin $<TARGET_FILE:weather_routing_pi> --unique)
      set_tests_properties(host.issue75.${passage} PROPERTIES RUN_SERIAL TRUE LABELS "host;issue75")
    endforeach()
  endif()
endif()
