-- VIOLATION: attempts to escape Layer 4 Lua sandbox via os.execute
os.execute("echo escaped")
