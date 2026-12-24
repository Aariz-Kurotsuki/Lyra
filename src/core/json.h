#ifndef ATE_JSON_H
#define ATE_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

/* Small defensive JSON reader/writer for ATLAS state files. Only top-level
 * fields of a flat object are extracted; nested values are validated and
 * skipped without recursing deeper than a fixed limit. */

/* Extracts one top-level field from a JSON object. String values are decoded;
 * other scalars are returned as their raw token. May truncate to outsz. */
bool ate_json_get_field(const char *json, const char *want, char *out,
                        size_t outsz);

/* Like ate_json_get_field, but fails when the value does not fit in outsz
 * instead of truncating. */
bool ate_json_get_field_exact(const char *json, const char *want, char *out,
                              size_t outsz);

/* Writes a JSON string literal, escaping quotes, backslashes and controls. */
void ate_json_write_string(FILE *f, const char *s);

#endif
