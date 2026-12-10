# Contributing

Contributions are welcome as pull requests. By contributing you agree that your work is released under the licence of this repository: GNU GPL v3 or later ([LICENSE](LICENSE)) with the additional attribution term of [ADDITIONAL-TERMS.md](ADDITIONAL-TERMS.md).

- A sign-off line (`Signed-off-by: Name <email>`, `git commit -s`, the Developer Certificate of Origin) is welcome but not required.
- Third-party code needs its own licence file, an entry in [THIRD_PARTY.md](THIRD_PARTY.md), and must be compatible with GPL v3 or later.
- Keep the copyright and licence notices, and keep the About screen (`app/release/about.h`) with the attribution line. `tools/check-release.sh` checks this.

Build and test:

```
./build-kaal.sh --quick     # the program and the fast tests (ctest -R ^kaalapp_)
./build-kaal.sh             # everything
tools/check-release.sh      # the licence notices are still shown
```

The KAVA audio codec is shipped as a prebuilt library in `kava/`; its source is not part of this repository.
