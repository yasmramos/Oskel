# PHASE 11.2 design — scheduler and suspension

Status: **11.2.1-11.2.6d implemented.** The hosted POSIX TCP socket foundation
has landed (11.2.6b), the scheduler parks in a host wait hook instead of
spinning (11.2.6c), and a socket read now awaits readiness instead of blocking
(11.2.6d), so a sleeping or idle task costs no CPU. Windows waits on kernel
handles with `WaitForMultipleObjects` and parks its timer in `Sleep`; the WASM
timer parks in the host's `oskel.sleep` import. Bare metal and WebAssembly have
no descriptor source, so their descriptor bindings remain open (BACKLOG §6 item
32). PHASE 11.1
provides `async fn`, `await` and `Future`; 11.2.1 makes `Future` opaque to the
compiler. 11.2.2 adds the pending-future producer, the cooperative ready queue, `spawn` and `yield`, and
drains the queue before a script exits. 11.2.3 adds the state-machine splitter
and real suspension for straight-line bodies, `if`, loops, `switch`, `defer`,
`try` and ternary branches (see §9.1). 11.2.4a adds top-level `await`; 11.2.4b
adds the deadlock and unhandled-rejection diagnostics; 11.2.5 tags the future
map as class `Future` (see §9.2); 11.2.5b adds cancellation and the
cooperative timer (see §9.3); 11.2.6a adds async lambdas, `then`/`catch`
chaining and the `joinAll`/`allFutures`/`race` combinators (see §9.4); 11.2.6b
lands the hosted POSIX TCP foundation; 11.2.6c adds the event loop: the drain
loop parks in the host's `$wait` hook (timer and descriptor readiness in one
call) and `sleep` no longer spins (see §9.5); 11.2.6d adds asynchronous
socket reads over the same hook (`std.internal.net_async`).

`DEVELOPMENT.md` §PHASE 11 is the current status; this page is the design
record for the slices that follow.

---

## 1. Goal

Make `async fn` a real cooperative task, not a naming convention:

```oskel
async fn fetchName(id: int): string {
  await sleep(10);
  return "user-" + str(id);
}

async fn main(): void {
  let a = spawn fetchName(1);
  let b = spawn fetchName(2);
  print(await a);  // user-1
  print(await b);  // user-2
}
```

- Calling an `async fn` returns a **pending** `Future`; it does not run the
  body.
- `spawn f(...)` enqueues the call as a task and returns its future.
- `await f` on a pending future suspends the current task and resumes it once
  `f` settles (11.2.3).
- `await f` on a fulfilled future returns its payload immediately; on a
  rejected future it yields the error value (the current error-value model,
  not an exception).
- A single-threaded cooperative scheduler owns the ready queue. There is no
  preemption and no parallelism.
- `main` may be `async`; the CLI drains the scheduler before it exits.

Non-goals for 11.2: OS threads, parallel execution, preemption, async I/O
drivers, cancellation and a work-stealing runtime. Those are later slices.

## 2. Why a state machine and not stackful coroutines

The VM already has explicit frames (`VM::frames_`), so a stackful coroutine
would be possible there. The AOT backend and WASM do not: an Oskel function is
a native/WASM function with a native stack, and neither backend can switch a
C/WASM stack portably (`ucontext` is POSIX-only, Windows needs Fibers, and WASM
has no stack switching without Asyncify/JSPI).

The portable choice is a **compiler-generated state machine**. The compiler
splits an async body at every `await` into resumable segments; the generated
bytecode uses only the opcodes the three engines already implement. The
scheduler and the future protocol are ordinary functions over maps, closures
and arrays, so VM, AOT and WASM share one implementation by construction. No
backend grows a second calling convention.

This is the same trade-off the language already made for `class` and `Future`:
lower the feature to existing primitives rather than add a runtime mechanism
each backend must reimplement.

## 3. Runtime representation

### 3.1 Future map protocol

A future is a map with a private protocol. The compiler treats the `Future`
type as opaque: indexing a `Future`-typed value or assigning one of its members
is a compile error, so ordinary code cannot inspect or mutate the state. 11.2.5
closes the `any` hole at run time: the factory tags the map as class `Future`,
so `type(f)` is `"Future"`, indexing it is rejected, and the protocol uses
private `$`-prefixed keys that are not ordinary member names.

