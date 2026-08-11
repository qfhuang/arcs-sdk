#ifndef FILE_BASENAME_OVERRIDE_H
#define FILE_BASENAME_OVERRIDE_H

#if (defined(__GNUC__) || defined(__clang__)) && defined(__FILE_NAME__)

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wbuiltin-macro-redefined"

#undef __FILE__
#define __FILE__ __FILE_NAME__

#pragma GCC diagnostic pop

#endif

#endif
