#pragma once

bool    spiffsRename(const char* from, const char* to);
bool    spiffsPublishEdit(const char* stage, const char* path);
bool    spiffsBegin();
bool    spiffsUnavailable();
void    reportFlashFallback(bool configured);
bool    spiffsFileExists(const char* path);
bool    spiffsRemove(const char* path, bool recursive = true);
size_t  spiffsWrite(const char* path, const String& contents, bool append = false);
size_t  spiffsWrite(const char* path, uint8_t* buf, size_t len, bool append = false);
File    spiffsOpenWrite(const char* path);
File    spiffsOpenRead(const char* path);
String  spiffsRead(const char* path);
String  spiffsDirectory(String path);
