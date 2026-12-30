// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace weather_routing {
// These feature releases retain the 1.24 boats, polars and examples. Do not
// offer to overwrite personal data merely because the plugin version changed.
inline bool CanSkipBundledDataUpdate(int installed, int major, int minor) {
  // 1.35 changes toolkit compatibility only; its bundled data is identical
  // to 1.34. Keep older installations on the ordinary data-upgrade path.
  if (installed == 134 && major == 1 && minor == 35) return true;
  // 1.37 changes computation/reporting only; retain 1.36 user data.
  if (installed == 136 && major == 1 && minor == 37) return true;
  // The routing performance releases keep the previous bundled data.
  if (major == 1 && minor == 38) return installed == 136 || installed == 137;
  if (major == 2 && minor == 5) return installed == 203 || installed == 204;
  if (major == 1 && minor == 39) return installed == 138;
  if (major == 2 && minor == 6) return installed == 205;
  if (major == 1 && minor == 40) return installed == 139;
  if (major == 2 && minor == 7) return installed == 206;
  if (major == 1 && minor == 41) return installed >= 138 && installed <= 140;
  if (major == 2 && minor == 8) return installed >= 205 && installed <= 207;
  // Query-copy and endpoint-preflight changes retain the preceding data.
  if (major == 1 && minor == 42) return installed >= 138 && installed <= 141;
  if (major == 2 && minor == 9) return installed >= 205 && installed <= 208;
  // The GRIB reader and diagnostic releases retain existing bundled data.
  if (major == 1 && minor == 43) return installed >= 138 && installed <= 142;
  if (major == 2 && minor == 10) return installed >= 205 && installed <= 209;
  // The additional experimental method does not replace boats or polars.
  if (major == 1 && minor == 44) return installed >= 138 && installed <= 143;
  if (major == 2 && minor == 11) return installed >= 205 && installed <= 210;
  // Corridor extends routing choices while retaining installed data.
  if (major == 1 && minor == 45) return installed >= 138 && installed <= 144;
  if (major == 2 && minor == 12) return installed >= 205 && installed <= 211;
  // Coastal engine recovery ships the same boats, polars and examples.
  if (major == 1 && minor == 46) return installed >= 138 && installed <= 145;
  if (major == 1 && minor == 48) return installed == 147;
  if (major == 1 && minor == 49) return installed == 148;
  if (major == 1 && minor == 50) return installed == 149;
  if (major == 1 && minor == 51) return installed == 150;
  if (major == 1 && minor == 52) return installed == 150 || installed == 151;
  // Regional shoreline downloads leave the bundled boats, polars and examples unchanged.
  if (major == 1 && minor == 53) return installed >= 150 && installed <= 152;
  return installed >= 124 && installed <= 132 && major == 1 &&
         minor >= 25 && minor <= 33;
}
}  // namespace weather_routing
