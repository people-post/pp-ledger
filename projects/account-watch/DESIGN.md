# Account watch

**Builds on:** [finality](../finality/DESIGN.md) (FN007 finality in the header, FN008 services follow their own relay)
and [SERVICE_API.md](../../docs/contracts/SERVICE_API.md).

A service that is paid on the ledger needs to see the payments to its own account once they are final, each once,
with what the payer wrote in it. Today it can follow every block (`/api/chain/blocks`), which lists transfers without
their `meta`, and it has to read through pp-http. This project adds one read, built the way the repository builds
node capabilities: a ledger request that any node serves, a `pp::Client` call for a program that links the library,
and a pp-http route on top for anything else. It changes no format on the chain.

## The read

Transfers to one account in final blocks, from a height on, a page at a time ([AW001](DECISIONS.md#aw001--one-read-for-transfers-to-an-account-final-blocks-only)):

- the reader names the account, the first block, and the hash of the block before it as it holds it;
- the node answers with the chain's `networkId` and block 0's hash, its final height, the transfers to the account in
  `[from, final]` (each named by its block height and its record's index, with token, payer, amount, fee and `meta`),
  and where to read next;
- when the reader's last block is not the node's, the node answers `rewound` and reads nothing.

A reader may ask for the blocks above the final height too, each transfer with the time its block is final
([AW004](DECISIONS.md#aw004--the-tail-past-the-final-height-opt-in-with-each-blocks-final-time)): for a payee that
lets a payer in once the payment is in a block. Those blocks can still be dropped, so that reader keeps a second
cursor, for the tail, that goes back to the final one on `rewound`.

A reader that shows an account's own history may ask for the transfers from the account too, listed apart in the
same reply ([AW005](DECISIONS.md#aw005--the-transfers-from-the-account-too-opt-in-for-an-accounts-own-history)).

Every transfer listed moved its amount: a block applies whole or is refused, so no record in a block failed.

## Around it

- pp-http's `/api/chain/accounts/{id}/transfers` serves the same page as JSON; `/api/chain/blocks` stays as it is
  ([AW002](DECISIONS.md#aw002--pp-http-serves-it-apichainblocks-stays-as-it-is)).
- `pp-client op transfer --meta` writes a transfer that carries a reference, and `pp-client transfers-to` reads a
  page from a shell ([AW003](DECISIONS.md#aw003--the-shell-paths)).
