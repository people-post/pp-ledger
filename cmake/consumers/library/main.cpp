#include "ledger/client/Client.h"
#include "ledger/server/RoleRunner.h"

#include <cstdio>

int main() {
  pp::ledger::Client client;
  std::printf("pp-ledger consumer: client %zu bytes, role runner %zu bytes\n", sizeof(client),
              sizeof(pp::ledger::RoleRunner));
  return 0;
}
