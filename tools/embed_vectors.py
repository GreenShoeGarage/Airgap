#!/usr/bin/env python3
# AIRGAP :: embed_vectors.py :: v1.4.1
#
# Copies tests/vectors.json into the embedded block in airgap.html.
#
# The browser tool has to run opened straight from disk, where fetching a
# sibling file is not allowed, so the vectors have to live inside the page.
# That means they can drift from the file the other two implementations are
# checked against, so airgap.py selftest compares the two every run and fails
# if they differ. This script is how you put them back in step.
#
# Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.
import json
import os
import re

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VEC = os.path.join(HERE, "tests", "vectors.json")
HTML = os.path.join(HERE, "airgap.html")

with open(VEC, "r") as fh:
    vectors = json.load(fh)
body = json.dumps(vectors, indent=1, sort_keys=False)

with open(HTML, "r") as fh:
    page = fh.read()

pattern = re.compile(
    r'(<script id="vectors" type="application/json">\n).*?(\n</script>)',
    re.S)
if not pattern.search(page):
    raise SystemExit("no vectors block found in airgap.html")
page = pattern.sub(lambda m: m.group(1) + body + m.group(2), page)

with open(HTML, "w") as fh:
    fh.write(page)
print("embedded %d bytes of vectors into airgap.html" % len(body))
