# Ariadne CDCL design and implementation journal

## Initial architecture (2026-10-27)

Extracted `BooleanLiteral`, `CdclStatistics` and `CdclState` from
`ariadne-cps/smt` after its successful regressions. Kept original generic
unit propagation, reason-based implication trail, resolution and 1-UIP
logic without adding heuristics. The protected-state core is a reusable
base but is not a complete SAT solver yet.

The accompanying theory interface is deliberately minimal:
`check_partial(assignment)` returns `CONSISTENT`, `CONFLICT` with an
explanation clause, or `UNKNOWN`. Only a sound, theory-entailed and currently
falsified conflict can enter the learned clause database. UNKNOWN cannot
be converted to Boolean conflict; a provisional consistent result cannot
be taken as a numerical model certificate.

`validate_cdcl_theory_feedback` performs structural checks, not a proof.
A theory-specific complete-model certification and witness stays in SMT.
`CdclState` owns an immutable reference to the original clause database:
the caller must keep that database alive until the state is destroyed.

Dependencies: configuration + utility, optional python-common.
Unit tests exercise propagation, backtrack, learned clauses, typed literals
and theory-feedback validation. Benchmarks and independent installed C++/Python
tutorials are provided. All CI workflows follow the current Ariadne matrix.

## Complete Boolean search moved out of SMT (2026-10-27)

`CdclSolver` now owns the recursive decision search, theory conflict
integration, first-UIP learning, nonchronological backjumping and full-model
completion. It reuses the unchanged `CdclState` primitives. A caller may
supply a `CdclTheory` and a complete-assignment callback; pure SAT requires
neither. The completion callback returns `CERTIFIED` (valid witness),
`REJECTED` (proven infeasible) or `UNKNOWN` (inconclusive).
An UNKNOWN partial/complete check never produces a learned clause and cannot
be reported as UNSAT if the search finishes without a certified model.

The solver is single-shot: a second call raises `logic_error`; the original
clauses remain a borrowed, immutable reference and must outlive the solver.
New tests check SAT, UNSAT, zero-variable formulas, typed assignments,
explained conflicts, unknown results and completion callbacks.

### Complete assignments must consult the theory oracle (2026-10-27)

The initial common solver short-circuited at a complete Boolean assignment
before checking the attached theory oracle. This is incorrect for a general
CDCL(T) user because a theory conflict may be present even when every
Boolean variable has been assigned. The theory callback is now invoked
before the completion callback. A certified theory conflict can therefore
learn at the root level or trigger a backjump; UNKNOWN still cannot learn.
SMT's adapter can explicitly skip the duplicate complete theory-consistency
check because its completion callback performs full numeric certification.

### 2026-10-27 - Include the solver test in the build target

The new `test_cdcl_solver` executable was registered with CTest but omitted
from the `tests` custom target dependencies. The sanitizer workflow builds
only `tests`, so CTest found a registered test without a compiled executable.
The dependency list now includes all three C++ regression executables.
This is a build-graph correction, not a solver behavior change.

### 2026-10-27 - Fix nested backtracking and preserve root propagation

ThreadSanitizer exposed an unbounded recursive search in `test_cdcl_solver`
after the missing test target had been added to the build. The cause was an
architectural backtracking error in `CdclState::_backtrack_to_level`: a
decision-level marker records the *beginning* of that level, not the end.
Using `markers[level]` when returning to `level` also erased that level's
decision and propagations, so an ancestor could repeatedly choose the same
variable and eventually overflow the stack.

The rollback boundary is now `markers[level+1]` when moving from a higher
level to the requested lower level. This preserves all assignments at and below
the target level, including root unit propagations. Backtracking to the
current level is a no-op, and backtracking to a future level is rejected.

Targeted regressions cover nested levels, root propagation retention, and
exhaustive completion-callback rejection with exact leaf counts, rather than
merely accepting the absence of a crash. No recursion-depth limit, sanitizer
suppression or test weakening was introduced.

### 2026-10-27 - Normalize source headers

All CDCL C++ sources and headers now use the established full Ariadne GPL
license notice and Doxygen file banners, matching SMT's canonical header.
This formatting-only change does not affect solver semantics or test coverage.

### 2026-10-27 - Two-watched-literal event propagation

The initial fixed-point propagator re-scanned all original and learned
clauses for every new unit. It is replaced by two watched positions per
non-unit clause, with literal-indexed watchlists and an event cursor into
the implication trail. A newly falsified watched literal triggers only
its attached clauses; watchers move to a different non-false literal when
possible, otherwise detect a unit or report a conflict. Stable numeric
clause indices preserve implication reasons and 1-UIP resolution across
vector reallocations, and watchers need no modification on backtrack.

