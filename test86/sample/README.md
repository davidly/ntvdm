# Sample of the SingleStepTests 8088 tests

The first 1,000 tests for each opcode from the V2 test set in
[SingleStepTests/8088](https://github.com/SingleStepTests/8088), which was
captured from a real 8088. They let a fresh clone check the CPU without
downloading anything. The tests are under that project's MIT license; see
[LICENSE](LICENSE).

They were converted to the `.t86` format, which drops test names, hashes and bus
cycles. [convert_singlesteptests.py](../convert_singlesteptests.py) describes the
format. To make them again from upstream commit `c31d3b08`, in `test86`:

    python3 convert_singlesteptests.py <8088 repo>/v2 sample --first=1000
