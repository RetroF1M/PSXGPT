/* PSXGPT 3.0 - Factbook v4.0 (CD-resident 300K Wikipedia + redirects + MC overlay).
 *
 * Uses only 4 KiB RAM (two 2 KiB CD sector buffers) regardless of Factbook size.
 * Supports Factbook v3 (u8 ans_len) and Factbook v4 (u16 ans_len up to 512 B,
 * plus 0xFFFF compact redirect records). Checks Memory Card Personal Factbook
 * overlay first before probing CD-ROM!
 */
#ifndef PSXGPT_FACTBOOK_H
#define PSXGPT_FACTBOOK_H

#ifdef __cplusplus
extern "C" {
#endif

/* Locate FACTBK.IDX & FACTBK.BIN on CD (reads 16-byte header). Returns 0 on success. */
int factbook_init(void);

/* Lookup key:
 *   1) Memory Card Personal Factbook overlay (0 CD seeks)
 *   2) Exact normalized key
 *   3) Question-prefix stripped key ("what is formula 1" -> "formula 1")
 *   4) Stopword-stripped fallback ("back to the future" / "back to future")
 * Follows v4 redirect records (0xFFFF) in 1 sector read.
 * Returns 0 on hit, -1 on miss/error. */
int factbook_lookup(const char *key, char *out, int outsz);

#ifdef __cplusplus
}
#endif

#endif