```text
{
  "$future":  true,
  "$state":   "pending" | "fulfilled" | "rejected",
  "$value":   <payload> | nil,
  "$error":   <error> | nil,
  "$task":    <task frame> | nil,
  "$waiters": <array of tasks>,
  "$handled": false
}
```

A task frame is itself a map, so no backend needs a new value kind:

```text
{
  "future":   <the future map>,
  "step":     <closure: the generated body>,
  "args":     <array: the factory arguments>,
  "pc":       0,
  "regs":     [],
  "locals":   [],
  "awaiting": nil,
  "done":     false,
  "enqueued": false,
  "running":  false,
  "waiting":  false
}
```

`pc`, `regs` and `locals` carry the suspension state: the resume point, the
spilled temporaries and the boxed locals. `awaiting` is the future the task
suspended on. The factory enqueues the task when it builds the future, so
`await f()` and `spawn f()` both see a pending task that the ready queue can
run.

`$state` and `$value` keep the PHASE 11.1 shape, so an existing `Future`-typed
value remains readable through `await`. `$task` is the resumable body;
`$waiters` are the tasks to enqueue when the future settles; `$handled` records
whether an `await` observed a rejection.

A rejected future carries an error value. `await` returns that error value, so
`isError(await f())` keeps working. 11.2.4b reports a rejection that no `await`
observed at the end of the script, and reports a deadlock when the ready queue
empties with a task still waiting.

### 3.2 Task frame

A task owns the state a suspended body needs:

```text
{
  "future":  <the future it settles>,
  "step":    <closure: frame -> status>,
  "pc":      <resume point>,
  "args":    <array of parameters>,
  "regs":    <array of saved registers>,
  "locals":  <array of cells>,
  "done":    false
}
```

`step` is generated by the compiler. It runs from `pc`, saves `regs`/`locals`
before returning a suspension status, and resumes at `pc` on the next call.
`locals` holds cells, so closures created before an `await` keep sharing the
same bindings after it.

### 3.3 Status values

`step` returns one of:

```text
{ "kind": "done",      "value": <payload> }
{ "kind": "suspended", "future": <awaited future> }
{ "kind": "failed",    "error": <error> }
```

The scheduler reads `kind`; the program never sees it.

## 4. Compiler lowering

The lowering is a compiler pass over the async proto. It runs before the
bytecode reaches the VM, the AOT lowerer or the WASM emitter, so no backend
needs to know that a function was async.

### 4.1 Factory

For `async fn f(a: int): T`, the compiler emits two protos:

1. **factory** — the value bound to `f`. It takes the declared parameters,
   creates the future map and the task frame, stores the body closure, and
   returns the future without calling the body.
2. **body** — the original body, rewritten as a step function. It takes the
   task frame as its only parameter and reads its arguments from `frame.args`.

`await f()` therefore sees a pending future; `spawn f()` only enqueues the
task. Calling `f()` and never awaiting it is a leaked pending task, not an
eager execution. The design keeps the existing rule that an async function is
a first-class value: `let g = f; await g(1)` still works.

### 4.2 Splitting at `await`

The body is split into basic blocks at each `await` expression. Each block gets
an integer resume id. The step function begins with a dispatch on `frame.pc`:

```text
if frame.pc == 0: goto block0
if frame.pc == 1: goto block1
...
```

An `await expr` lowers to:

```text
f = <expr>
status = $awaitProbe(f)          // ready? value or error
if status.ready:
  result = status.value          // continue the block
else:
  spill R0..Rn into frame.regs
  frame.pc = <next block id>
  return { kind: "suspended", future: f }
```

The state check is inline, not a helper: `GETTABLE state`, `EQ "fulfilled"`,
`EQ "rejected"` and the two conditional jumps, all opcodes the three engines
already implement. On the fulfilled path the payload replaces the future in the
result register; on the rejected path `panic(error)` raises the carried error;
on the pending path the spill runs.

The splitter does not need liveness data. Every temporary lives above a
fixed-size scratch window reserved at the bottom of the step frame, so the
pending path spills the whole range above the window (`frame.regs`) and the
dispatch restores it. Locals are boxed in one-element arrays (`frame.locals`),
so a local captured by a closure is the same cell before and after the await;
the dispatch restores the cells, and the closure keeps reading the same array.

### 4.3 Returns

