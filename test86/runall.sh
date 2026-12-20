#!/bin/bash
# Runs every test86 test file; see runall.py, which takes the same arguments.
exec "${PYTHON:-python3}" "$(dirname "$0")/runall.py" "$@"
