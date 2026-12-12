/* SPDX-License-Identifier: Apache-2.0 */
/* Shared settings and reset on real host files with a simulated CP reply. */

#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <arch/chip/bk7258_ota_rpmsg.h>
#include <nuttx/mutex.h>

#include "bk7258_preferences.h"
#include "bk7258_provision_storage.h"
#include "bk7258_provision_store.h"
#include "bk7258_voice_volume_store.h"

static atomic_int g_status;
static atomic_uint g_pair_state = BK7258_OTA_PAIR_CONFIRMED;
static atomic_uint g_queries;
static atomic_uint g_cleanup;
static const uint8_t g_initial_tx[16] = {1};
static const uint8_t g_request_tx[16] = {2};
static const uint8_t g_retry_tx[16] = {3};

static const char g_response_root[] = "/cpdata/shaniu/response-length";
static char g_response_fixture[160];

int nxmutex_lock(mutex_t *lock)
{
  return -pthread_mutex_lock(lock);
}

int nxmutex_unlock(mutex_t *lock)
{
  return -pthread_mutex_unlock(lock);
}

int __real_mkdir(const char *path, mode_t mode);
int __real_bkprov_store_open(struct bkprov_store_s *store, const char *root);

int __wrap_mkdir(const char *path, mode_t mode)
{
  return __real_mkdir(!strcmp(path, g_response_root) ? g_response_fixture :
                      path, mode);
}

int __wrap_bkprov_store_open(struct bkprov_store_s *store, const char *root)
{
  return __real_bkprov_store_open(store, !strcmp(root, g_response_root) ?
                                 g_response_fixture : root);
}

int bk7258_ota_rpmsg_pair_status(struct bk7258_ota_pair_snapshot_s *pair,
                                uint32_t timeout_ms)
{
  assert(timeout_ms > 0 && timeout_ms <= 5000);
  atomic_fetch_add(&g_queries, 1);
  pair->state = atomic_load(&g_pair_state);
  return atomic_load(&g_status);
}

static void tick(void)
{
  const struct timespec delay = {0, 10000000};
  nanosleep(&delay, NULL);
}

static int cleanup(void)
{
  atomic_fetch_add(&g_cleanup, 1);
  return 0;
}

static int finish(void)
{
  int ret = -EAGAIN;
  for (unsigned int i = 0; i < 300 && ret == -EAGAIN; i++)
    {
      ret = bkprov_storage_reset_finish(cleanup);
      if (ret == -EAGAIN) tick();
    }

  return ret;
}

static void wait_started(void)
{
  int ret = -EAGAIN;
  for (unsigned int i = 0; i < 300 && ret == -EAGAIN; i++)
    {
      ret = bkprov_storage_reset_pending();
      if (ret == -EAGAIN) tick();
    }

  assert(ret == 0 || ret == 1);
}

static int request(uint64_t revision, const uint8_t tx[16], bool generic)
{
  int ret = -EAGAIN;
  for (unsigned int i = 0; i < 300 && ret == -EAGAIN; i++)
    {
      ret = generic ? bkprov_storage_commit(revision, tx, "SRV1", 4) :
                     bkprov_storage_reset_request(revision, tx);
      if (ret == -EAGAIN) tick();
    }

  return ret;
}

static void check_active(const char *root, const char *value, uint64_t revision)
{
  struct bkprov_store_s store;
  uint64_t actual_revision;
  char result[16];
  size_t actual_size;

  assert(bkprov_store_open(&store, root) == 0);
  assert(bkprov_store_load(&store, result, sizeof(result), &actual_size,
                           &actual_revision, NULL) == 0);
  assert(actual_revision == revision && actual_size == strlen(value));
  assert(memcmp(result, value, actual_size) == 0);
}

static void test_request(const char *root, bool generic, int transport)
{
  bool pending = transport == 0;
  if (pending)
    {
      atomic_store(&g_pair_state, BK7258_OTA_PAIR_PENDING);
    }
  atomic_store(&g_status, transport);

  int ret = request(1, g_request_tx, generic);
  printf("request transport=%d generic=%d result=%d cleanup=%u\n",
         transport, generic, ret, atomic_load(&g_cleanup));
  fflush(stdout);
  assert(ret == (pending ? -EROFS : transport == -EAGAIN ? -EBUSY : transport));
  assert(atomic_load(&g_queries) == 1 && atomic_load(&g_cleanup) == 0);
  assert(bkprov_storage_reset_pending() == 0);
  assert(bkprov_storage_reset_receipt(g_request_tx) ==
         BKPROV_STORAGE_RESET_RECEIPT_ABSENT);
  check_active(root, "keep", 1);

  /* The rejected transaction stays rejected. A fresh, authorized request
   * can publish a marker once CP confirms the running pair. */

  atomic_store(&g_pair_state, BK7258_OTA_PAIR_CONFIRMED);
  atomic_store(&g_status, 0);
  assert(request(1, g_request_tx, generic) == ret);
  assert(request(1, g_retry_tx, generic) == 0);
  assert(bkprov_storage_reset_pending() == 1);
  check_active(root, "SRV1", 2);
  assert(finish() == 0 && atomic_load(&g_cleanup) == 1);
  assert(bkprov_storage_reset_receipt(g_retry_tx) ==
         BKPROV_STORAGE_RESET_RECEIPT_COMPLETED);
}

