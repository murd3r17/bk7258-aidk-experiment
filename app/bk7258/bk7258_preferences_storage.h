/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __APP_BK7258_PREFERENCES_STORAGE_H
#define __APP_BK7258_PREFERENCES_STORAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The preference owner must serialize begin through end, including retained
 * cleanup state. Call end only after successful begin, once all DIRECT KVDB
 * handles have closed. No formatting is done.
 */
int bk7258_preferences_storage_begin(void);
int bk7258_preferences_storage_begin_readonly(void);
int bk7258_preferences_storage_end(int status);
#ifdef CONFIG_BK7258_KVDB_ATOMIC_SNAPSHOT
int bk7258_preferences_storage_begin_legacy(void);
bool bk7258_preferences_storage_legacy_owned(void);
int bk7258_kvdb_delete_keys(const char *const *keys, size_t count);
#endif
/* Host-writable MSC may replace SD content while local mounts are excluded.
 * Capture this generation while holding the storage lease and compare it
 * before reusing any SD-backed cache.
 */
uint32_t bk7258_preferences_storage_generation(void);
#endif