The initial clause database is checked once. A separate pending-clause
queue handles new Boolean and theory-learned clauses *after backjump*, when
a clause may already be unit under assignments that were propagated before
its insertion. The pending head is deliberately retained after a conflict
so an unprocessed clause cannot be lost. Root-level unit assignments,
conflict statistics, learned/theory reason statistics and UNKNOWN semantics
remain unchanged. The learned clause reduction mechanism is still only
candidate selection, so no watch-list removal or physical clause deletion
has been introduced.

Targeted tests verify watched-literal relocation, implication reasons,
learned theory-clause propagation after backjump, repeated literals,
tautologies and empty-clause conflicts. An additional independent
256-instance truth-table oracle checks generated small CNFs, statuses and
total SAT witnesses. The previous CDCL solver regressions remain intact.

The watch registration is deferred until the pending clause is checked
against its post-backjump assignment. This avoids watching two already
false literals of a freshly learned clause while its asserting literal is
unassigned. A regression verifies that a ternary conflict learned under a
fully falsifying assignment becomes unit after backjump, retaining the
correct reason and watching the newly available literal.

### 2026-10-27 - Fix repeated local identifier in watched-literal regression

The new `test_cdcl_state` scenario used `learned` for a second clause
index inside the same `main()` scope. Clang (with warnings as errors)
reported a redefinition before tests could execute. Renamed only the
new scenario's local index to `delayed_learned` and updated its assertions;
the test scenario and production propagation algorithm are unchanged.

### 2026-10-30 - Remove work with no effect from deferred clause reduction

Clause reduction remains deferred: exceeding the configured limit records
a reduction attempt but retains all learned clauses. The previous code
selected and sorted a local candidate vector and then discarded it without
changing any state or returning the candidates. That computation has been
removed; activity/generation tracking, protected queries, statistics, watches
and reason locks are preserved. A regression checks retention of old long
clauses as well as their continued propagation. No deletion policy has been
introduced as part of coverage work.

Two unreachable checks were also removed after establishing their invariants:
the state constructor already validates original literals before the solver
constructor body runs; and pending-clause conflict detection returns before
watch installation if every literal is false. Non-conflict theory feedback
has an empty explanation by construction through its private constructor and
public factories. Range errors and single-shot solve errors remain checked.

### 2026-11-03 - Migrate regression tests to Ariadne Testing

The four C++ regression executables now register eight independently reported
test methods through `ContextFixture` and `ARIADNE_TESTING_ADD_TEST`, with
no parameter variants. The two large CDCL solver/state methods retain their
original scenario ordering and shared in-method state. The Boolean literal
and theory tests retain three separate methods each.

All legacy test assertions and typed exception expectations use the shared
testing reporter; successful validation attempts now use explicit
`ARIADNE_TESTING_EXPECT_NO_THROW` checks. Scenario titles and comments are
attached as `ARIADNE_TESTING_NOTE` diagnostics instead of direct stdout.
The solver completion callbacks capture the fixture's `this` explicitly
so checks still contribute to the active case context. Neither the
production solver nor the truth-table differential oracle (256 generated
instances) was changed.

CTest runs with `--concise`. The direct testing dependency and the
utility, threading and configuration submodules are aligned to the shared
dependency commits; the complete C++ test target and Python bindings retain
their original build inclusion.

### 2026-12-12 - Independent parallel pure-CNF portfolio

The first parallel strategy is an opt-in portfolio using Threading's
`parallel_first_result` on a caller-supplied pool. Lane zero preserves the
original false-first, ascending decision order; other lanes alternate polarity
and rotate the starting variable. Every lane runs a complete solver with a
private implication trail, watched lists and learned-clause database, sharing
only the immutable input CNF. A definitive SAT or UNSAT result wins; cooperative
cancellation yields UNKNOWN and never establishes UNSAT. All lanes are joined
before returning. Winning-lane statistics are not aggregate portfolio work.
The original sequential solve and its theory callbacks remain unchanged by
default. Cancellation is checked between propagation/search steps, not inside
a propagation sweep. No clause sharing or theory parallelism is introduced.

The portfolio benchmark compares the existing sequential solver (lanes=0)
with one or more lanes on both SAT and UNSAT pigeonhole formulas. Pool creation
and CNF generation are outside timing; construction, solve, model extraction
and joining are inside timing. Verify every measured model outside timing.
No speedup is assumed. Further work includes structured and random CNF families,
aggregate work counters, cancellation latency and SMT worker-local theory state.

### 2026-12-12 - Duplicate-literal conflict analysis and watches