Every `return` in the body becomes `return { kind: "done", value: <value> }`;
the scheduler writes the value into the future and wakes its waiters.

A body that falls off the end fulfills with `nil`, as today. A `return` inside
a `defer` or a loop is handled by the same rewrite; the splitter treats the
whole body as one control-flow graph, not as a linear statement list.

### 4.4 Top-level `await` (11.2.4a, done)

The root chunk is not an `async fn`, but the scheduler helpers are ordinary
globals, so a top-level `await` compiles to the same helper call as one inside
an async function: it drains the ready queue and re-reads the state. No task
frame wraps the chunk; the end-of-chunk `__oskel_async_drain` remains the
backstop for an `async fn main`.

The parser tells the top level from a function body with `functionDepth_`:
entering any function body (named function, method or lambda) increments it, and
a non-async body resets `asyncDepth_` to zero. `await` is accepted when
`asyncDepth_ > 0` or `functionDepth_ == 0`, so a non-async function nested in an
async one rejects it too. `spawn` and `yield` remain async-function-only. The
REPL entry point compiles its line through the same parser and emits the
prelude when the line mentions async.

## 5. Scheduler

A single ready queue of task frames, FIFO:

```text
spawn(task):
  if task.future.state == "pending" and not task.enqueued:
    ready.push(task)
  return task.future

await(f):
  if f.state != "pending": return f.value or f.error
  current = runningTask
  f.waiters.push(current)
  return suspend()

yield():
  ready.push(runningTask)
  return suspend()

run():
  while ready is not empty:
    task = ready.pop()
    runningTask = task
    status = task.step(task)
    if status.kind == "done": settle(task.future, status.value)
    else if status.kind == "failed": reject(task.future, status.error)
    else: register task as a waiter of status.future
  if runningTask still suspended: deadlock error
```

`settle(future, value)` moves every waiter from `future.waiters` to the ready
queue. `reject` stores the error in `future.error` and wakes the waiters; the
awaiting task receives the error value.

`await` on a pending future that has never been spawned starts it, so the
common `await f()` form does not require `spawn`. `spawn` is the explicit way
to start a task without awaiting it immediately.

### 5.1 11.2.2 implementation

The helpers are emitted as ordinary Oskel once per compilation session, the
first time a chunk contains async code (`compileAsyncPrelude`): `__oskel_async_settle`, `__oskel_async_reject`,
`__oskel_async_step`, `__oskel_async_spawn`, `__oskel_async_drain`,
`__oskel_async_await` and `__oskel_async_yield`. The factory enqueues its task;
`await` drains the queue when the future is pending, then re-reads the state;
`yield()` drains the queue and returns, so the current body continues rather
than suspending. The end of a top-level chunk calls `__oskel_async_drain`, which
is what lets `async fn main` run without a top-level `await`. A task that is
already running is never re-enqueued, so a cycle reports the deadlock message
instead of looping; the full waiter protocol is 11.2.3. The
helpers and the ready array are globals, so an imported module and the root
chunk share one scheduler.

## 6. AOT and WASM

No new opcode and no backend-specific suspension mechanism:

- The factory/body split is bytecode, so `lower.cpp` and `wasm.cpp` lower the
  same `CALL`, `RETURN`, `NEWTABLE`, `GETTABLE`, `SETTABLE` and jumps they
  already handle.
- The scheduler and `spawn`/`yield` are ordinary Oskel functions over maps and
  arrays, emitted into the program's prelude. They are not new builtins, so
  `check_builtin_parity` needs no exception.
- The splitter emits only `GETTABLE`/`EQ`/`JMP`/`SETTABLE`/`NEWTABLE` and the
  scheduler's ordinary calls, so the AOT lowerer and the WASM emitter treat a
  step like any other function.
- The freestanding, hosted and WASM images carry the same scheduler code. A
  program that never mentions `async` must keep its byte-for-byte image; the
  prelude functions are emitted once per compilation session, and only when a
  chunk mentions async.

The AOT backend's JIT is unaffected: the JIT accepts only integer-only protos
and falls back to the interpreter for everything else. Async bodies fall back
by construction.

## 7. Errors and limits

- `await` outside an async context remains a compile error.
- `await` on a non-`Future` remains a compile error; an unknown static type
  falls back to the runtime state check.
- A task that throws a runtime error rejects its future; the awaiting task
  receives the error value. A task with no waiter and a rejected future is
  reported at the end of `run()` as an unhandled rejection, not silently
  dropped.
