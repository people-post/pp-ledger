# Ledger services — current state

**As of:** 2026-12-11

Design only, written with pp-specs [programs/node-services](https://github.com/people-post/pp-specs/tree/main/programs/node-services)
on 2026-11-29. Nothing here is built for it yet.

- **Built already, used as they are:** multi-signature, recovery sets with a delay, the three ledger timers (LS003),
  domains, finality (`finalAt`).
- **Accepted direction, not designed:** anchors (LS001), lazy expiry at a stated height (LS002), proof of reserves
  (LS005), no randomness for value from the epoch seed (LS007), names without a reclaim timer (LS009), per network
  (LS010).
- **Open:** smart contracts, zero-knowledge proofs and credentials (LS008).
- **Accepted, designed in [programs](../../docs/contracts/PROGRAMS.md) (2026-12-13):** bonds and slashing (LS004, first designed
  2026-12-10 in DESIGN § 4.1 for pp-specs [programs/bank](https://github.com/people-post/pp-specs/tree/main/programs/bank)).
- **Proposed:** locks and timeouts for channels and escrow (LS006).

## Next

1. Anchors and proof of reserves (LS001, LS005), with the bond that backs them (LS004): the custodial bank tier needs
   them first.
2. The rest when an aim tier needs it (node-services NS012).
