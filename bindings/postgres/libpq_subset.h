/*
 * The libpq surface `bindgen` translates into
 * `std/internal/postgres_bindings.oskl`.
 *
 * This header is not a copy of PostgreSQL's `libpq-fe.h`: it is the curated
 * subset `std.database.postgres` exposes, written with the exact C types of
 * the real API so `bindgen` emits the right Oskel spelling. It is not
 * preprocessed; the typedefs below are the ones libpq declares.
 *
 * Regenerate the module with:
 *
 *   ./build/bindgen bindings/postgres/libpq_subset.h \
 *     > std/internal/postgres_bindings.oskl
 *
 * libpq specifics this subset encodes:
 *   - `PGconn` and `PGresult` are opaque; every handle crosses as `ptr`.
 *   - `PQexecPrepared`'s parameter vector is `const char *const *` in the real
 *     header. It is declared `void *` here so it crosses as `ptr`: the wrapper
 *     builds an array of `char *` in a `std.mem.Buffer` and passes its address,
 *     which is what the C ABI receives.
 *   - `PQresultErrorField` returns a `char *` owned by the result, so it is a
 *     borrowed `cstring`; the wrapper copies it with `cstr` before `PQclear`.
 *   - `PQcmdTuples` returns a `char *` owned by the result, same treatment.
 *   - `PQescapeIdentifier` returns a `malloc`ed string that must be released
 *     with `PQfreemem`; the wrapper avoids it by generating statement names
 *     from a counter, so it is not declared.
 */

typedef struct pg_conn PGconn;
typedef struct pg_result PGresult;
typedef unsigned int Oid;
/* The real header declares an enum; `int` is the same ABI. */
typedef int ExecStatusType;

/* Connection status. */
#define CONNECTION_OK 0
#define CONNECTION_BAD 1

/* ExecStatusType. */
#define PGRES_EMPTY_QUERY 0
#define PGRES_COMMAND_OK 1
#define PGRES_TUPLES_OK 2
#define PGRES_COPY_OUT 3
#define PGRES_COPY_IN 4
#define PGRES_BAD_RESPONSE 5
#define PGRES_NONFATAL_ERROR 6
#define PGRES_FATAL_ERROR 7
#define PGRES_COPY_BOTH 8
#define PGRES_SINGLE_TUPLE 9

/* PGTransactionStatusType. */
#define PQTRANS_IDLE 0
#define PQTRANS_ACTIVE 1
#define PQTRANS_INTRANS 2
#define PQTRANS_INERROR 3
#define PQTRANS_UNKNOWN 4

/* PQresultErrorField field codes (the real header spells them as chars). */
#define PG_DIAG_SEVERITY 'S'
#define PG_DIAG_SQLSTATE 'C'
#define PG_DIAG_MESSAGE_PRIMARY 'M'
#define PG_DIAG_MESSAGE_DETAIL 'D'
#define PG_DIAG_MESSAGE_HINT 'H'
#define PG_DIAG_STATEMENT_POSITION 'P'
#define PG_DIAG_SCHEMA_NAME 's'
#define PG_DIAG_TABLE_NAME 't'
#define PG_DIAG_COLUMN_NAME 'c'
#define PG_DIAG_CONSTRAINT_NAME 'n'

/* Type OIDs the wrapper maps onto the standard type names. */
#define BOOLOID 16
#define BYTEAOID 17
#define INT8OID 20
#define INT2OID 21
#define INT4OID 23
#define TEXTOID 25
#define FLOAT4OID 700
#define FLOAT8OID 701
#define VARCHAROID 1043
#define BPCHAROID 1042
#define DATEOID 1082
#define TIMEOID 1083
#define TIMESTAMPOID 1114
#define TIMESTAMPTZOID 1184
#define NUMERICOID 1700
#define UUIDOID 2950
#define JSONOID 114
#define JSONBOID 3802

PGconn* PQconnectdb(const char* conninfo);
void PQfinish(PGconn* conn);
int PQstatus(const PGconn* conn);
const char* PQerrorMessage(const PGconn* conn);
int PQserverVersion(const PGconn* conn);
const char* PQparameterStatus(const PGconn* conn, const char* paramName);
const char* PQdb(const PGconn* conn);
const char* PQuser(const PGconn* conn);
const char* PQhost(const PGconn* conn);
const char* PQport(const PGconn* conn);
int PQsetClientEncoding(PGconn* conn, const char* encoding);
int PQtransactionStatus(const PGconn* conn);

PGresult* PQexec(PGconn* conn, const char* query);
PGresult* PQprepare(PGconn* conn, const char* stmtName, const char* query,
                    int nParams, const Oid* paramTypes);
PGresult* PQdescribePrepared(PGconn* conn, const char* stmtName);
PGresult* PQexecPrepared(PGconn* conn, const char* stmtName, int nParams,
                         void* paramValues, const int* paramLengths,
                         const int* paramFormats, int resultFormat);
PGresult* PQexecParams(PGconn* conn, const char* command, int nParams,
                       const Oid* paramTypes, void* paramValues,
                       const int* paramLengths, const int* paramFormats,
                       int resultFormat);

ExecStatusType PQresultStatus(const PGresult* res);
char* PQresultErrorMessage(const PGresult* res);
char* PQresultErrorField(const PGresult* res, int fieldcode);
int PQntuples(const PGresult* res);
int PQnfields(const PGresult* res);
int PQnparams(const PGresult* res);
char* PQfname(const PGresult* res, int column_number);
Oid PQftype(const PGresult* res, int column_number);
int PQgetisnull(const PGresult* res, int tup_num, int field_num);
char* PQgetvalue(const PGresult* res, int tup_num, int field_num);
int PQgetlength(const PGresult* res, int tup_num, int field_num);
char* PQcmdTuples(PGresult* res);
void PQclear(PGresult* res);