- A cycle of pending futures (A awaits B, B awaits A) is a deadlock; `run()`
  raises a runtime error naming the stuck task rather than spinning.
- `async fn init` stays rejected; a constructor is called without `await`.
- `spawn` and `yield` are available only where a scheduler is running. In a
  synchronous chunk they are compile errors or raise a clear runtime error;
  the design chooses a compile error when the enclosing chunk is not async.

## 8. Opcode budget

**No new opcode.** The state machine, the probe and the scheduler use
`NEWTABLE`, `GETTABLE`, `SETTABLE`, `CALL`, `RETURN`, `MOVE`, `LOADK`, the
comparisons and the jumps. The budget stays at 39 active opcodes, so the
retirement ladder in `DEVELOPMENT.md` §3.3 is not touched.

If a later slice needs a scheduler yield point that cannot be a helper call,
the first candidate is a retirement, not a 41st opcode.

## 9. Slices

| Slice | Scope | Exit criterion |
|-------|-------|----------------|
| 11.2.1 | ✅ Compiler-enforced `Future` opacity; no scheduler yet | Direct indexing/slicing/iteration/member access on a `Future` is rejected; `tests/errors/async_future_*.oskl` |
| 11.2.2 | ✅ Task frame, factory/body split, `spawn`, `yield`, ready queue | A spawned task runs after the spawner reaches `await`; VM/AOT/WASM order matches |
| 11.2.3a | ✅ State-machine splitter: straight-line, `if`, `let`/`return`/expression awaits, `yield` | A task suspends at a pending future and resumes after it settles; interleaving order is asserted (`tests/129_async_suspend.oskl`) |
| 11.2.3b | ✅ Loops (`while`/`for`/`for-in`/`do-while`), `switch`, `defer`/`try` and ternary branches across a suspension | A loop may await and resume per iteration; `break`/`continue`/`return` work across it (`tests/130_async_suspend_b.oskl`) |
| 11.2.4a | ✅ Top-level `await` | A script or module may await at its top level; VM/AOT/WASM agree |
| 11.2.4b | ✅ Unhandled rejection, deadlock diagnostics | Stuck and unhandled cases have tests (`tests/errors/async_{unhandled_rejection,deadlock}.oskl`) |
| 11.2.5a | ✅ Runtime `Future` tag | `type(f) == "Future"` after an `any` erasure; indexing is rejected on VM/AOT/WASM |
| 11.2.5b | ✅ Cancellation (`cancel(f)`, `f.cancel()`) and the cooperative `sleep(ms)` | A cancelled task never runs, a waiter resumes with the cancellation value, and the timer keeps the queue turning on all three engines (`tests/71_async_cancel.oskl`, `tests/126_async_sleep.oskl`, `tests/native_build_async_cancel.oskl`) |
| 11.2.6a | ✅ Async lambdas, `then`/`catch` chaining, `joinAll`/`allFutures`/`race` | An async lambda may await; a chain flattens an async callback; join and race return the expected values on VM/AOT/WASM (`tests/127_async_surface.oskl`) |
| 11.2.6b | ✅ (foundation) Hosted POSIX TCP sockets in `std.internal.net` | The synchronous binding works on a hosted POSIX host (`tests/131_net_sockets.oskl`); driving it from the loop is 11.2.6d's read |
| 11.2.6c | ✅ Event loop: the drain loop parks in the host hook; `$wait(fds, timeoutMs)` covers the timer and descriptor readiness; `awaitReady(f, timeoutMs)` | A sleeping task costs no CPU (the step count proves it), a regular file reports readable, and VM/AOT agree (`tests/73_async_event_loop.oskl`, `tests/native_build_async_event_loop.oskl`); Windows waits on kernel handles and the WASM host parks the timer in `oskel.sleep` (`tests/native_build_async_event_loop_wasm.oskl`) |
| 11.2.6d | ✅ Asynchronous I/O: a socket read awaits instead of blocking | `std.internal.net_async.recvSome`/`recvExact` await `awaitReady` on the raw descriptor; the timeout, a two-piece reply and EOF pass on the VM and the hosted binary (`tests/134_net_async.oskl`); the bare-metal/wasm descriptor bindings remain open (BACKLOG §6 item 32) |

