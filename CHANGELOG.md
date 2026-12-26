# Changes

## 0.1.0 (not released yet)

The first version. It needs Kiln 1.0.

- Runs Greeneye's mods unchanged, in the game and on a dedicated server, through the interface of Greeneye Loader 1.2.4.
- Their hooks and redirected calls go through Kiln wherever Kiln can take them. Kiln's own names for functions and single calls are used, straight from the Kiln that is running.
- Kiln knows which mod calls which function, writes which field and changes which place in the code. A report per mod is in `kiln/state/greeneye-adapter.json`.
- Mods don't see keys, clicks, the mouse or the controller while a Kiln screen has the input.
- Hidden chat lines go through Kiln when it can carry them unchanged.
- A mod that takes the game down while it starts is skipped the next time.
- Hot reload, as with Greeneye Loader.
