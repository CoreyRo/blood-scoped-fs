#ifndef SCOPED_NATIVE_H
#define SCOPED_NATIVE_H
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
typedef HANDLE sf_dir;
#else
typedef int sf_dir;
#endif
/* Return 1 with an owned duplicate, or 0 on a stale or invalid token. */
int sf_borrow_root(uint64_t token, sf_dir *duplicate);
void sf_close_dir(sf_dir directory);
#endif
