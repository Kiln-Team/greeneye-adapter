# Greeneye Adapter

A Kiln mod that runs Greeneye's mods, unmodified, and turns what they do into Kiln calls: registries, game functions, hooks.
It takes the place of kiln-greeneye (Kiln's built-in host for these mods) and of Greeneye's own loader.

In development. Needs Kiln 1.0.

- `src/main.cpp`: finds and starts the mods. `src/host/`: loader API, hooks, hot reload (from Kiln's kiln-greeneye and
  Greeneye Loader, both MIT). `src/compat/`: Kiln's shared helpers for hosted loaders.
- `sdk/`: snapshot of Kiln's native SDK (`tools/sync-kiln.sh`). `dev/claim/`: only for tests on a Kiln without `"hosts"`.
