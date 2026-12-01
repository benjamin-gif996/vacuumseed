/*
 * Extractor seed provisioning. The Toeplitz seed must be uniform and
 * independent of the raw source. It is generated once (provisioning) from the
 * operating system CSPRNG and stored with owner-only permissions.
 * SPDX-License-Identifier: MIT
 */
#ifndef VS_SEED_H
#define VS_SEED_H

#include <stddef.h>
#include <stdint.h>

/* Load 'len' seed bytes from 'path', or create the file if it does not exist.
 * path == NULL: ephemeral seed (not persisted). Returns 0 on success. */
int vs_seed_load_or_create(const char *path, uint8_t *seed, size_t len, int *created);

#endif /* VS_SEED_H */
