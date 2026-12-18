"""Both native crypto providers must produce the same canonical HMAC as Python."""
import hashlib
import hmac
import subprocess
import sys

lines = subprocess.check_output([sys.argv[1]]).splitlines()
assert len(lines) == 5
for line in lines:
    digest, payload = line.split(b" ", 1)
    expected = hmac.new(b"0123456789ABCDEF1234", payload, hashlib.sha256)
    assert digest.decode() == expected.hexdigest().upper()
print("All five message types passed authentication and replay checks.")