static void test_resume(const char *root, int transport)
{
  assert(request(1, g_request_tx, false) == 0);
  assert(bkprov_storage_stop() == 0);
  if (transport == 0)
    {
      atomic_store(&g_pair_state, BK7258_OTA_PAIR_PENDING);
    }
  atomic_store(&g_status, transport);
  assert(bkprov_storage_start(root) == 0);
  wait_started();
  assert(bkprov_storage_reset_pending() == 1);

  int denied = finish();
  printf("resumed reset transport=%d result=%d cleanup=%u\n",
         transport, denied, atomic_load(&g_cleanup));
  fflush(stdout);
  assert(denied == (transport == 0 ? -EROFS : transport));
  assert(atomic_load(&g_cleanup) == 0);
  assert(bkprov_storage_reset_pending() == 1);
  assert(bkprov_storage_reset_receipt(g_request_tx) ==
         BKPROV_STORAGE_RESET_RECEIPT_PENDING);
  check_active(root, "SRV1", 2);
  unsigned int queries = atomic_load(&g_queries);
  assert(bkprov_storage_reset_finish(cleanup) == denied);
  assert(atomic_load(&g_queries) == queries);

  atomic_store(&g_pair_state, BK7258_OTA_PAIR_CONFIRMED);
  atomic_store(&g_status, 0);
  for (unsigned int i = 0; i < 300 && denied != 0; i++)
    {
      tick();
      int ret = bkprov_storage_reset_finish(cleanup);
      assert(ret == -EAGAIN || ret == denied || ret == 0);
      if (ret == 0) denied = 0;
    }
  assert(denied == 0 && atomic_load(&g_cleanup) == 1);
  assert(bkprov_storage_reset_receipt(g_request_tx) ==
         BKPROV_STORAGE_RESET_RECEIPT_COMPLETED);
}

static int commit_config(uint64_t revision, const uint8_t tx[16])
{
  int ret = -EAGAIN;
  for (unsigned int i = 0; i < 300 && ret == -EAGAIN; i++)
    {
      ret = bkprov_storage_commit(revision, tx, "new", 3);
      if (ret == -EAGAIN) tick();
    }

  return ret;
}

static void test_config(const char *root, int transport)
{
  atomic_store(&g_status, transport);
  atomic_store(&g_pair_state, BK7258_OTA_PAIR_PENDING);
  int ret = commit_config(1, g_request_tx);
  printf("config transport=%d ret=%d queries=%u\n",
         transport, ret, atomic_load(&g_queries));
  fflush(stdout);

  assert(ret == (transport ? transport : -EROFS));
  assert(atomic_load(&g_queries) == 1);
  check_active(root, "keep", 1);

  atomic_store(&g_status, 0);
  atomic_store(&g_pair_state, BK7258_OTA_PAIR_CONFIRMED);
  assert(commit_config(1, g_request_tx) == ret);
  assert(commit_config(1, g_retry_tx) == 0);
  check_active(root, "new", 2);
}

static bool exists(const char *path)
{
  struct stat info;
  if (lstat(path, &info) == 0)
    {
      return true;
    }

  assert(errno == ENOENT);
  return false;
}

