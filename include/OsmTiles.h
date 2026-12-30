// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "ShorelineDataset.h"
#include "ShorelineSpec.h"
#include <zlib.h>
#include <bitset>
#include <functional>
#include <iterator>
#include <string>
#include <vector>
#include <cstring>
#include <fstream>
#include <utility>
#include <algorithm>
namespace weather_routing::osm {
namespace fs = std::filesystem;
struct Tile {
  const char* id;
  unsigned bytes, raw;
  const char* hash;
};
inline constexpr Tile tiles[] = {
#include "OsmCatalog.inc"
};
static_assert(std::size(tiles) == 648);
using Area = std::bitset<648>;
inline void check(bool ok, const char* why) {
  if (!ok) throw std::runtime_error(why);
}
inline std::shared_ptr<ShorelineDataset> openVerified(
    const fs::path& path, const std::string& hash, std::size_t budget) {
  check(fs::is_regular_file(path) && ShorelineSha256(path) == hash,
        "Saved OSM file missing or damaged. Restore the area or explicitly select a different source.");
  return std::make_shared<ShorelineDataset>(path, budget);
}
// Longitude-major, starting at 180 W, 90 S. East and north edges are exclusive.
// A dateline crossing can be built by extending with a second rectangle.
inline Area selectArea(int w, int s, int e, int n) {
  check(w >= -180 && e <= 180 && w < e && s >= -90 && n <= 90 && s < n,
        "Check west, south, east and north limits.");
  Area area;
  for (int x = (w + 180) / 10; x <= (e + 179) / 10; x++)
    for (int y = (s + 90) / 10; y <= (n + 89) / 10; y++) area.set(18 * x + y);
  return area;
}
inline fs::path file(const fs::path& dir, const Tile& t) {
  return dir / (std::string(t.id) + ".dat.gz");
}
inline bool valid(const fs::path& p, const Tile& t) {
  return fs::is_regular_file(p) && fs::file_size(p) == t.bytes &&
         ShorelineSha256(p) == t.hash;
}
using Buffer = std::vector<unsigned char>;
inline Buffer readFile(const fs::path& p) {
  Buffer b(static_cast<size_t>(fs::file_size(p)));
  std::ifstream in(p, std::ios::binary);
  check(bool(in.read(reinterpret_cast<char*>(b.data()), b.size())),
        "Cannot read file.");
  return b;
}
inline unsigned word(const unsigned char* p) {
  unsigned v;
  std::memcpy(&v, p, 4);
  return v;
}
inline Buffer unpack(const fs::path& path, const Tile& t, int x, int y) {
  check(valid(path, t), "OSM tile checksum mismatch.");
  auto b = readFile(path);
  Buffer result(t.raw);
  z_stream z{};
  check(inflateInit2(&z, 31) == Z_OK, "Cannot start gzip reader.");
  z.next_in = b.data();
  z.avail_in = t.bytes;
  z.next_out = result.data();
  z.avail_out = t.raw;
  int rc = inflate(&z, Z_FINISH);
  inflateEnd(&z);
  check(rc == Z_STREAM_END && z.total_out == t.raw && z.total_in == t.bytes,
        "Invalid OSM gzip.");
  short xy[2] = {short(x), short(y)};
  check(!std::memcmp(result.data(), "OSM1", 4) &&
            !std::memcmp(result.data() + 4, xy, 4),
        "Unexpected OSM tile coordinates.");
  return result;
}
struct Temp {
  fs::path path;
  ~Temp() {
    std::error_code ec;
    fs::remove(path, ec);
  }
};
using Progress = std::function<void(int, const std::string&)>;
using Fetch = std::function<void(const std::string&, const fs::path&)>;
inline void obtain(const fs::path& cache, const Area& area, const Fetch& fetch,
                   const Progress& tick) {
  fs::create_directories(cache);
  for (unsigned i = 0; i < 648; i++)
    if (area[i] && tiles[i].bytes) {
      const auto& t = tiles[i];
      const auto p = file(cache, t);
      tick(int(i), t.id);
      if (valid(p, t)) continue;
      Temp tmp{p};
      tmp.path += ".part";
      if (fs::exists(tmp.path)) fs::remove(tmp.path);
      fetch(std::string("https://github.com/haipule/osm-shoreline-data/"
                        "releases/download/2026.12/") +
                t.id + ".dat.gz",
            tmp.path);
      check(valid(tmp.path, t), "Missing or damaged OSM tile.");
      if (fs::exists(p)) fs::remove(p);
      fs::rename(tmp.path, p);
    }
}
// Stream longitude strips in OpenCPN order. Only one 10-degree strip is held in
// RAM.
inline std::string assemble(const Area& area, const fs::path& cache,
                            const fs::path& base, const fs::path& destination,
                            const Progress& tick) {
  check(area.any() && !fs::exists(destination), "Choose a new OSM generation.");
  const auto& spec = ShorelineSpecFor(1);
  check(fs::file_size(base) == spec.bytes && ShorelineSha256(base) == spec.hash,
        "Invalid GSHHG Low base.");
  auto low = readFile(base);
  constexpr size_t header = 48 + 64800 * 4;
  Temp tmp{destination};
  tmp.path += ".part";
  std::ofstream out(tmp.path, std::ios::binary | std::ios::trunc);
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.write(reinterpret_cast<char*>(low.data()), header);
  std::vector<unsigned> index(64800);
  unsigned pos = header;
  // Four empty polygon lists represent a water cell. Missing land tiles must
  // fail.
  const unsigned char ocean[16] = {};
  for (int col = 0; col < 36; col++) {
    // GSHHG starts at Greenwich, while the catalog starts at the antimeridian.
    const int ix = (col + 18) % 36;
    Buffer data[18];
    size_t cursor[18] = {};
    for (int iy = 0; iy < 18; iy++) {
      int k = ix * 18 + iy;
      if (area[k] && tiles[k].bytes) {
        tick(648 + col * 18 + iy, tiles[k].id);
        data[iy] = unpack(file(cache, tiles[k]), tiles[k], ix * 10 - 180,
                          iy * 10 - 90);
        cursor[iy] = 8;
      }
    }
    for (int dx = 0; dx < 10; dx++)
      for (int j = 0; j < 180; j++) {
        int i = (col * 10 + dx) * 180 + j, iy = j / 10;
        const unsigned char* p = ocean;
        unsigned n = 16;
        if (!area[ix * 18 + iy]) {
          auto start = word(low.data() + 48 + 4 * i);
          n = (i == 64799 ? unsigned(low.size())
                          : word(low.data() + 52 + 4 * i)) -
              start;
          p = low.data() + start;
        } else if (!data[iy].empty()) {
          auto& offset = cursor[iy];
          auto& buf = data[iy];
          check(offset + 4 <= buf.size(), "Short tile.");
          n = word(buf.data() + offset);
          offset += 4;
          check(n >= 16 && n <= 33000000 && offset + n <= buf.size(),
                "Invalid cell size.");
          p = buf.data() + offset;
          offset += n;
        }
        index[i] = pos;
        check(n < 2147483647u - pos, "OSM file too large.");
        out.write(reinterpret_cast<const char*>(p), n);
        pos += n;
      }
    for (int y = 0; y < 18; y++)
      check(cursor[y] == data[y].size(), "Unexpected tile data.");
  }
  out.seekp(48);
  out.write(reinterpret_cast<char*>(index.data()), index.size() * 4);
  out.close();
  tick(1296, "SHA-256");
  {
    ShorelineDataset validate(tmp.path);
  }
  auto hash = ShorelineSha256(tmp.path);
  if (area.all())
    check(
        hash ==
            "99972f2a6353550d0f68d0ddeeb655409d6bf5e129779f0eb1ddff2f5a0749f3",
        "World dataset mismatch.");
  fs::rename(tmp.path, destination);
  return hash;
}
}  // namespace weather_routing::osm
