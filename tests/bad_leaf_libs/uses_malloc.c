#include <stdlib.h>

void* bad_leaf_alloc(size_t n) {
    return malloc(n);
}
