#pragma once

namespace Theme {
// Empty means no explicit choice: preserve sdwebui for legacy installations.
inline char device[24]{};
static const char BUILTIN_DEFAULT[] PROGMEM = "classic"; // Phase 1: B75, not /themes/classic/

// Validate the entire span, including embedded NULs. Only classic may name
// a reserved UI. Recovery is an action, not a persistent preference.
inline bool valid(const char* id, size_t n){
  if(n < 2 || n >= sizeof device || id[0] < 'a' || id[0] > 'z') return false;
  for(size_t i = 1; i < n; ++i){
    char c = id[i];
    if((c < 'a' || c > 'z') && (c < '0' || c > '9') && c != '-') return false;
  }
  return !(n == 3 && (!strncmp_P(id, PSTR("api"), n) || !strncmp_P(id, PSTR("lib"), n))) &&
         !(n == 8 && !strncmp_P(id, PSTR("recovery"), n));
}
}
