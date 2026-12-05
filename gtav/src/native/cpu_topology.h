#pragma once
// Android: where the little cores end. The thread placement was written for phones whose lower
// half of the CPU numbers are the little cores (S23 FE / 8 Gen 1: 4 little, 3 mid, 1 prime). 3+4+1
// parts (Retroid Pocket G2) and 2+5+1 parts (8 Gen 3) have fewer little cores: "n / 2" left middle
// cores unused while the game's threads queued on the rest (G2 city: ~20 -> 30 fps with CPU 3
// added, #88, measured by @Koni2024). The little cores are the CPUs with the lowest
// cpuinfo_max_freq. The boundary only ever moves down from n / 2: a phone with no little cluster
// (8 Elite: 6 + 2) has its lowest clocks on 6 CPUs, and taking that would squeeze the game onto one
// core, so it keeps the old split.
#ifndef _WIN32  // the placement is Android-only; desktop never calls it
#include <cstdio>

#include <unistd.h>

namespace gtav::cpu {

// First CPU above the little cluster, from each CPU's max clock (freq[0..n-1], 0 = unknown): the
// count of leading lowest-clocked CPUs when that is at least 2, below n / 2 and the lowest clock
// appears nowhere after them; n / 2 otherwise.
inline int FirstFastCpuFromClocks(const long* freq, int n) {
  if (n < 4) return n / 2;
  long lowest = 0;
  for (int i = 0; i < n; i++) {
    if (freq[i] <= 0) return n / 2;
    if (!lowest || freq[i] < lowest) lowest = freq[i];
  }
  int k = 0;
  while (k < n && freq[k] == lowest) k++;
  if (k < 2 || k >= n / 2) return n / 2;
  for (int i = k; i < n; i++)
    if (freq[i] == lowest) return n / 2;  // not numbered little-first
  return k;
}

inline int DetectFirstFastCpu() {
  static const int first = [] {
    const int n = int(sysconf(_SC_NPROCESSORS_CONF));
    if (n < 4 || n > 64) return n / 2;
    long freq[64] = {};
    for (int i = 0; i < n; i++) {
      char path[96];
      std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
      if (FILE* f = std::fopen(path, "r")) {
        if (std::fscanf(f, "%ld", &freq[i]) != 1) freq[i] = 0;
        std::fclose(f);
      }
    }
    return FirstFastCpuFromClocks(freq, n);
  }();
  return first;
}

// DetectFirstFastCpu() with --gtav_android_core_detect on (default), else n / 2
// (android_threads.cpp; read when a thread is placed, so a change applies after a restart).
int FirstFastCpu();

}  // namespace gtav::cpu
#endif  // _WIN32
