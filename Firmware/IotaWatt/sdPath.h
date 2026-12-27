#ifndef sdPath_h
#define sdPath_h

/*******************************************************************************************************
 * sdPathSafe(path): can the web server's access checks trust this SD path as written?
 *
 * The SD library (SdFat) drops trailing dots and spaces from each name and collapses repeated '/', so
 * "/iotawatt/auth.txt." or "//iotawatt/auth.txt" open /iotawatt/auth.txt while the access checks, which
 * compare the path as written, see another file (S20). A path is used only if it starts with '/' and
 * has no backslash, no empty component ("//"), no "." or ".." component, and no component ending in a
 * dot or a space. A trailing '/' (a directory) is fine. Pure: host tested.
 ******************************************************************************************************/

inline bool sdPathSafe(const char* path){
  if( ! path || path[0] != '/') return false;
  const char* name = path + 1;                  // start of the current component
  for(const char* p = path + 1; ; p++){
    // Reject generated FAT short-name aliases (including the .prev and
    // .tmp generations). Their spelling bypasses long-name access checks.
    if(*p == '\\' || *p == '~') return false;
    if(*p != '/' && *p != 0) continue;
    size_t len = p - name;
    if(len == 0){
      if(*p == 0) return true;                  // "/" or a trailing '/'
      return false;                             // "//"
    }
    if(name[len - 1] == '.' || name[len - 1] == ' ') return false;   // also "." and ".."
    if(*p == 0) return true;
    name = p + 1;
  }
}

// A decoded NUL ends the name for the card, but not for checks that compare the String.
inline bool sdPathSafe(const String& path){
  return path.length() == strlen(path.c_str()) && sdPathSafe(path.c_str());
}

#endif
