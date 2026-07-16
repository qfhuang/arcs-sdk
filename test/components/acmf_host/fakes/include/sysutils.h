#ifndef ACMF_HOST_SYSUTILS_H
#define ACMF_HOST_SYSUTILS_H

#define __weak__ __attribute__((weak))
#define __cmn_sram_bss__
#define __itcm_text__
#define __dtcm_data__
#define __dtcm_bss__
#define __psram_data__
#define __psram_bss__
#define __psram_code__
#define __psram_noinit__
#define __noinit__
#define __alias__(fn) __attribute__((alias(#fn)))

#endif