The new portfolio differential test exposed an existing CDCL bug under
AddressSanitizer in the one-lane path: first-UIP pivot search could advance
past the reverse end of the implication trail. Repeated occurrences of a
literal could make a single decision look like multiple current-level
literals. The initial conflict clause is now deduplicated before resolution,
and pivot search checks its end and reports an invariant violation rather than
reading outside the trail. The same issue revealed a propagation weakness:
watch initialization and relocation must select distinct literal values,
not just different positions. A repeated-only clause remains a unit clause.
Original CNF storage, clause indices and the portfolio test inputs are
unchanged. Targeted regressions cover duplicate initial watches, duplicate
relocation candidates, and a repeated-literal theory conflict with a single
current-level decision. This is a shared sequential CDCL correctness fix,
not a change to Threading or a relaxation of the differential oracle.

### 2026-12-12 - Initialize logging registry in the portfolio test

The zero-worker portfolio path completed, but the next pool construction
could throw LoggerNoThreadRegistryException: the solver test had not
initialized ThreadManager, unlike existing Threading tests and the CDCL
benchmark. Initialize it before the test runner and report the worker count
before each pool construction. Check actual pool size; retain both worker
configurations, the exact model assertion and the full differential oracle.
No solver or scheduler semantics are changed by this test harness fix.

### 2026-12-12 - Disjoint decision-prefix partitioning

User-reported Release-style timings on UNSAT pigeonhole cases with 6, 7 and
8 holes (21 samples, 3 warm-ups) did not show a reliable portfolio speedup.
For 8 holes median times were 10.169 ms sequential and 10.205, 10.722,
11.204, 11.498 ms at 1, 2, 4, 8 lanes respectively. The 6-hole baseline
had higher variability and almost identical minima to the one-lane run.
These are observations on one machine, not universal performance claims.

Introduce an opt-in partitioned solver. A fixed depth d defines 2^d
mutually exclusive and collectively exhaustive assignments to the first d
variables. Existing Threading first-result scheduling dynamically assigns
prefix indices to lanes. Each search adds its prefix as root unit clauses
in a private copy of the input CNF, so its learned clauses cannot leak to
other partitions. SAT cancels remaining work; UNSAT requires every prefix
to report UNSAT. An interrupted, incomplete exhaustion yields UNKNOWN.
There is no adaptive splitting, prefix simplification before scheduling,
clause sharing or theory integration yet. Copying clauses and restarting
learning per prefix are deliberate costs of this first implementation.

The existing pigeonhole benchmark now accepts --depth (0=portfolio,
positive=partitioned; lanes=0 remains the sequential baseline for any depth).
Compare multiple depths and lane counts, including one-lane partitioning
to distinguish changed search work from parallel speedup. Differential
and targeted tests check SAT witnesses, exhaustive UNSAT, empty formulas,
invalid depths and pre-cancellation. Existing portfolio tests are preserved.

### 2026-12-12 - Propagation-guided partition frontier

The second static-prefix experiment (21 samples) yielded median times of
5.330 ms at 8 lanes/depth 6 for 8 holes, versus 10.200 ms for the one-lane
portfolio, and 30.032 ms at 8 lanes/depth 7 for 9 holes, versus 48.904 ms.
The respective same-depth one-lane partition times were 22.905 and 129.505 ms.
Thus parallel speedups within the partitioned strategy were about 4.30x
and 4.31x, but overall speedups were 1.91x and 1.63x. At depth 8, times
increased again. These measurements do not separate scheduling, redundant
search, learning loss and processor effects. In this encoding the first
variables represent alternative holes for the same pigeon; most fixed
prefixes are immediately contradictory and the surviving prefixes have
unequal residual search spaces.

Add a third opt-in strategy: sequential construction of a disjoint frontier
with a user-specified target number of viable prefixes. Start with root unit
propagation; select the viable node with the most unassigned variables
(ties resolved by frontier order), split on its first unassigned variable,
copy its mutable propagation state for the second child, and propagate each
child. Discard refuted children, return a complete satisfying assignment
immediately, or continue until the target is reached. All children cover
exactly the parent's feasible assignments. The frontier contains no learned
clauses; it is not an adaptive work-stealing search tree. Release preparation
states before scheduling. Each scheduled CDCL solver reconstructs its prefix
as root units, with private learning. A SAT winner stops other jobs; UNSAT
requires all surviving prefixes to be proved UNSAT, or exhaustion during
preparation. Cancellation does not establish UNSAT by itself.

