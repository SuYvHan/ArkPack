/* MSVC compatibility shim for gf-complete and jerasure, which call the
 * POSIX bzero(). Built into arkpack_gf_complete and pulled in by the linker
 * only when a member of the library references it. */
#if defined(_MSC_VER)

#include <stddef.h>
#include <string.h>

void bzero(void* destination, size_t count) {
  memset(destination, 0, count);
}

#endif
