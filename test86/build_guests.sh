#!/bin/bash
# Cross-compiles test86 for the sibling Linux emulators; see build_guests.py, which takes the same arguments.
exec "${PYTHON:-python3}" "$(dirname "$0")/build_guests.py" "$@"