11.2.1 is deliberately separate: it fixes the opaque-value contract and gives
the scheduler a real `pending` state without requiring the control-flow
splitter. 11.2.2 can then schedule eager bodies; 11.2.3 adds the state machine
that makes `await` meaningful everywhere.

### 9.1 11.2.3 implementation: a resumable state machine

The splitter keeps the body as one proto and resumes it at an instruction
offset; it does not lower the body to continuation-passing style. The generated
step reserves an eight-register scratch window at the bottom of its frame and
jumps over the body to a `pc` dispatch:

- A body that can suspend boxes every local in a one-element array
  (`boxLocals_`), so a local is a cell on the VM, the AOT binary and WASM
  alike; `GETTABLE`/`SETTABLE` on that array are the read and the write, and a
  captured local is captured as the array itself.
- `await` checks the future's state inline. On the pending path the step
  spills every register above the scratch window plus the boxed locals into
  `frame.regs`/`frame.locals`, publishes `pc` and `awaiting`, and returns
  `{kind: "suspended", future: f}`. The scheduler parks the task in
  `future.waiters` and re-enqueues it when the future settles.
- The dispatch matches `pc`, restores the registers and the cells, writes the
  settled value into the await's own result register (so a call argument list
  stays contiguous) and jumps to the resume offset. A rejected future raises
  the carried error there.
- `yield` uses the same path with `{kind: "yielded"}` and resumes with nil;
  `try`'s error path wraps the error in a `done` status so the scheduler never
  reads an error as a status map.
- Because the resume point is an instruction offset, loops, `switch`, `defer`,
  `try` and a ternary branch need no special lowering: their jumps and their
  per-frame defer stack survive the spill like any other state.

The cost is one box per local in a suspending body and a spill of the live
register range at each suspension. In exchange there is no closure per
`await`, no AST rewriting and no evaluation-order hoisting, and every shape the
language accepts suspends. `tests/129_async_suspend.oskl` pins the straight-line
and `if` shapes; `tests/130_async_suspend_b.oskl` pins loops (including a
`continue`), `switch`, `defer`, `try`, a ternary and a closure per loop
iteration.

### 9.2 11.2.4b/11.2.5 implementation: diagnostics and the runtime tag

11.2.4b keeps two registries in the generated prelude. `__oskel_async_tasks`
holds every live task frame; `__oskel_async_finish` drains the ready queue and
then scans it: a task still `waiting` on a `pending` future cannot make
progress, so it reports `async deadlock: task '<name>' is waiting on a pending
Future that cannot run`. `__oskel_async_rejected` holds futures that settled
with an error; `await` marks a future handled before reading it, and the same
scan reports any future still unhandled as `async: unhandled rejection: <err>`.
Both are ordinary Oskel over the task and future maps, so the three engines
share them.

11.2.5 tags the future at construction with
`$setClass(future, "Future", {})`. The tag is a real class name, so `type(f)`
reports `"Future"` even after the static type is erased to `any`. The protocol
keys are `$`-prefixed, which keeps `state`, `value` and `error` out of the
ordinary member namespace; the scheduler reads and writes them through
`__oskel_async_get`/`__oskel_async_set`, which use the map accessors, and
`compileAwait` reads `$state`/`$value`/`$error` with constant keys. Indexing a
tagged future is rejected with the class-instance diagnostic on the VM, AOT and
WASM; the AOT and WASM `indexGet`/`indexSet` now check the class-name word so
they agree with the VM.

### 9.3 11.2.5b implementation: cancellation and the cooperative timer

Cancellation is cooperative, because the scheduler is single-threaded: a task
can be retired while it has not started or while it is suspended, never while
it runs. `__oskel_async_cancel(future)` does four things in this order, and the
order is the contract:

1. `type(future) != "Future"` is a `panic(error("cancel expects a Future"))`, so
   the helper is safe to call on any value.
2. A settled future returns `false` without touching anything, which makes
   cancelling idempotent.
3. The task is taken out of the ready queue (by `id`, because a task frame is a
   map and `==` on maps is structural), out of the waiters list of the future it
   suspended on (`task["awaiting"]`), and out of `__oskel_async_tasks`, so the
   deadlock scan ignores it.
4. `$handled` is set **before** `__oskel_async_settle(future, error("async task
   cancelled"))`. Settling with an error value means `await` observes it as a
   payload, exactly like a body that returns `error(...)`; marking it handled
   first means the end-of-script scan does not report a deliberate cancellation
   as an unhandled rejection.

