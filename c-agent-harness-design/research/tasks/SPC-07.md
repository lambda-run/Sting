# SPC-07 Bind benchmark and demo claims to evidence.

Status: researched design proposal; implementation and acceptance remain open. Part of [SPC dossier](../11-executable-specifications.md). [All tasks](../task-index.md).

## Original obligation

Attach raw measurements, workload revisions, profiles, failures and limits to each public claim.

**Original acceptance:** No footprint, throughput, build-speed, security or recovery claim exceeds its demonstrated configuration.

## Separate research pass

Search query issued for this task: `How to Lie with Statistics Benchmarking Systems Hoefler Belli 2015 scientific benchmarking paper`.

Research basis: [P16 Resource Containers: A New Facility for Resource Management in Server Systems](../reading-ledger.md#p16); [P30 Scientific Benchmarking of Parallel Computing Systems: Twelve Ways to Tell the Masses When Reporting Performance Results](../reading-ledger.md#p30). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Make benchmark and demo claims queryable evidence objects with precise scope and reproducible inputs.

## Concrete mechanism

Record source/build revision, compiler/toolchain, dependency closure, hardware/host profile, isolation mode, workload and dataset digests, concurrency, warm/cold state, model/provider latency and cost treatment, repetitions, raw measurements, failures, and analysis script. Measure core runtime, language workers, database, browser, and microVM costs separately and together. Define throughput as accepted useful work, alongside conflict/retry overhead, rather than raw actor messages only.

## Failure fixtures and acceptance work

Prepare browser, footprint, concurrency, build-time, and recovery demo gates with no invented target results. Report distributions and tails, not only averages. 'Zero dependency' needs a declared packaging profile; 'impossible to break' is not an evidence-supported security or recovery claim.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

