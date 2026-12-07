# Tests

- `test_fs.c`: unit tests of the whole API on a 2 MiB image, with `fsck` after every step.
- `integration.py` (run by `integration.sh`): 400 random operations through the `minifs` command, checked against a model in Python, then renames, links, big and sparse files, a full disk, and deliberate damage.

```bash
make test               # unit tests
make integration-test   # the integration tests
```
