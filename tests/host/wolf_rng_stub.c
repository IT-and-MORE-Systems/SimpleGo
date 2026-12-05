/*
 * Host stand-in: wolfCrypt's aes.c references the RNG for random GCM IVs
 * (wc_AesGcmSetIV), which the core does not use. The ELF linker on the
 * device drops the unused function; the host (PE) linker keeps it.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
int wc_RNG_GenerateBlock(void *rng, unsigned char *b, unsigned int sz);
int wc_RNG_GenerateBlock(void *rng, unsigned char *b, unsigned int sz)
{
    (void)rng; (void)b; (void)sz;
    return -1;
}
