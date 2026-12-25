#include "db/network_store.h"

#include "storage/user_store.h"

namespace graphstore {

int saveUsersToStore(Network&, const char*, std::ostream&, std::size_t) { return -1; }

int loadUsersFromStore(Network&, const char*, std::ostream&, std::size_t) { return -1; }

}  // namespace graphstore