static void test_response(const char *root, bool present)
{
  struct bk7258_response_length_s value;
  int len = snprintf(g_response_fixture, sizeof(g_response_fixture),
                     "%s/response-length", root);
  assert(len > 0 && (size_t)len < sizeof(g_response_fixture));
  if (present)
    {
      assert(bk7258_preferences_response_length_set(
        BK7258_RESPONSE_LENGTH_CONCISE, 0, g_initial_tx) == 0);
    }

  atomic_store(&g_pair_state, BK7258_OTA_PAIR_PENDING);
  unsigned int queries = atomic_load(&g_queries);
  if (present)
    {
      assert(bk7258_preferences_response_length_set(
        BK7258_RESPONSE_LENGTH_CONCISE, 0, g_initial_tx) == 0);
      assert(atomic_load(&g_queries) == queries);
    }

  uint64_t revision = present ? 1 : 0;
  int ret = bk7258_preferences_response_length_set(
    BK7258_RESPONSE_LENGTH_DETAILED, revision, g_request_tx);
  printf("response present=%d ret=%d directory=%d queries=%u\n",
         present, ret, exists(g_response_fixture),
         atomic_load(&g_queries) - queries);
  fflush(stdout);

  assert(ret == -EROFS && exists(g_response_fixture) == present);
  assert(atomic_load(&g_queries) == queries + 1);
  assert(bk7258_preferences_response_length_get(&value) == 0);
  assert(value.revision == revision &&
         value.mode == (present ? BK7258_RESPONSE_LENGTH_CONCISE :
                                  BK7258_RESPONSE_LENGTH_STANDARD));

  atomic_store(&g_pair_state, BK7258_OTA_PAIR_CONFIRMED);
  assert(bk7258_preferences_response_length_set(
    BK7258_RESPONSE_LENGTH_DETAILED, revision, g_request_tx) == 0);
  assert(bk7258_preferences_response_length_get(&value) == 0);
  assert(value.revision == revision + 1 &&
         value.mode == BK7258_RESPONSE_LENGTH_DETAILED);
}

static void test_volume(const char *root, bool present)
{
  unsigned int value = 101;
  char directory[160];
  int len = snprintf(directory, sizeof(directory), "%s/voice-volume", root);
  assert(len > 0 && (size_t)len < sizeof(directory));
  assert(bkvoice_volume_store_start(directory) == 0);
  if (present)
    {
      assert(bkvoice_volume_store_set(73) == 0);
    }

  atomic_store(&g_pair_state, BK7258_OTA_PAIR_PENDING);
  unsigned int queries = atomic_load(&g_queries);
  int read_result = bkvoice_volume_store_get(&value);
  bool created_by_read = !present && exists(directory);
  int ret = bkvoice_volume_store_set(42);
  printf("volume present=%d read=%d created_by_read=%d ret=%d directory=%d\n",
         present, read_result, created_by_read, ret, exists(directory));
  fflush(stdout);

  assert(read_result == (present ? 0 : -ENOENT) &&
         value == (present ? 73 : 101) && !created_by_read);
  assert(ret == -EROFS && exists(directory) == present);
  assert(atomic_load(&g_queries) == queries + 1);
  assert(bkvoice_volume_store_reload() == 0);
  assert(bkvoice_volume_store_get(&value) == read_result);
  assert(value == (present ? 73 : 101));

  atomic_store(&g_pair_state, BK7258_OTA_PAIR_CONFIRMED);
  assert(bkvoice_volume_store_set(42) == 0);
  assert(bkvoice_volume_store_reload() == 0);
  assert(bkvoice_volume_store_get(&value) == 0 && value == 42);
}

int main(int argc, char **argv)
{
  struct bkprov_store_s store;
  assert(argc == 3);
  assert(bkprov_store_open(&store, argv[2]) == 0);
  assert(bkprov_store_commit(&store, 0, g_initial_tx, "keep", 4) == 0);
  assert(bkprov_storage_start(argv[2]) == 0);
  wait_started();

  if (!strcmp(argv[1], "pending-request"))
    test_request(argv[2], false, 0);
  else if (!strcmp(argv[1], "pending-direct-commit"))
    test_request(argv[2], true, 0);
  else if (!strcmp(argv[1], "unreachable-request"))
    test_request(argv[2], false, -ENOTCONN);
  else if (!strcmp(argv[1], "busy-request"))
    test_request(argv[2], false, -EAGAIN);
  else if (!strcmp(argv[1], "pending-resume"))
    test_resume(argv[2], 0);
  else if (!strcmp(argv[1], "unreachable-resume"))
    test_resume(argv[2], -ETIMEDOUT);
  else if (!strcmp(argv[1], "pending-config"))
    test_config(argv[2], 0);
  else if (!strcmp(argv[1], "unreachable-config"))
    test_config(argv[2], -ETIMEDOUT);
  else if (!strcmp(argv[1], "pending-response-existing"))
    test_response(argv[2], true);
  else if (!strcmp(argv[1], "pending-response-absent"))
    test_response(argv[2], false);
  else if (!strcmp(argv[1], "pending-volume-existing"))
    test_volume(argv[2], true);
  else if (!strcmp(argv[1], "pending-volume-absent"))
    test_volume(argv[2], false);
  else
    assert(false);

  assert(bkprov_storage_stop() == 0);
  puts("RESET_TRIAL_HOST_PASS");
  return 0;
}
