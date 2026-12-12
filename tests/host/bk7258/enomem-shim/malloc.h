/* SPDX-License-Identifier: Apache-2.0 */

struct mallinfo
{
  unsigned int fordblks;
  unsigned int mxordblk;
};
struct mallinfo mallinfo(void);
