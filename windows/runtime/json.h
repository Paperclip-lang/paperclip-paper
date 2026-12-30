#ifndef PAPER_JSON_H
#define PAPER_JSON_H

#include "memory.h"

enum PaperJsonKind { JSON_NULL, JSON_BOOLEAN, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT };

typedef struct { PaperSequence *text; } JsonValue;

typedef struct {
    JsonValue *value;
    PaperSequence *message;
    uint64_t offset, line, column;
    bool ok;
} JsonParseResult;

enum PaperJsonShapeKind {
    SHAPE_BOOL, SHAPE_SIGNED, SHAPE_UNSIGNED, SHAPE_FLOAT, SHAPE_STRING, SHAPE_VALUE,
    SHAPE_RECORD, SHAPE_ARRAY, SHAPE_DYNAMIC, SHAPE_OBJECT
};

typedef struct PaperJsonShape PaperJsonShape;

typedef struct {
    const char *name;
    uint64_t offset;
    const PaperJsonShape *shape;
} PaperJsonField;

struct PaperJsonShape {
    uint32_t kind, bits;
    uint64_t count, stride;
    const void *detail;
};

JsonParseResult *paper_json_parse(PaperSequence *source, PaperDomain *home, const char *at);
int32_t paper_json_kind(JsonValue *json, const char *at);
JsonValue *paper_json_get(JsonValue *json, PaperSequence *key, PaperDomain *home, const char *at);
int32_t paper_json_has(JsonValue *json, PaperSequence *key, const char *at);
JsonValue *paper_json_at(JsonValue *json, uint64_t index, PaperDomain *home, const char *at);
uint64_t paper_json_length(JsonValue *json, const char *at);
PaperSequence *paper_json_as_string(JsonValue *json, PaperDomain *home, const char *at);
int32_t paper_json_as_bool(JsonValue *json, const char *at);
PaperSequence *paper_json_number_text(JsonValue *json, PaperDomain *home, const char *at);
PaperSequence *paper_json_stringify(const void *source, const PaperJsonShape *shape, PaperDomain *home, const char *at);
JsonValue *paper_json_from_value(const void *source, const PaperJsonShape *shape, PaperDomain *home, const char *at);
JsonValue *paper_json_null(PaperDomain *home, const char *at);

#endif
