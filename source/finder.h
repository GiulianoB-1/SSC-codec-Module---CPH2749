// Finds the functions the module needs in a Bluetooth library it has never seen, by name, and checks that all code the
// module depends on is the code it was written for.
#pragma once
#include <stddef.h>
#include <stdint.h>

constexpr int kMaxHooks = 24;
enum Match : uint8_t { MATCH_NONE = 0, MATCH_OK = 1 };
struct Found {
    uint8_t id[16];             // GNU build ID of the library
    uint8_t match, family;      // family: index into kFamilies
    uint8_t reason, pad[5];     // why there is no match, for the log
    uint32_t addr[kMaxHooks];   // same order as the family's hook list
    uint32_t malloc_at, construct_at, destroy_at, pad2;
};
enum Reason : uint8_t { WHY_OK, WHY_ELF, WHY_NO_ID, WHY_NO_NAMES, WHY_UNPACK, WHY_SYMBOLS, WHY_MISSING, WHY_CHANGED };

struct Library {                // a mapped library file
    const uint8_t* data; size_t size;
};
bool read_build_id(const Library& lib, uint8_t* id);
// Fills everything but the ID when a family matches.
void find_functions(const Library& lib, Found* out);