Because the settlement happens in a state the compiler already understands
(`fulfilled` with an error value), `compileAwait`, the AOT backend and the WASM
backend need no change at all. `__oskel_async_step` gained one guard: after the
step returns, a future that is no longer `pending` discards the status it
returned, which is what makes a task that cancels itself terminate.

The two spellings share the helper. `cancel(future)` is a plain prelude
function, so a program can shadow it with its own `cancel` (the scheduler calls
`__oskel_async_cancel`). `f.cancel()` is a **bound closure the factory stores in
the future map**, created once by `__oskel_async_future_cancel(future)`. It is
written into the map *before* `$setClass` tags it, because indexing a class
instance is a runtime error; the compiler's opacity rule allows that one member
name and still rejects every other member, index, slice and iteration. Storing
the closure instead of binding one per read is what makes the method form work
whatever the static type of the receiver is -- including an `any` erasure --
and it is also why `f.cancel == f.cancel` is `true`, unlike `xs.push ==
xs.push`.

`sleep(ms)` is an `async fn` in the prelude:

```oskel
async fn sleep(ms: int): void {
  let until = clock() + ms / 1000.0;
  while (clock() < until) {
    yield();
  }
}
```

It is a timer, not a blocking call: each turn yields, so the ready queue keeps
draining, and the deadline is a boxed local that survives the suspension. There
is no event loop, so the wait burns CPU; a timer that does not spin needs a host
hook (and an event loop) on each engine, which is the I/O slice.

The wait is bounded by the resolution of `clock()`, not by the request: on
Windows the AOT handle is `QueryPerformanceCounter`, whose tick is precise, so
the park and the deadline comparison read the same clock. `tests/126_async_sleep.oskl`
still asserts that both sleepers wake, never which one wakes first.

### 9.4 11.2.6a implementation: async lambdas, chaining and combinators

The parser already had `LambdaExpr::isAsync`, and `compileLambda` already sent
an async lambda through the same factory/step pair as an `async fn`; 11.2.6a
connects the two. `parseUnary` recognises `async` when the following token
starts a lambda (`atLambda(1)`), `parseLambda` records the flag and opens an
async context for the body. A non-async lambda still resets the context, so
`await` cannot cross its boundary.

`then` and `catch` reuse the stored-closure shape of `cancel`: the factory
writes `__oskel_async_future_then($future)` and
`__oskel_async_future_catch($future)` into the future map before `$setClass`.
The closures call the prelude functions:

```oskel
async fn __oskel_async_then(future, cb) {
  let value = await future;
  if (isError(value)) return value;
  let result = cb(value);
  if (type(result) == "Future") return await result;
  return result;
}
```

`catch` is the same with the error test inverted. Flattening a returned future
keeps one future per link, so `f.then(g).then(h)` is a single chain. The
compiler's opacity rule allows `then` and `catch` next to `cancel`; the parser
accepts `catch` after a dot even though it is otherwise a keyword.

`joinAll` awaits each future in order and pushes the result, including an error
value. `allFutures` is the alias. `race` marks every input handled, calls
`__oskel_async_spawn` (idempotent), then yields until one state leaves
`pending`; it returns that payload and does not cancel the losers. The names
`join` and `all` are intentionally avoided: `import std.path.*` and
`import std.collections.*` already bind them, and a prelude global would shadow
the imported function at the call site.

### 9.5 11.2.6c implementation: the event loop

`sleep` used to spin: the task published nothing and yielded until `clock()`
reached its deadline, so the drain loop ran a step per clock read. The scheduler
now publishes a hint on the running task and the drain loop parks the process in
a host hook instead of running a task that is not due.

The hook is one compiler-private builtin, `$wait(fds, timeoutMs)`: it blocks
until one of the descriptors in `fds` is readable or `timeoutMs` elapses (-1
waits without a bound, 0 only polls) and answers a bool, "something became
ready". An empty descriptor set is the timer, so the same call is the sleep and
the I/O park -- while the scheduler is parked nothing else can make a task
ready, which is what makes the two halves one primitive. The answer is a bool
and not the ready handles because the drain loop only asks "may I run again",
and a bool keeps the AOT backend from allocating a result array inside a park.

Four pieces make it work:

