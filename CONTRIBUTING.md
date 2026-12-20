# Contributing

Pull requests are welcome. By sending one you agree that your change is under the KAAL Source Licence ([LICENSE](LICENSE)), section 3: you give the copyright holder the right to use, change, distribute and relicense it as part of the project, and you confirm it is your own work (or that you may give it under these terms).

- A sign-off line (`Signed-off-by: Name <email>`, `git commit -s`, the Developer Certificate of Origin) is welcome but not required.
- Do not copy code from other projects into your change unless its licence allows it in a closed program. Third-party code needs its own licence file and an entry in [THIRD_PARTY.md](THIRD_PARTY.md).
- Do not paste in code that an AI tool made from someone else's source.
- Keep the copyright and licence notices, and keep the About screen (`app/release/about.h`). `tools/check-release.sh` checks this.

Build and test:

```
./build-kaal.sh --quick     # the program and the fast tests (ctest -R ^kaalapp_)
./build-kaal.sh             # everything
tools/check-release.sh      # the licence notices are still shown
```

The KAVA audio codec is shipped as a prebuilt library in `kava/`; its source is not part of this repository.