The benchmark retains --depth for fixed prefixes and adds --target for
propagation-guided prefixes (positive target requires depth=0 and lanes>0).
Preparation is included in total elapsed time and reported separately with
retained/pruned prefix and probe counts. Warm-ups are excluded from both
sets of statistics. The target is a maximum frontier size, not a guarantee
of equally costly partitions. The heuristic is not a measured cost model.
Compare targets 1, 4, 8, 16, 32, 64 with one and multiple lanes; compare
against the previous fixed-prefix measurements, including a fresh baseline.
No specific Pigeonhole symmetry rule is built into the algorithm. Tests retain
all previous cases and add truth-table comparisons, preparation SAT/UNSAT,
non-power-of-two target, exhaustive scheduled UNSAT and pre-cancellation.

### 2026-12-12 - Adaptive benchmark and aggregate work instrumentation

The adaptive benchmark (21 measured samples, 3 warm-ups, UNSAT pigeonhole)
showed best median wall times of 4.089 ms (8 holes, 8 lanes, target 8)
and 28.948 ms (9 holes, 8 lanes, target 16), versus respective one-lane
portfolio times of 10.115 and 48.361 ms: overall speedups of 2.47x and
1.67x. The previous best static times, from a separate session, were
5.330 and 30.032 ms. One-lane adaptive times at the same targets were
21.738 and 160.366 ms, giving within-strategy speedups of 5.32x and 5.54x.
Preparation took 39.5 and 106.5 us, below 1% of total wall time in both
best configurations. Across the tested targets all retained counts equaled
the target, pruned counts were zero and probe counts were 2*target-1:
branching only on unassigned variables avoided the trivial incompatible
fixed prefixes. This does not imply that propagation prunes no work;
it avoids branching on already implied values. Larger frontiers increased
single-lane elapsed time and did not improve the best parallel results.

The elapsed times do not establish how much extra work comes from learning
loss, duplicated propagation, construction or imbalanced search. Before
adding clause sharing, add opt-in aggregate work diagnostics across every
started search, including cancelled portfolio/partition jobs. Count searches,
statuses, decisions, propagations, conflicts and learned clauses; measure
summed construction time (including prefix CNF copying), summed search time
and longest combined job. The summed durations are elapsed job times, not
CPU times, and do not include adaptive preparation or destruction/model
extraction. The longest job is not the maximum total load per worker.
No clock calls or locking occur in uninstrumented jobs. Updates are serialized
once per job, not per conflict. Preserve existing winner-only statistics.
The benchmark --work 1 reports medians of aggregate diagnostics over measured
samples, excluding warm-ups; --work 0 preserves ordinary timing. Tests verify
aggregation, reset, single-lane consistency and pre-cancellation.

Next experiment: selective clause sharing, with particular care for clauses
learned under root-unit assumptions. A local learned clause C in a prefix P
is not generally implied by the original formula F; only (not P or C) is
necessarily implied by F. A shared clause must be globally justified, not
merely short in the restricted CNF. Do not export unguarded local clauses.

### 2026-12-12 - Aggregate work results and proof-filtered clause exchange

The instrumented UNSAT experiments confirmed that adaptive target 8, compared
with the one-lane portfolio, raises decisions from 1792 to 7987 (8 holes)
and 4608 to 25437 (9 holes), propagations from 18761 to 58283 and 52571 to
187814, and conflicts from 770 to 4109 and 1794 to 11829. At eight lanes
median wall times were 4.251 and 27.998 ms; the longest jobs took 4.163 and
27.876 ms. Cumulative construction took 0.104 and 0.124 ms, preparation
0.049 and 0.054 ms. Thus extra logical search and a dominant partition are
clear limitations, not prefix construction. These counts establish extra
work, not its complete causal attribution. Target 16 increased counts further.

Introduce optional exchange of short globally derived clauses, disabled by
default (--share 0). An invocation-local append-only log holds up to 4096
unique clauses, filtered by literal count and deduplicated by sorted DIMACS
keys. In a restricted formula only the original CNF prefix is globally valid;
local root units are not. During conflict analysis, optionally record the
initial conflict and all resolution reasons. A learned clause is globally
valid iff all proof sources have global provenance (original CNF, certified
previous learned clause, or import). This is a conservative inductive proof
filter: local sources disqualify a clause, even if independently entailed.
Root literals are retained by the existing resolution procedure. Do not
merely append all prefix guards: these would be trivially satisfied in other
disjoint partitions. No root conflict is exported. Import at root only,
including at solver startup; this avoids losing units on non-root backtracks.
The strategy does not force restarts, so a long subtree may receive few
imports. Mutex-protected log operations do not mutate another solver's
state. All three parallel strategies use the same mechanism, with the same
original clause ordering and assumptions as before.

Work diagnostics now distinguish local learned clauses from imports, and
report unique publications, actual imports and short clauses rejected for
local provenance. CdclStatistics.learned_clauses still counts insertions
including imports. Tests exercise sharing with truth-table differential
oracles, a negative UNSAT prefix followed by a positive SAT prefix, and
transfer of a global unit between disjoint prefixes. No theory sharing or
mid-search work splitting is introduced. Compare --share 0,2,4,8 with
--work 1; shorter clauses need not be more useful and exchange costs are
part of elapsed time. The bounded log and root-only imports are experimental
policy choices, not a claim of optimal performance.

