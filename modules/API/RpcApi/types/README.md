# RpcApi types

To change the JSON-RPC types, edit `json_rpc_api.yaml`.

To generate and use an updated header in `modules/API/RpcApi/types/json_rpc_api/`:

1. Copy `json_rpc_api.yaml` into the top-level `types/` directory.
2. Create and configure a separate build directory: `cmake -S . -B build-headers`.
3. Run the code generation target: `cmake --build build-headers --target generate_types_cpp_everest-core`.
4. Copy `build-headers/generated/include/generated/types/json_rpc_api.hpp` to
   `modules/API/RpcApi/types/json_rpc_api/`.
5. Remove the temporary `types/json_rpc_api.yaml` copy. Do not configure a shared build directory while it exists.
6. Format the header: `clang-format -i modules/API/RpcApi/types/json_rpc_api/json_rpc_api.hpp`.
7. Verify the generated header and include it with the updated YAML in the change.
