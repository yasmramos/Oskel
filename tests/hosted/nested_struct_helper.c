/* C helpers for the nested-struct-by-value test (PHASE 7f.18).
 *
 * A struct field may itself be a struct. The layout is recursive, and a nested
 * struct's leaves decide the parent's eightbyte classes: `Line` is two INTEGER
 * eightbytes, `Record` is class MEMORY (24 bytes) with a nested `Point` inside.
 */

#include <stdint.h>

typedef struct {
  int32_t x;
  int32_t y;
} Point;

typedef struct {
  Point a;
  Point b;
} Line;

typedef struct {
  int32_t id;
  Point origin;
  double weight;
} Record;

Point oskelTestNestedMakePoint(int32_t x, int32_t y) {
  Point p = {x, y};
  return p;
}

Line oskelTestNestedMakeLine(int32_t ax, int32_t ay, int32_t bx, int32_t by) {
  Line line = {{ax, ay}, {bx, by}};
  return line;
}

int32_t oskelTestNestedLineSum(Line line) {
  return line.a.x + line.a.y + line.b.x + line.b.y;
}

Record oskelTestNestedMakeRecord(int32_t id, Point origin, double weight) {
  Record record = {id, origin, weight};
  return record;
}

double oskelTestNestedRecordWeight(Record record) { return record.weight; }

Point oskelTestNestedPointFromRecord(Record record) { return record.origin; }

typedef struct {
  int32_t value;
} Inner;

typedef struct {
  Inner inner;
  int32_t x;
} Outer;

int32_t oskelTestNestedCallStruct(int32_t (*cb)(Outer), int32_t seed) {
  Outer outer = {{seed}, seed + 1};
  return cb(outer);
}

Outer oskelTestNestedCallbackReturn(int32_t (*cb)(int32_t), int32_t seed) {
  Outer outer = {{cb(seed)}, seed + 1};
  return outer;
}