1. **The hint.** `sleep` sets `deadline` and `awaitReady` sets `waitFds` on
   `__oskel_async_current` (the task whose step is running), immediately before
   each `yield`, because a step clears both at entry -- a task that stopped
   sleeping must not leave a past deadline behind.
2. **The decision.** `__oskel_async_ready_due` walks the *ready* queue, not the
   task table: a task that suspends on `yield` goes straight back into the ready
   queue (the splitter re-enqueues it), so "is anything ready" is the wrong
   question and running a task whose deadline is in the future is exactly the
   spin the loop removes. A task is due when its deadline has come, when its
   descriptor is readable, or when it has no hint at all (a fairness yield).
3. **The park.** When nothing is due, `drain` calls `$wait` with the union of
   the ready tasks' descriptors and the earliest deadline, then re-checks. The
   waiting task is the one that called in through `yield`, so it resumes when
   `$wait` returns and re-checks its own condition; nothing has to be
   re-enqueued.
4. **The host.** `Platform::waitReadable` (the VM) and `entry.wait` (the AOT
   backend) take the descriptor array, the count and the timeout, and answer how
   many became ready, or -1 when the target cannot wait on descriptors. Linux
   uses `poll(2)` in both modes; Windows uses `WaitForMultipleObjects` for the
   handles and `Sleep` for the timer (a disk handle is answered by
   `GetFileType`, and hosted maps the CRT descriptor with `_get_osfhandle`);
   bare metal keeps the monotonic spin and reports a descriptor set as a
   runtime error; the wasm module parks its timer in the `oskel.sleep` import
   and reports a descriptor set as unsupported.

`awaitReady(f, timeoutMs)` is the I/O half: it polls once, publishes the
descriptor as its hint and yields, so several readers share one `poll`. `f` is
a file handle or a raw descriptor (`int`); the latter is what lets a socket use
the same hook. A regular file is always readable, which is what made the path
testable before 11.2.6d; `std.internal.net_async` now awaits a socket and
`tests/134_net_async.oskl` exercises the timeout, a partial reply and EOF on the
VM and the hosted binary.

## 10. Tests

- `tests/125_async_scheduler.oskl` — `spawn`, `yield`, ready order, `await` on a
  settled future and an async `main`.
- `tests/129_async_suspend.oskl` — nested awaits in one expression, an await in
  an `if` branch, an await of an await, a local captured by a closure before
  the await and read after it, two waiters on one future, `yield` resuming
  with nil, awaits in a map and an array, side-effect order across a
  suspension, and the FIFO interleaving order.
- `tests/130_async_suspend_b.oskl` — the 11.2.3b shapes: `for`/`for-in`/
  `while`, a `continue` across a suspension, `switch`, `defer`, `try`, a
  ternary branch, two awaits in one expression, a method, and a closure per
  loop iteration.
- `tests/124_async_errors.oskl` — a rejected future, `isError(await f())`, a
  handled rejection, and the 11.2.5 `type(f) == "Future"` tag after an `any`
  erasure.
- `tests/71_async_cancel.oskl` — every row of the cancellation table: a future
  that never started, an enqueued one, a suspended one (with the waiter that
  observes the value), a settled one, the member read as a value through an
  `any` erasure, cancelling in a loop, `spawn` after a cancellation and a
  self-cancelling task.
- `tests/126_async_sleep.oskl` — a zero-length sleep, a cancelled sleeper, two
  sleepers keeping their own deadlines, and a spawned sleep.
- `tests/native_build_async_cancel.oskl` — the same surface without a clock
  reading, so the VM, the binary and the module must print identical lines.
- `tests/73_async_event_loop.oskl` — the 11.2.6c proof: two sleepers both run
  (the fixture awaits their futures and never asserts which wakes first, because
  an overshooting park leaves both due in one wake-up), the wall clock the sleep
  really waited, a step count below 40 for 80ms of sleeping (a spinning loop
  runs tens of thousands), a zero-length sleep that does not park, and the
  descriptor half through a real file handle.
- `tests/native_build_async_event_loop.oskl` — the same scheduler under
  `oskel build`, plus `awaitReady` on a real file handle: a regular file is
  always readable, so the descriptor marshalling is exercised without a device
  that is not ready yet.
- `tests/134_net_async.oskl` — the 11.2.6d socket half: `recvSome` times out on an
  idle descriptor, `recvExact` collects a reply written in two pieces, and EOF
  is a closed result; the VM and the hosted binary agree.