### 2026-12-12 - Clause exchange experiment and GCC shadow diagnostic

Adaptive UNSAT pigeonhole measurements (11 samples, 3 warm-ups, 48
configurations) showed identical logical work counters at fixed hole count
and target across all tested lane counts and shared widths 0, 2, 4, 8.
With eight lanes and target 8, median wall times for widths 0, 2, 4, 8
were respectively 4.188, 4.337, 4.238, 4.362 ms (8 holes) and
28.780, 29.135, 29.973, 29.169 ms (9 holes). At width 8 the respective
publication/import counts were 48/302 and 1/7. No eligible short clause
was rejected for local provenance in these experiments. Target 16 also
showed no logical work reduction. Keep sharing disabled by default; the
result does not establish that exchange is useless for other CNFs or
import policies. Prioritize dynamic splitting of dominant search jobs
and a broader benchmark suite.

GCC 13 with -Wshadow -Werror rejects the nested job timer named start
because the enclosing adaptive preparation timer has the same name.
Rename the outer timer to preparation_start and update its elapsed-time
expression. No timing boundaries, solver semantics, compiler flags or
test expectations change.

### 2026-12-12 - Demand-driven donation with local exclusions

The corrected clause-exchange commit passed Ubuntu (including GCC 13),
macOS, Windows, Sanitizers and Coverage; Format is left to apply-format.
The prior measurements identify a dominant job rather than setup costs as
the wall-time limit. Introduce a separate opt-in dynamic strategy starting
with one CNF job and a bounded number of long-lived Threading lanes.

When running plus queued jobs are fewer than available lanes, a solver at
a new decision point may donate the cube consisting of current non-root
decision literals and the opposite polarity of the next variable. The
recipient owns a copy of the donor's current original and learned clauses
(including older exclusions), plus root units for this cube. The donor
retains its learning, returns to root, adds the complement of the cube as
a permanent local exclusion, and unwinds all recursion frames before
resuming. A successful donation partitions the donor's remaining *model
space* R into R intersect cube and R intersect not cube. Previous learning
remains valid by strengthening; previously explored UNSAT regions can be
revisited after restart. A recipient inherits useful learning without
assuming that any local exclusion is globally entailed. Do not mix this
strategy with the cross-partition clause exchange. Exclusions are stored
through the ordinary watched-clause mechanism but are not counted as logical
learning in aggregate work diagnostics. This implementation relies on the
current retention of learned clauses; a future deletion policy must never
delete local exclusions.

The queue is invocation-local; only a solver's owning lane reads or changes
its state. A mutex serializes claims, donations and completion accounting;
a relaxed atomic demand hint avoids taking the mutex when no work is needed.
Idle lanes wait on a condition variable and wake on donation, exhaustion or
stop; cancellation callbacks acquire the queue mutex to avoid lost wakeups.
Threading parallel_first_result supplies the lanes, cooperative cancellation,
exception propagation and join. SAT is published as usual; UNSAT requires
all 1+donations final job regions to report UNSAT. Pre-cancellation or partial
exhaustion cannot report UNSAT. A bounded donation budget prevents uncontrolled
growth. No pre-built frontier or dedicated additional thread pool is used.

The first heuristic splits the current decision node, not an arbitrary
shallow ancestor, and restarts the donor rather than resuming a serialized
continuation. It may create tiny or uneven jobs, revisit search, and copy a
large learned database while holding the queue mutex. These are explicit
experimental tradeoffs. Copied clauses are charged to the donor search time;
recipient construction counts only subsequent solver construction. Record
actual donations and inherited clause counts alongside previous counters.
Benchmark --donate N enables dynamic splitting with maximum N donations
(positive N requires lanes>0 and depth=target=share=0). Zero keeps previous
strategies. Tests cover truth-table differential checks, SAT only in a
donated branch, complete UNSAT, donation limits, no-worker execution, empty
CNF, cancellation and exception wake-up. Existing tests remain intact.

### 2026-12-12 - Dynamic donation measurements and broader benchmark suite

The donation benchmark passed all functional CI jobs and sanitizers (Format
excluded). At eight lanes and a limit of eight donations, UNSAT pigeonhole
wall-time medians were 4.517 and 29.051 ms (8 and 9 holes), compared with
one-lane portfolio 10.181 and 49.400 ms. These are not improvements over
the best adaptive results from previous sessions (4.089 and 27.998 ms).
At 9 holes and four lanes, limit eight, the longest job still occupied
48.217 of 48.253 ms despite only 9074 conflicts versus 11829 for adaptive
target eight. Larger donation limits increased inherited clauses without
a reliable wall-time benefit. The results are specific to pigeonhole and
do not justify choosing a global default strategy.

