"""Console entrypoint for the lightweight standalone MCP server EXE."""
import sys
from manga_manager_ai.mcp_server import serve_stdio

if __name__ == "__main__":
    db_arg = None
    if "--db" in sys.argv:
        idx = sys.argv.index("--db")
        if idx + 1 < len(sys.argv):
            db_arg = sys.argv[idx + 1]
    sys.exit(serve_stdio(db_arg))
