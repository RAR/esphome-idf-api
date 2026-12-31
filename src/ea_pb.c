#include "ea_pb.h"

#include <string.h>

size_t ea_varint_encode(uint8_t *out, uint64_t value)
{
    size_t n = 0;
    do {
        uint8_t byte = value & 0x7F;
        value >>= 7;
        out[n++] = byte | (value ? 0x80 : 0);
    } while (value);
    return n;
}

int ea_varint_decode(const uint8_t *in, size_t len, uint64_t *value)
{
    uint64_t result = 0;
    for (size_t i = 0; i < len && i < 10; i++) {
        result |= (uint64_t)(in[i] & 0x7F) << (7 * i);
        if (!(in[i] & 0x80)) {
            *value = result;
            return (int)(i + 1);
        }
    }
    return len >= 10 ? -1 : 0;
}

void ea_pb_writer_init(ea_pb_writer_t *w, uint8_t *buf, size_t cap)
{
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->overflow = false;
}

static void put_bytes(ea_pb_writer_t *w, const void *data, size_t len)
{
    if (w->overflow || len > w->cap - w->len) {
        w->overflow = true;
        return;
    }
    memcpy(w->buf + w->len, data, len);
    w->len += len;
}

static void put_raw_varint(ea_pb_writer_t *w, uint64_t value)
{
    uint8_t tmp[10];
    put_bytes(w, tmp, ea_varint_encode(tmp, value));
}

static void put_tag(ea_pb_writer_t *w, uint32_t field, uint8_t wire)
{
    put_raw_varint(w, ((uint64_t)field << 3) | wire);
}

void ea_pb_put_varint(ea_pb_writer_t *w, uint32_t field, uint64_t value)
{
    if (!value) {
        return;
    }
    put_tag(w, field, EA_WIRE_VARINT);
    put_raw_varint(w, value);
}

void ea_pb_put_varint_always(ea_pb_writer_t *w, uint32_t field, uint64_t value)
{
    put_tag(w, field, EA_WIRE_VARINT);
    put_raw_varint(w, value);
}

void ea_pb_put_bytes(ea_pb_writer_t *w, uint32_t field, const void *data, size_t len)
{
    put_tag(w, field, EA_WIRE_LEN);
    put_raw_varint(w, len);
    put_bytes(w, data, len);
}

void ea_pb_put_bool(ea_pb_writer_t *w, uint32_t field, bool value)
{
    ea_pb_put_varint(w, field, value ? 1 : 0);
}

void ea_pb_put_int32(ea_pb_writer_t *w, uint32_t field, int32_t value)
{
    /* Negative int32 values are sign-extended to 64 bits on the wire. */
    ea_pb_put_varint(w, field, (uint64_t)(int64_t)value);
}

void ea_pb_put_fixed32(ea_pb_writer_t *w, uint32_t field, uint32_t value)
{
    uint8_t le[4] = { (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24) };
    put_tag(w, field, EA_WIRE_FIXED32);
    put_bytes(w, le, sizeof(le));
}

void ea_pb_put_float(ea_pb_writer_t *w, uint32_t field, float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    if (bits) {
        ea_pb_put_fixed32(w, field, bits);
    }
}

void ea_pb_put_string(ea_pb_writer_t *w, uint32_t field, const char *value)
{
    if (!value || !*value) {
        return;
    }
    size_t len = strlen(value);
    put_tag(w, field, EA_WIRE_LEN);
    put_raw_varint(w, len);
    put_bytes(w, value, len);
}

void ea_pb_reader_init(ea_pb_reader_t *r, const uint8_t *data, size_t len)
{
    r->p = data;
    r->end = data + len;
}

bool ea_pb_next(ea_pb_reader_t *r, ea_pb_field_t *f)
{
    uint64_t tag;
    int n = ea_varint_decode(r->p, (size_t)(r->end - r->p), &tag);
    if (n <= 0) {
        return false;
    }
    r->p += n;
    f->number = (uint32_t)(tag >> 3);
    f->wire = tag & 7;
    f->value = 0;
    f->data = NULL;
    f->len = 0;
    size_t left = (size_t)(r->end - r->p);

    switch (f->wire) {
    case EA_WIRE_VARINT:
        n = ea_varint_decode(r->p, left, &f->value);
        if (n <= 0) {
            return false;
        }
        r->p += n;
        return true;
    case EA_WIRE_FIXED32:
    case EA_WIRE_FIXED64: {
        size_t size = f->wire == EA_WIRE_FIXED32 ? 4 : 8;
        if (left < size) {
            return false;
        }
        for (size_t i = 0; i < size; i++) {
            f->value |= (uint64_t)r->p[i] << (8 * i);
        }
        r->p += size;
        return true;
    }
    case EA_WIRE_LEN: {
        uint64_t len;
        n = ea_varint_decode(r->p, left, &len);
        if (n <= 0 || len > left - (size_t)n) {
            return false;
        }
        f->data = r->p + n;
        f->len = (size_t)len;
        r->p += (size_t)n + (size_t)len;
        return true;
    }
    default:
        return false;
    }
}
