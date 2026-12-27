// Forced into event_time.cpp of the win-seam test (-include): the declaration MSVC's / MinGW's <time.h> gives localtime_s.
#pragma once
#include <ctime>
int localtime_s(std::tm* out, const std::time_t* t);   // errno_t: 0 = success
