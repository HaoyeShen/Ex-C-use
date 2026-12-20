"""Package entrypoint. Local MCP stdio is now served natively by `ecu-mcp` (C++20)."""
import sys

if len(sys.argv) > 1 and sys.argv[1] == "mcp":
    sys.stderr.write("Local MCP stdio is served natively by Ex C-use.app/Contents/MacOS/ecu-mcp.\n")
    raise SystemExit(1)

from ex_c_use.cli import main

raise SystemExit(main())
