# onair-kalink-client (test only)

The OnAir side of KA Link 1.0, copied unchanged (apart from the two include paths named below) from the OnAir repository,
branch `pub/feat54-kalink`, commit `7419cd30e2b0119beced7e81220938a600998ccc`. License: GPL-3.0-or-later (the headers of the files are kept).

Used only by the test `kaalapp_kalink_interop`, which runs OnAir's client (`dect2::kalink::Hub` and `Link`) against this app's own KA Link server.
It is not part of the app, is not linked into any release build, and is not covered by the KAAL Source Licence.

| Here | OnAir path |
|---|---|
| include/dect2/kalink/kalink.h | core/include/dect2/kalink/kalink.h |
| src/kalink/{discovery,frame,hub,link}.cpp | core/src/kalink/ |
| src/mcp/mcp_json.cpp | core/src/mcp/mcp_json.cpp |
| include/dect2/mcp/mcp.h | core/include/dect2/mcp/mcp.h, trimmed to the Json value and parseJson (the MCP server and its remote-control host are left out) |
| test_kalink_interop.cpp | tests/kalink/test_kalink_interop.cpp |

Changes: `link.cpp` includes the app's `core/src/net/netcompat.h` by a relative path; the test includes `tests/common/test_util.h` by a relative path.
