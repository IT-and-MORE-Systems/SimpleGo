/* Host stand-ins for the device glue of components/wolfssl. */
#include <stdlib.h>
#include <stddef.h>
void *smp_wolfssl_malloc(size_t n) { return malloc(n); }
void *smp_wolfssl_realloc(void *p, size_t n) { return realloc(p, n); }
void smp_wolfssl_free(void *p) { free(p); }
#define _CRT_RAND_S
#include <stdlib.h>
int smp_wolfssl_seed(unsigned char *out, unsigned int sz) {
    for (unsigned int i = 0; i < sz; i++) { unsigned int v; if (rand_s(&v)) return -1; out[i] = (unsigned char)v; }
    return 0;
}
