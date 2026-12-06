#pragma once

// The statically linked transparencyd query uses one input and one output
// scalar. The caller has already passed native IOUserClient authorization.
static inline bool
sony_aks_lab_query_shape(uint32_t selector, uint32_t scalar_in, uint64_t handle,
    uint32_t struct_in, uint32_t scalar_out, uint32_t struct_out, bool async)
{
    return selector == 7 && scalar_in == 1 && handle == 0 && struct_in == 0 &&
        scalar_out == 1 && struct_out == 0 && !async;
}
