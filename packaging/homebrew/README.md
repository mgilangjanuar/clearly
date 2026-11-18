# Homebrew tap

`Formula/clearly.rb` is the source of truth for the tap repo
[mgilangjanuar/homebrew-clearly](https://github.com/mgilangjanuar/homebrew-clearly).
It builds from source and installs `clearly`, `ClearlyMic.driver` and `Clearly.app`.
homebrew-core only accepts OSI-approved licenses, so Clearly ships from its own tap.

## Publish a release

1. Tag the release on `main`: `gh release create v0.1.0 --generate-notes`.
2. `./packaging/homebrew/bump.sh 0.1.0` writes the tarball URL and sha256.
3. Copy `Formula/clearly.rb` into the tap repo, commit and push.
4. Check it: `brew install mgilangjanuar/clearly/clearly && brew test clearly`.

## Create the tap (once)

```sh
gh repo create mgilangjanuar/homebrew-clearly --public
git clone https://github.com/mgilangjanuar/homebrew-clearly && cd homebrew-clearly
mkdir Formula && cp ../clearly/packaging/homebrew/Formula/clearly.rb Formula/
git add Formula && git commit -m "feat: add clearly" && git push
```

The source repo must be public: Homebrew downloads the tarball without credentials.
