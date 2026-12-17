# Network card

What a network's operators publish so that readers (wallets, services, nodes that read the chain for something) can
find the network and check it. It holds the network's id, the hash of its block 0 and a few nodes to ask. **The genesis
hash is the anchor:** a reader pins the card, and every verified read goes back to that hash. Code:
`include/ledger/client/NetworkCard.h` (`pp::ledger::NetworkCard`: `toJson`, `fromJson`, and `toObject` / `fromObject`
for a file that keeps a card inside its own JSON).

UTF-8 JSON, one object:

| Field | Holds |
|-------|-------|
| `format` | `pp-ledger-network-card` |
| `version` | `1`. A reader refuses any other (`NetworkCard::E_VERSION`) |
| `networkId` | The network's id, as its genesis config names it. Required |
| `genesisHash` | Block 0's hash, hex (64 digits; `0x` allowed). Required |
| `nodes` | Node addresses (relays, the beacon): ADP multiaddrs, `/ip4/…` or `/dns4/…`. May be empty |
| `notes` | Free text from the operators |

```json
{"format": "pp-ledger-network-card", "version": 1, "networkId": "pp-main",
 "genesisHash": "981f509600a16c2081a2f112d2cf0d2f91bf3a0dffc3b5849d86f14597aa71a1",
 "nodes": ["/dns4/relay1.example.org/udp/8519/adp/2/p2p/Qm…"], "notes": "published 2026-10"}
```

A reader refuses a card that is not JSON or names another `format` (`E_FORMAT`), and one with no `networkId`, a hash
that is not 32 bytes or a node that is not an address (`E_FIELD`). Unknown keys are ignored.

**Two cards with the same `networkId` are not the same network.** The id is a name its operators chose, and two
unrelated ledgers can choose the same one. Only the genesis hash tells them apart.

**Publishing one:** the hash is block 0's (`pp-client -b --host <node> block 0` prints it). Publish the card where
people can check it, and the hash in a second place (a site, a printed notice): a card whose hash was swapped points at
another chain, and the hash is what a person checks. Nodes can change in later cards; the hash never does.

**A development network's card stays out of public repositories.** Its nodes are our hosts and its genesis changes
when it is reset: it is a file for our own runs, kept beside them.
