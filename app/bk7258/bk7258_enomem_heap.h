/* SPDX-License-Identifier: Apache-2.0 */

#ifndef __APP_BK7258_BK7258_ENOMEM_HEAP_H
#define __APP_BK7258_BK7258_ENOMEM_HEAP_H

#include <nuttx/config.h>

#include <stdbool.h>
#include <stddef.h>

#ifdef CONFIG_BK7258_PREFERENCES_ENOMEM_HEAP
void bk7258_enomem_note(const char *site, int raw, size_t bytes);
void bk7258_enomem_storage_observe(bool mounted, bool leased, bool attempt);
#else
#  define bk7258_enomem_note(site, raw, bytes) ((void)0)
#  define bk7258_enomem_storage_observe(mounted, leased, attempt) ((void)0)
#endif

#endif /* __APP_BK7258_BK7258_ENOMEM_HEAP_H */
