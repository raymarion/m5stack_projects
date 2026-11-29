#pragma once

#if __has_include("WifiSettings.h")
#include "WifiSettings.h"
#else
constexpr char kWifiSsid[] = "";
constexpr char kWifiPassword[] = "";
constexpr char kBuildStatusUrl[] = "";
constexpr char kBuildStatusToken[] = "";
#endif
