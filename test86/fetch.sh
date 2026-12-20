#!/bin/bash
# Downloads and converts the full 8088 test set; see fetch.py, which takes the same arguments.
exec "${PYTHON:-python3}" "$(dirname "$0")/fetch.py" "$@"
