# Fuzz targets

Every decoder of bytes someone else wrote has a fuzz target (pp-specs cpp-source-layout CS027, § 15), beside its
module's tests in `src/<module>/fuzz/`. They are built by pp-cpp-common's `pp_fuzz_target()` (its `docs/FUZZ.md`):
in the fuzz build (`-DPP_FUZZ=ON`, clang, the sanitizers) each runs its seeds and then a fixed number of inputs from a
fixed seed; in every other build, on every platform, each replays its seeds as a test (`fuzz.pp_ledger_fuzz_<target>`,
label `fuzz`). CI's `sanitizers` job is the fuzz build.

Each target checks that no input crashes, trips a sanitizer, hangs or asks for more memory than the input warrants,
and that what decodes encodes back the same: the encoder's bytes decode and encode back to themselves
(`src/testing/FuzzChecks.h`).

```sh
flags="-fsanitize=address,undefined,fuzzer-no-link -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
CC=clang CXX=clang++ cmake -S . -B build-fuzz -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DPP_LEDGER_BUILD_TESTS=ON \
  -DPP_FUZZ=ON -DCMAKE_C_FLAGS="$flags" -DCMAKE_CXX_FLAGS="$flags"
cmake --build build-fuzz --target pp_fuzz_targets
ctest --test-dir build-fuzz -L fuzz --output-on-failure
```

A longer search: `PP_FUZZ_SEARCH_SECONDS=<n> ctest --test-dir build-fuzz -L fuzz`, each target from a new seed.

## Decoders and targets

First what any peer can send a node, then what a program reads from a caller, then what a client reads from the
nodes it asks.

| Who sends it | Decoder | Target |
|---|---|---|
| Any peer | `Client::peekRequestType`, `utl::binaryUnpack<Client::Request>` (`Server::serveRequest`), `Client::withRemainingDeadline`; then the payload by the request's type, as its handler reads it: an id (`uint64`), a domain, `TxGetByWalletRequest`, `ProducerStatsRequest`, `TransfersToRequest`, `TxGetByIndexRequest`, a registration's `Meta`, a record, a block, equivocation evidence | `request` (`src/client/fuzz`) |
| Any peer (`EQUIVOCATION_ADD`) | `Client::Equivocation::ltsFromString`, `Client::Equivocation::of` | `equivocation` (`src/client/fuzz`) |
| Any client (`TX_ADD`), any block | `utl::binaryUnpack<Ledger::Record>`, `Ledger::Record::decode` (each transaction type) | `record` (`src/ledger/fuzz`) |
| A peer (`BLOCK_ADD`), an upstream node | `Ledger::ChainNode::ltsFromString` (`RawBlock`, `Block::ltsFromString`), each record's `decode` | `block` (`src/ledger/fuzz`) |
| Any client, in a record's meta | `UserAccount`, `AccountRecoveryAction`, `RecoveryAnnouncement`, `BeaconCertificate`, `GenesisAccountMeta` (`ltsFromString`), `EndUserTxHandler::WrittenOff`; the first byte picks the decoder | `tx_meta` (`src/chain/fuzz`) |
| Any node a client asks | `replies::parseResponse` (`src/client/Replies.h`, what `Client` reads replies with), then each reply: `parseBeaconState` (its signed tip, certificate, evidence, recovery status, rewind report), a health `Meta`, `parseMinerList`, `parseCalibration`, `parseBlock`, `parseTipReply`, the proofs (`AuthorityProof`, `AccountProof`, `DomainProof`), `ProducerStatsResponse`, `TransfersToResponse`, `TxGetByWalletResponse`, `TX_PULL`'s records; the first byte picks the reply | `reply` (`src/client/fuzz`) |
| Any caller, in a program call's arguments | The shared formats: `Authorization`, `owned::ListOpening`, `owned::Ids`, `owned::PurposeOpening`, `owned::Consent`, `Statement`, `Path` (`decode`); the first byte picks the decoder | `formats` (`src/program/fuzz`) |
| Any caller, in a program's creation or call | Each built-in program's `Params`, `Terms` and call arguments (series, bond, challenge, distribution, vault: `decode`); the first byte picks the decoder | `programs` (`src/program/fuzz`) |

The programs' decoders are listed once, in `src/program/fuzz/FormatDecoders.h` (the shared formats alone, held to
their library's includes by `check_includes.sh`) and `ProgramDecoders.h`: a decoder added there is fuzzed and seeded.

Still to come: the node's own files (its ledger, state and evidence), and the proofs' checks
(`src/chain/ClientVerify`).

## Seeds

`src/<module>/fuzz/seeds/<target>/`, one input per file. They are made from code: `seeds_test.cpp` beside the targets
makes each and checks the committed file holds exactly those bytes, so a format change fails the test
(`FuzzSeeds.*`) until they are made again:

```sh
PP_LEDGER_WRITE_FUZZ_SEEDS=1 ctest --test-dir <build> -R FuzzSeeds
```

An input kept after a fault goes in the same directory, named for what it found, and stays; the seeds test leaves
files it does not make alone. Seed files are bytes (`.gitattributes`: `-text`).