- `tests/native_build_async_event_loop_wasm.oskl` — the same deadline order in
  a WASM module. The runner requires at least 100ms of `oskel.sleep`, so a
  `$wait` that answers false and spins in the drain loop fails instead of
  merely printing the same lines.
- `tests/72_async_top_level.oskl` — `await` in a top-level `let`, `if` and
  loop, with the scheduler order asserted.
- `tests/native_build_async_top_level.oskl` — the 11.2.4a VM/AOT/WASM parity
  fixture.
- `tests/native_build_async_scheduler.oskl`, `tests/129_async_suspend.oskl` and
  `tests/130_async_suspend_b.oskl` (the `build_binary`/`build_wasm` cases) — the
  VM/AOT/WASM parity fixtures.
- `tests/errors/async_spawn_outside.oskl`, `async_yield_outside.oskl`,
  `async_spawn_non_future.oskl` — the 11.2.2 compile diagnostics;
  `async_await_nested_fn.oskl` pins the async-context reset in a non-async
  function; `async_await_in_lambda.oskl` keeps a non-async lambda from
  accepting `await`. `async_unhandled_rejection.oskl` and
  `async_deadlock.oskl` pin the 11.2.4b diagnostics;
  `async_future_any_index.oskl` pins the 11.2.5 tag against indexing an
  `any`-erased future. `tests/127_async_surface.oskl` covers the 11.2.6a async
  lambda and combinators.

Each parity fixture runs the same `-DOSKEL_ARGS` vector on the VM and the
compiled binary, as `tests/build_binary.cmake` already does.

## 11. Risks

- **Locals captured by closures.** The boxing makes this the critical
  invariant: a closure must capture the one-element array, not a snapshot, and
  the dispatch must restore that same array. The fixture awaits after creating
  a closure that reads a local, mutates the local after the await, and checks
  the closure sees the mutation.
- **Expression order.** The spill must preserve evaluation order: a left
  operand and earlier arguments run before the await, the rest after it. The
  fixture asserts the side-effect order (`1,3,2`).
- **`defer` and `try` across a suspension.** The defer stack and the `try`
  frame are per-call compiler state, so a suspension inside them resumes with
  the same stack; `try`'s error path returns a `done` status so the scheduler
  settles the future with the error. `tests/130_async_suspend_b.oskl` covers
  both.
- **Code size.** Every async body gets a dispatch prologue and a spill/restore
  path. A program with no async must not pay for it; the prelude is emitted
  only when the session contains an async proto.
- **WASM control flow.** The splitter emits many blocks and jumps; the WASM
  validator rejects an unbalanced block/loop, so the emitter's label discipline
  needs the same tests as the existing structured-control lowering.

## 12. Seven-point checklist for 11.2.1

- **Lexer:** no new token. `async` and `await` already exist.
- **AST:** no new node. `AwaitExpr`, `FnDeclStmt::isAsync` and the `Future`
  type name already exist; 11.2.1 only adds compiler checks.
- **Parser:** no new rule. The existing `asyncDepth_` guard stays; top-level
  await is 11.2.4a.
- **Bytecode:** no new opcode. Future construction is `NEWTABLE`/`SETTABLE`;
  state transitions are `GETTABLE`/`SETTABLE` and comparisons.
- **ASM mapping:** not applicable; no opcode is added.
- **VM:** no new value kind. The existing map operations implement the state;
  the compiler is the layer that makes the type opaque.
- **Compiler:** the `Future` type remains the call-site type; 11.2.1 adds the
  index/member checks that reject direct access to a `Future`-typed value and
  the state transitions. It adds no control-flow rewrite; 11.2.2 adds the
  factory/body split.
- **AOT/WASM:** no backend change. The value stays a map, so `AotValue` and the
  WASM tag set are untouched; the builtin parity gate covers any new helper.
  No suspension is lowered in 11.2.1.
- **Platforms:** Linux, Windows, macOS; VM, freestanding/hosted AOT and WASM.
  The fixtures run on every CTest platform, and the WASM fixture runs where
  Node is present.

11.2.1 followed this checklist. 11.2.5 later adds the class-name word to the
future map, so the AOT and WASM index helpers now check it; that is the only
backend change the async work needed after 11.2.1.
