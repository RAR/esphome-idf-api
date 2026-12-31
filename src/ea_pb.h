/* Minimal protobuf wire-format writer and reader (proto3 semantics). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

size_t ea_varint_encode(uint8_t *out, uint64_t value);
/* Returns bytes consumed, 0 if more input is needed, -1 if malformed. */
int ea_varint_decode(const uint8_t *in, size_t len, uint64_t *value);

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;
    bool overflow;
} ea_pb_writer_t;

void ea_pb_writer_init(ea_pb_writer_t *w, uint8_t *buf, size_t cap);
/* Default values (0, false, "") are omitted, as proto3 does. */
void ea_pb_put_varint(ea_pb_writer_t *w, uint32_t field, uint64_t value);
void ea_pb_put_bool(ea_pb_writer_t *w, uint32_t field, bool value);
void ea_pb_put_int32(ea_pb_writer_t *w, uint32_t field, int32_t value);
void ea_pb_put_float(ea_pb_writer_t *w, uint32_t field, float value);
void ea_pb_put_string(ea_pb_writer_t *w, uint32_t field, const char *value);
/* Always written, even when zero. The varint form is for elements of repeated fields. */
void ea_pb_put_bytes(ea_pb_writer_t *w, uint32_t field, const void *data, size_t len);
void ea_pb_put_varint_always(ea_pb_writer_t *w, uint32_t field, uint64_t value);
void ea_pb_put_fixed32(ea_pb_writer_t *w, uint32_t field, uint32_t value);

enum { EA_WIRE_VARINT = 0, EA_WIRE_FIXED64 = 1, EA_WIRE_LEN = 2, EA_WIRE_FIXED32 = 5 };

typedef struct {
    const uint8_t *p;
    const uint8_t *end;
} ea_pb_reader_t;

typedef struct {
    uint32_t number;
    uint8_t wire;
    uint64_t value;      /* varint, fixed32 and fixed64 fields */
    const uint8_t *data; /* length-delimited fields */
    size_t len;
} ea_pb_field_t;

void ea_pb_reader_init(ea_pb_reader_t *r, const uint8_t *data, size_t len);
/* Returns false at the end of the message or on malformed input. */
bool ea_pb_next(ea_pb_reader_t *r, ea_pb_field_t *field);
