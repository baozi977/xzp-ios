#include <assert.h>
#include <stdint.h>
#include "SonyAksLabState.h"

int main()
{
    assert(sony_aks_lab_query_shape(7, 1, 0, 0, 1, 0, false));
    assert(!sony_aks_lab_query_shape(17, 1, 0, 0, 1, 0, false));
    assert(!sony_aks_lab_query_shape(7, 0, 0, 0, 1, 0, false));
    assert(!sony_aks_lab_query_shape(7, 1, 1, 0, 1, 0, false));
    assert(!sony_aks_lab_query_shape(7, 1, 0, 8, 1, 0, false));
    assert(!sony_aks_lab_query_shape(7, 1, 0, 0, 2, 0, false));
    assert(!sony_aks_lab_query_shape(7, 1, 0, 0, 1, 8, false));
    assert(!sony_aks_lab_query_shape(7, 1, 0, 0, 1, 0, true));
}
