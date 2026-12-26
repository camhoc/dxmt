#pragma once
#include <string_view>

/* madeira [getdata-rest-auto]: when a thread that asks a Direct3D 11 query again and
 * again is made to sleep between polls (MADEIRA_D3D11_GETDATA_PARK).
 * Free of other DXMT headers, so the host test compiles this file as it is. */
namespace dxmt {

inline constexpr int kGetDataParkAuto = 3;

/* A healthy frame asks a few to a few thousand times. A closed loop asks tens to
 * hundreds of thousands of times (player logs, 0.3.4 to 0.3.6: 23,000 to 797,000). */
inline constexpr double kGetDataStormPollsPerFrame = 16000.0;

inline constexpr int
getdataParkSetting(std::string_view value) {
  return value.empty() ? kGetDataParkAuto : value == "1" ? 1 : value == "2" ? 2 : 0;
}

inline constexpr int
getdataParkEffective(int setting, bool storm) {
  return setting == kGetDataParkAuto ? (storm ? 2 : 0) : setting;
}

inline constexpr bool
getdataPollStorm(double polls, double frames) {
  return frames > 0 && polls >= frames * kGetDataStormPollsPerFrame;
}

} // namespace dxmt