Broaden the existing benchmark, preserving its old defaults and CLI.
The family axis selects pigeonhole, tseitin, planted, random, or dimacs;
the legacy holes axis represents instance size, and seed controls synthetic
generation. Tseitin uses a cycle plus a matching (2*size vertices, 3*size
edge variables, 8*size clauses); one flipped charge guarantees UNSAT.
Planted 3-SAT repairs unsatisfied random clauses to guarantee a witness.
Random 3-SAT has distinct variables per clause, at densities 4.0 and
approximately 4.3; its verdict is not fixed in advance. The seeded generators
are reproducible but not uniformly sampled from all possible cubic graphs
or all planted formulas. Plain DIMACS files allow externally sourced CNFs
with supplied expected verdicts or a cached untimed sequential reference.
Unlabelled reference UNSAT is a differential check, not an independent
certificate; tables mark these verdicts (ref). All SAT results are checked
against the original CNF. No generator, parser, or reference search is
included in measured time. Explicitly compare SAT and UNSAT, multiple
seeds, multiple sizes and families before selecting defaults; do not
aggregate medians across instances as though they were repeated samples
of the same problem. Small independent exhaustive tests validate Tseitin
parity, planted SAT and parser behavior. No production solver changes.

### 2026-12-12 - Calibration beyond pigeonhole and cooperative deadlines

The broader benchmark commit passed all functional CI jobs, sanitizers and
coverage (Format excluded). Sequential Tseitin UNSAT medians (ms) for seeds
1,2,3 were 1.145/0.133/0.136 at size 8, 1.462/3.756/10.491 at 12, and
45.127/79.674/254.033 at 16; SAT variants took under 25 us. Random 3-SAT at
100 variables took 22.214/34.761/88.348 ms, at 125 took
313.680/419.252/110.558 ms, and at 150 took 413.829/480.457/2075.186 ms.
Only the last instance was SAT (validated witness); the other eight UNSAT
labels were sequential references. At 150 seed 3 there were 54950 conflicts
and 82280 decisions. Planted calibration at 100/150/200 was reported still
running after several minutes; no completed timings were supplied. Large
learned databases and increasing per-conflict cost are an additional
possible sequential bottleneck, not proof of the cause of the long run.

Add benchmark-only --timeout-ms (default 0, unlimited) to all strategies
and the untimed reference search. The watchdog uses a standard thread and
steady-clock deadline to request stop, not to interrupt or kill a solver.
It is created outside the timed operation, disarmed and joined during
verification; its scheduling and cooperative checks can affect timings.
The deadline includes construction, and actual elapsed time can exceed it
until the solver reaches a cancellation point and all workers join.
If a run returns UNKNOWN with a requested stop, abort that configuration
at its first timeout (including warmups); report it separately, with the
number of completed measured samples, rather than calculating a biased
median from successful samples or treating a timeout as UNSAT. Continue
with the remaining matrix. Other UNKNOWN results remain errors. A
conclusive result is accepted if it wins the race against cancellation.
A reference timeout is cached per instance and timeout; still attempt the
configured strategy and validate SAT witnesses. Without a reference verdict,
subsequent conclusive results must agree with the first observed verdict;
mark UNSAT as unverified, not independently established. The zero-timeout
path creates no watchdog thread and preserves the existing solver calls.
No production solver or Threading changes. Unit tests cover the watchdog,
disarm, cancellation and unlimited operation.

### 2026-12-12 - Parallel Tseitin comparison

Three experiments (54 portfolio, 72 adaptive and 36 dynamic configurations;
11 samples and 3 warm-ups each) cover sizes 12 and 16, seeds 1,2,3, all
UNSAT. One-lane portfolio without exchange is the per-instance reference.
Best observed medians in ms (baseline / portfolio / adaptive / dynamic):
12/1: 1.491 / 0.496 / 0.341 / 0.564;
12/2: 2.805 / 1.021 / 0.562 / 1.057;
12/3: 10.233 / 3.223 / 1.296 / 2.591;
16/1: 45.552 / 16.822 / 5.341 / 13.755;
16/2: 80.152 / 28.242 / 4.650 / 11.900;
16/3: 261.650 / 74.639 / 22.492 / 61.477.
These are per-instance tuned configurations, not held-out predictions.
The adaptive strategy without exchange had the best observed time for
all six instances; fixed eight-lane target eight was also competitive
across the whole set. Sharing width four improved all twelve paired
parallel portfolio configurations, whereas adaptive sharing generally
increased wall time. This is an important counterexample to the
pigeonhole-only observations. At size 16 seed 2, the best adaptive
configuration achieved an overall 17.24x speedup on eight lanes;
this is not pure parallel efficiency, since partitioning changes
the search and its per-conflict cost. Do not select a global default
until SAT and additional families have been compared.

