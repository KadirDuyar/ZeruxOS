#ifndef _JPEGTEST_H
#define _JPEGTEST_H

#include <stdint.h>

#define JPEG_BASE_LEN 310
extern const uint8_t g_jpeg_base[JPEG_BASE_LEN];       /* 24x16 örnek dosya */

int jpeg_test(void);                                  /* başarısız denetim sayısı */

#endif /* _JPEGTEST_H */
