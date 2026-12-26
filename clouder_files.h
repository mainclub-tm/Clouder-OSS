/* binary files and Base64, shared by the crypto, files and HTTP modules */
#ifndef CLOUDER_FILES_H
#define CLOUDER_FILES_H
#include "clouder_ext.h"

#define CLD_FILE_MAX (64 * 1024 * 1024)

unsigned char *cld_load_file(const char *path, size_t *n);   /* malloc'ed or 0 */
int cld_save_file(const char *path, const void *p, size_t n);
const char *cld_file_mime(const unsigned char *p, size_t n);
char *cld_b64_encode(const unsigned char *p, size_t n, const char *prefix);  /* collected heap */
unsigned char *cld_b64_decode(const char *s, size_t *n);     /* malloc'ed or 0 */

extern const CldEntry files_functions[];
extern const CldEntry crypto_functions[];
#endif