### 2026-12-12 - Initial industrial DIMACS calibration

SATLIB circuit fault analysis instance ssa0432-003.cnf (expected UNSAT)
completed with a one-lane median of 4.983 ms and MAD 0.218 ms, five
samples and two warm-ups. It required 876 decisions, 19397 propagations,
385 conflicts and 384 learned clauses. The supplied expected verdict
matched. This validates the initial real-input benchmark path on this
instance, not general industrial performance. Compare further SAT and
UNSAT circuit instances using the deadline; keep per-instance results
and report completion rates separately from speedups.

### 2026-12-12 - Bounded planted, industrial and parallel random experiments

The timeout commit passed Ubuntu, macOS, Windows, Sanitizers and Coverage;
Format remains for apply-format. The watchdog behaved as intended: planted
200 seed 2 timed out during warm-up, no timing summary was emitted, and
seed 3 completed. At the 3000 ms cooperative deadline, planted completed
14/15 configurations, all known SAT. Medians in ms for seeds 1,2,3:
80: 2.579/2.110/1.346; 100: 2.720/13.444/5.901;
125: 72.694/65.010/0.301; 150: 100.145/7.365/2854.481;
200: 277.567/timeout/2298.194. The hard 150/3 and 200/3 instances had
67360 and 56448 conflicts respectively. Retain the timed-out instance
when comparing completion rates; do not impute a 3000 ms measured runtime.

Industrial calibration with the same deadline completed three of five
SATLIB circuit instances: ssa7552-038 SAT 0.469 ms, ssa7552-158 SAT
0.433 ms, ssa0432-003 UNSAT 4.511 ms. Both ssa2670-141 and ssa2670-130
(expected UNSAT) timed out during warm-up. These two are useful tests of
whether parallel search can solve an instance within the same budget.

Random 3-SAT, density approximately 4.3, sizes 100/125/150, seeds 1..3:
all 126 configurations (54 portfolio, 36 adaptive, 36 dynamic) completed
with 5 samples and 2 warm-ups, 3000 ms limit. Eight instances were UNSAT
(sequential reference) and 150/3 SAT (validated witness). Best median
milliseconds per instance (one-lane share 0 baseline / portfolio / adaptive
/ dynamic):
100/1 22.064/9.093/4.761/10.061;
100/2 35.230/8.683/5.603/15.407;
100/3 90.628/32.076/14.853/53.791;
125/1 315.650/110.427/41.243/128.430;
125/2 408.313/147.807/68.263/221.824;
125/3 105.444/50.432/42.609/58.603;
150/1 412.482/102.983/48.517/131.758;
150/2 496.787/156.859/60.573/247.903;
150/3 2084.889/23.150/35.132/71.212.
Fixed-configuration geometric mean speedups over eight UNSAT instances:
portfolio four lanes share 0/4 = 1.091/2.275, eight lanes = 1.215/2.956;
adaptive four lanes target 8/16 = 3.537/3.969, eight lanes = 4.207/5.580;
dynamic four lanes donation limit 8/32 = 2.086/2.086, eight lanes =
2.043/2.065. Portfolio width four improved all 16 paired parallel UNSAT
configurations (2.085x geometric mean at four lanes, 2.434x at eight).
For the single SAT instance 150/3, four-lane portfolio without sharing
achieved 90.06x overall speedup; adaptive four lanes target eight 59.35x;
dynamic four lanes limit 32 29.28x. This is a search-order effect rather
than an estimate of hardware scaling. A single SAT instance does not
establish a SAT-wide strategy ranking. The adaptive strategy achieved
the best observed time for all eight UNSAT instances. Next compare
planted SAT and all five industrial cases, including timeouts. Do not
choose strategies based on the unknown true SAT/UNSAT result in a
production solver. Keep separate strategies available; defer automatic
selection or a mixed portfolio until more representative measurements.

### 2026-12-12 - Parallel planted and industrial comparison

