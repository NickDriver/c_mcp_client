# mcp_client

Model Context Protocol (MCP) client SDK in pure C23.

Implements JSON-RPC 2.0 over:

- **stdio** — spawn an MCP server as a subprocess
- **Streamable HTTP** — `http://` and `https://` (HTTPS requires OpenSSL)

Protocol version: [`2025-06-18`](https://modelcontextprotocol.io/specification/2025-06-18).

## Requirements

- C23-capable compiler (GCC 14+ / Clang 18+)
- CMake ≥ 3.22
- POSIX platform (uses `pipe`, `fork`, `execvp`, `getaddrinfo`, ...)
- OpenSSL (`libssl-dev`) — optional, only for HTTPS

## Build

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### Options

| Option | Default | Description |
| --- | --- | --- |
| `MCP_WITH_TLS` | `ON` | Enable HTTPS transport via OpenSSL |
| `MCP_BUILD_EXAMPLES` | `ON` | Build `mcp_demo` and `mcp_demo_http` |
| `MCP_BUILD_TESTS` | `ON` | Build test binaries and register with CTest |
| `MCP_DEV_WARNINGS` | `OFF` | Strict warnings for library development |
| `MCP_SANITIZERS` | `OFF` | ASan + UBSan in Debug builds |
| `BUILD_SHARED_LIBS` | `OFF` | Build as a shared library |

Disable HTTPS if OpenSSL is unavailable:

```sh
cmake -S . -B build -DMCP_WITH_TLS=OFF
```

## Install

```sh
cmake --install build --prefix /usr/local
```

Installs the library, `mcp/mcp.h`, a CMake package (`mcp_client::mcp_client`), and a pkg-config file (`mcp_client.pc`).

## Examples

### stdio

Spawn any MCP server and list its tools:

```sh
./build/mcp_demo uvx mcp-server-fetch
./build/mcp_demo npx -y @modelcontextprotocol/server-everything
./build/mcp_demo ./build/mcp_test_mock_server
```

### HTTP

```sh
# list tools
./build/mcp_demo_http http://localhost:8080/mcp

# call a tool with key=value arguments
./build/mcp_demo_http http://localhost:8080/mcp --call echo text=hello
```

## Using the library

```c
#include <mcp/mcp.h>

const char* argv[] = { "uvx", "mcp-server-fetch", NULL };

mcp_client_config_t cfg = {
    .transport      = MCP_TRANSPORT_STDIO,
    .stdio          = { .argv = argv },
    .client_name    = "my_app",
    .client_version = "0.1.0",
};

mcp_client_t* c = mcp_client_create(&cfg);
mcp_client_initialize(c);

mcp_json_t* tools = NULL;
mcp_client_list_tools(c, &tools);
/* ... */
mcp_json_free(tools);

mcp_client_destroy(c);
```

### Consuming via CMake

```cmake
find_package(mcp_client CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE mcp_client::mcp_client)
```

Or as a subproject:

```cmake
add_subdirectory(third_party/c_mcp_client)
target_link_libraries(my_app PRIVATE mcp_client::mcp_client)
```

## Layout

```
include/mcp/mcp.h        public API
src/mcp_client.c         client / handshake / request dispatch
src/mcp_json.{c,h}       JSON parser and value tree
src/mcp_transport*.c     stdio and HTTP transports
src/mcp_tls_openssl.c    TLS backend (optional)
examples/                demo binaries
tests/                   CTest suite + mock server
```

## License

See repository for license information.