All 90 planted SAT configurations (36 portfolio, 36 adaptive, 18 dynamic)
completed with five samples, two warm-ups and 3000 ms deadline. The nine
instances are sizes 125,150,200, seeds 1..3. Best median milliseconds
per instance (prior one-lane baseline / portfolio / adaptive / dynamic):
125/1 72.694/1.490/0.398/1.540;
125/2 65.010/5.501/2.191/21.540;
125/3 0.301/0.391/0.446/0.415;
150/1 100.145/8.025/7.345/23.257;
150/2 7.365/8.155/7.918/2.914;
150/3 2854.481/141.313/16.443/75.437;
200/1 277.567/287.172/113.316/113.790;
200/2 timeout/134.835/107.553/340.617;
200/3 2298.194/847.899/374.699/1064.562.
Adaptive wins seven of nine among parallel strategies. Fixed-configuration
geometric mean speedups on the eight instances with measured baseline:
portfolio four lanes share 0/4 = 2.817/2.743, eight lanes = 4.505/4.345;
adaptive four lanes target 8/16 = 3.049/3.459, eight lanes = 7.571/5.396;
dynamic four/eight lanes donation limit eight = 3.652/4.362.
The missing baseline is excluded from all geometric means, but all
strategies solved it within the deadline. The best adaptive median is
107.553 ms, a budget-to-median ratio of 27.89, not an observed speedup.
The maximum measured overall speedup is 182.8x on 125/1; search order
rather than hardware scaling dominates such values. Portfolio share
width four slowed all 18 paired planted configurations (geometric mean
time increase 2.94%); median imported count is zero in all 18 despite
publication. Root-only imports may explain this observation.

Industrial DIMACS: 30/50 configurations completed. Both difficult
ssa2670-141 and ssa2670-130 timed out in warm-up in all ten tested
parallel configurations per instance, as in the one-lane calibration.
Best median milliseconds (baseline / portfolio / adaptive / dynamic):
ssa7552-038 SAT 0.469/0.624/1.271/0.730;
ssa7552-158 SAT 0.433/0.353/1.001/0.567;
ssa0432-003 UNSAT 4.511/1.152/2.829/3.599.
For ssa7552-038, adaptive preparation alone took 0.746--1.322 ms,
more than the complete one-lane solve. This suggests an opportunity
to avoid eager partition preparation on easy large formulas. No
timeout duration is used as a successful runtime.

The planted results invalidate a general SAT preference for portfolio
inferred from the single random SAT example. Adaptive is the strongest
current synthetic strategy across both outcomes; portfolio is strongest
on the three completed industrial instances among tested parallel
strategies. These are small, parameter-tuned sets, not a held-out
validation suite. Retain all strategies for controlled comparison.
Next design an opt-in hybrid with a fixed global lane budget: full-CNF
portfolio lanes concurrently with disjoint adaptive partitions, a
single cancellation/termination policy, no nested oversubscription,
and independently attributable counters. Keep exchange restricted to
the portfolio group initially. Consider delayed activation of expensive
partition preparation as a separate experiment, not an assumption
about SAT/UNSAT. Independently address the sequential bottleneck
through profiling and sound learned-clause retention/reduction,
branching and restart experiments before drawing industrial conclusions.
The two unresolved industrial instances remain in future completion-rate
comparisons; a larger budget may be useful for calibration, but does not
replace algorithmic improvement. No solver changes in this entry.

### 2026-12-12 - Controlled CDCL(T) benchmark before neural integration

The intended SMT application is bounded smooth neural certificates (FOSSIL
barriers and CARe residuals), not merely CNF search. Existing pure-CNF
parallel entry points cannot take a theory oracle. Introduce a separate
sequential benchmark_cdcl_theory before extending those APIs. The finite
theory is a two-dimensional integer grid and seeded exact quadratic atoms
over shared coordinates, with a 3-CNF over their truth values. A planted
variant repairs clauses at a known point; the random variant has no
predetermined verdict. Direct enumeration of the formula at grid points
outside timing establishes an independent reference. The grid is a
finite abstraction workload, not an approximation or certification of
continuous-real neural expressions. Vary grid side and atom count; actual
predicate evaluations, not sleeps, determine oracle cost.

Eager checking scans for a point matching each partial assignment; lazy
checking scans only at complete assignments. Failure yields the negation
of all assigned literals, a sound but not necessarily minimal theory
clause. Consistency alone does not certify completion: the complete
callback requires the point found by the exact oracle. SAT is rechecked
against the original formula and assignment; tests compare the oracle
path to direct enumeration and check contradictory identical atoms.
A benchmark-local watchdog interrupts by throwing a private non-conflict
signal at theory callback/row boundaries, never reporting UNSAT on
timeout. Reference enumeration is finite and outside the watchdog.
Report medians of theory calls, scans, points, evaluations, conflicts,
Boolean decisions/conflicts, theory clauses, and scan time. No production
CDCL changes, no parallel theory solver yet; this is a baseline to guide
the design of independent per-lane theory ownership, cancellation and
sound theory-clause exchange. Use real SMT Barr3 Boolean queries to
validate external relevance before selecting a parallel strategy.
